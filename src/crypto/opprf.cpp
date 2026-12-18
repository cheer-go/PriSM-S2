#include "prism_s2/crypto.h"

#include <sodium.h>
#include <volePSI/Paxos.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <stdexcept>

namespace prism_s2::crypto {
namespace {

using Scalar = std::array<unsigned char, 32>;
using Point = std::array<unsigned char, 32>;
constexpr unsigned kStatisticalSecurity = 64;

// RAII erasure of per-instance OPRF keys and receiver blinds.
struct SecretScalar {
    Scalar value{};
    SecretScalar() { crypto_core_ristretto255_scalar_random(value.data()); }
    ~SecretScalar() { sodium_memzero(value.data(), value.size()); }
    SecretScalar(const SecretScalar&) = delete;
    SecretScalar& operator=(const SecretScalar&) = delete;
};

Block encode_key(CellId cell) {
    // Injective fixed-width encoding; prepared S2 input stores the full id in path.
    return oc::toBlock((std::uint64_t{cell.root} << 32) | cell.depth, cell.path);
}

Point hash_to_group(Block key) {
    static constexpr char domain[] = "PriSM-S2/2HashDH/hash-to-group/v1";
    std::array<unsigned char, 64> digest{};
    crypto_hash_sha512_state state;
    crypto_hash_sha512_init(&state);
    crypto_hash_sha512_update(&state, reinterpret_cast<const unsigned char*>(domain), sizeof(domain));
    crypto_hash_sha512_update(&state, reinterpret_cast<const unsigned char*>(&key), sizeof(key));
    crypto_hash_sha512_final(&state, digest.data());
    Point result{};
    crypto_core_ristretto255_from_hash(result.data(), digest.data());
    return result;
}

Point multiply(const Scalar& scalar, const Point& point) {
    Point result{};
    if (crypto_core_ristretto255_is_valid_point(point.data()) != 1 ||
        crypto_scalarmult_ristretto255(result.data(), scalar.data(), point.data()) != 0) {
        throw std::runtime_error("invalid or identity Ristretto255 OPRF point");
    }
    return result;
}

Block finalize(Block input, const Point& point) {
    static constexpr char domain[] = "PriSM-S2/2HashDH/finalize/v1";
    crypto_hash_sha512_state state;
    crypto_hash_sha512_init(&state);
    crypto_hash_sha512_update(&state, reinterpret_cast<const unsigned char*>(domain), sizeof(domain));
    crypto_hash_sha512_update(&state, reinterpret_cast<const unsigned char*>(&input), sizeof(input));
    crypto_hash_sha512_update(&state, point.data(), point.size());
    std::array<unsigned char, 64> digest{};
    crypto_hash_sha512_final(&state, digest.data());
    Block result;
    std::memcpy(&result, digest.data(), sizeof(result));
    return result;
}

std::size_t capacity(std::size_t public_capacity) {
    // Empty/tiny query sets are privately padded too; table size reveals no class counts.
    return std::max<std::size_t>(16, public_capacity);
}

}  // namespace

void Opprf::program(const std::vector<ProgramEntry>& entries, std::size_t receiver_count,
                    std::size_t public_capacity) {
    if (session_.role != Role::Querier || entries.size() > public_capacity) {
        throw std::invalid_argument("invalid OPPRF sender role or capacity");
    }
    const SecretScalar key;
    std::vector<Point> blinded(receiver_count);
    session_.receive(blinded);
    std::vector<Point> evaluated;
    evaluated.reserve(blinded.size());
    for (const auto& point : blinded) { evaluated.push_back(multiply(key.value, point)); }
    session_.send(evaluated);

    std::vector<Block> keys;
    std::vector<Block> masks;
    std::set<std::array<std::uint64_t, 2>> used;
    const auto add = [&](Block encoded, Block value) {
        std::array<std::uint64_t, 2> words{};
        std::memcpy(words.data(), &encoded, sizeof(encoded));
        if (!used.insert(words).second) { throw std::invalid_argument("duplicate OPPRF key"); }
        keys.push_back(encoded);
        masks.push_back(value ^ finalize(encoded, multiply(key.value, hash_to_group(encoded))));
    };
    for (const auto& entry : entries) { add(encode_key(entry.key), entry.value); }
    // Dummy keys have root 0, excluded by Geometry. Their values are independent random blocks.
    while (keys.size() < capacity(public_capacity)) {
        const Block dummy = oc::toBlock(0, keys.size());
        add(dummy, session_.prng.get<Block>());
    }
    const auto seed = session_.prng.get<Block>();
    volePSI::Paxos<std::uint32_t> okvs;
    okvs.init(keys.size(), 3, kStatisticalSecurity, volePSI::PaxosParam::GF128, seed);
    std::vector<Block> table(okvs.size());
    okvs.solve<Block>(keys, masks, table, &session_.prng);
    session_.send(seed);
    session_.send(table);
}

std::vector<Block> Opprf::evaluate(const std::vector<CellId>& cells, std::size_t public_capacity) {
    if (session_.role != Role::Responder) {
        throw std::invalid_argument("OPPRF evaluator must be R");
    }
    // A separate fresh blind for every query, including repeated CellIds.
    struct ErasedBlinds {
        std::vector<Scalar> values;
        ~ErasedBlinds() {
            if (!values.empty()) { sodium_memzero(values.data(), values.size() * sizeof(Scalar)); }
        }
    } inverses;
    std::vector<Block> keys;
    std::vector<Point> blinded;
    for (auto cell : cells) {
        const auto encoded = encode_key(cell);
        const SecretScalar blind;
        Scalar inverse{};
        if (crypto_core_ristretto255_scalar_invert(inverse.data(), blind.value.data()) != 0) {
            throw std::runtime_error("OPRF blind inversion failed");
        }
        inverses.values.push_back(inverse);
        sodium_memzero(inverse.data(), inverse.size());
        keys.push_back(encoded);
        blinded.push_back(multiply(blind.value, hash_to_group(encoded)));
    }
    session_.send(blinded);
    std::vector<Point> evaluated(cells.size());
    session_.receive(evaluated);
    Block seed;
    session_.receive(seed);
    volePSI::Paxos<std::uint32_t> okvs;
    okvs.init(capacity(public_capacity), 3, kStatisticalSecurity, volePSI::PaxosParam::GF128, seed);
    std::vector<Block> table(okvs.size());
    session_.receive(table);
    std::vector<Block> outputs(cells.size());
    okvs.decode<Block>(keys, outputs, table);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        outputs[i] = outputs[i] ^ finalize(keys[i], multiply(inverses.values[i], evaluated[i]));
    }
    return outputs;
}

}  // namespace prism_s2::crypto
