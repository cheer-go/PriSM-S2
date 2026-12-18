#include "prism_s2/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace prism_s2::crypto {
namespace {

Block word(std::uint64_t value) { return oc::toBlock(0, value); }
std::uint64_t low_word(Block value) { return value.get<std::uint64_t>(0); }

// Boolean circuit execution with OT-generated Beaver triples. No trusted dealer.
// Every wire value below is the LOCAL party's XOR share, never a clear wire.
class Circuit {
public:
    using Wire = std::size_t;
    enum class Type { Xor, And };
    struct Gate { Type type; Wire a; Wire b; Wire out; };
    Wire input(Bit value) {
        values_.push_back(value & 1);
        depths_.push_back(0);
        return values_.size() - 1;
    }
    Wire xor_gate(Wire a, Wire b) { return gate(Type::Xor, a, b); }
    Wire and_gate(Wire a, Wire b) { return gate(Type::And, a, b); }
    Wire invert(Wire a, Wire one) { return xor_gate(a, one); }
    Bit output(Wire wire) const { return values_.at(wire); }

    void run(Session& session) {
        const auto n = and_count_;
        std::vector<Bit> a(n), b(n), c(n), mask(n);
        for (std::size_t i = 0; i < n; ++i) {
            a[i] = session.random_bit();
            b[i] = session.random_bit();
            c[i] = a[i] & b[i];
        }
        // Cross terms a_Q*b_R and a_R*b_Q are independently shared by two OTs.
        for (auto sender : {Role::Querier, Role::Responder}) {
            if (session.role == sender) {
                std::vector<std::array<Block, 2>> messages(n);
                for (std::size_t i = 0; i < n; ++i) {
                    mask[i] = session.random_bit();
                    messages[i] = {word(mask[i]), word(mask[i] ^ a[i])};
                    c[i] ^= mask[i];
                }
                session.send_ot(messages);
            } else {
                const auto received = session.receive_ot(b);
                for (std::size_t i = 0; i < n; ++i) { c[i] ^= low_word(received[i]) & 1; }
            }
        }
        std::size_t triple = 0;
        for (const auto& level : levels_) {
            std::vector<Gate> ands;
            for (const auto& gate : level) {
                if (gate.type == Type::And) { ands.push_back(gate); }
            }
            if (!ands.empty()) {
                std::vector<Bit> masked(2 * ands.size()), peer(masked.size());
                for (std::size_t j = 0; j < ands.size(); ++j) {
                    masked[2 * j] = values_[ands[j].a] ^ a[triple + j];
                    masked[2 * j + 1] = values_[ands[j].b] ^ b[triple + j];
                }
                session.exchange(masked, peer);
                for (std::size_t j = 0; j < ands.size(); ++j) {
                    const auto d = masked[2 * j] ^ peer[2 * j];
                    const auto e = masked[2 * j + 1] ^ peer[2 * j + 1];
                    values_[ands[j].out] = c[triple + j] ^ (d & b[triple + j]) ^
                        (e & a[triple + j]) ^ (session.role == Role::Querier ? (d & e) : 0);
                }
                triple += ands.size();
            }
            // AND inputs always have smaller depth. XORs at this depth retain
            // construction order so same-depth XOR dependencies are available.
            for (const auto& gate : level) {
                if (gate.type == Type::Xor) { values_[gate.out] = values_[gate.a] ^ values_[gate.b]; }
            }
        }
        if (triple != n) { throw std::logic_error("Beaver triple consumption mismatch"); }
    }

private:
    Wire gate(Type type, Wire a, Wire b) {
        const auto depth = std::max(depths_.at(a), depths_.at(b)) + (type == Type::And);
        const auto out = input(0);
        depths_[out] = depth;
        if (levels_.size() <= depth) { levels_.resize(depth + 1); }
        levels_[depth].push_back({type, a, b, out});
        and_count_ += type == Type::And;
        return out;
    }
    std::vector<Bit> values_;
    std::vector<std::size_t> depths_;
    std::vector<std::vector<Gate>> levels_;
    std::size_t and_count_ = 0;
};

std::vector<Bit> reveal_to_q(Session& session, const std::vector<Bit>& shares) {
    if (session.role == Role::Responder) {
        session.send(shares);
        return {};
    }
    std::vector<Bit> peer(shares.size());
    session.receive(peer);
    for (std::size_t i = 0; i < peer.size(); ++i) { peer[i] ^= shares[i]; }
    return peer;
}

}  // namespace

std::vector<Bit> SsPeqt::equal(const std::vector<Block>& local_inputs) {
    Circuit circuit;
    const auto one = circuit.input(session_.role == Role::Querier);
    std::vector<Circuit::Wire> outputs;
    for (auto block : local_inputs) {
        std::vector<Circuit::Wire> bits;
        for (unsigned i = 0; i < 128; ++i) {
            const auto local = (block.get<std::uint64_t>(i / 64) >> (i % 64)) & 1;
            bits.push_back(circuit.invert(circuit.input(local), one));
        }
        while (bits.size() > 1) {
            std::vector<Circuit::Wire> next;
            for (std::size_t i = 0; i < bits.size(); i += 2) {
                next.push_back(circuit.and_gate(bits[i], bits[i + 1]));
            }
            bits = std::move(next);
        }
        outputs.push_back(bits[0]);
    }
    circuit.run(session_);
    std::vector<Bit> shares;
    for (auto out : outputs) { shares.push_back(circuit.output(out)); }
    return shares;
}

std::vector<Bit> Peqt::equal_to_querier(const std::vector<Block>& local_inputs) {
    return reveal_to_q(session_, SsPeqt(session_).equal(local_inputs));
}

std::vector<std::uint64_t> B2A::convert(const std::vector<Bit>& shares) {
    std::vector<std::uint64_t> out(shares.size());
    if (session_.role == Role::Querier) {
        std::vector<std::array<Block, 2>> messages(shares.size());
        for (std::size_t i = 0; i < shares.size(); ++i) {
            out[i] = session_.random_word();
            messages[i] = {word(std::uint64_t{shares[i]} - out[i]),
                           word(std::uint64_t{shares[i] ^ 1U} - out[i])};
        }
        session_.send_ot(messages);
    } else {
        const auto received = session_.receive_ot(shares);
        for (std::size_t i = 0; i < out.size(); ++i) { out[i] = low_word(received[i]); }
    }
    return out;
}

std::uint64_t PrivateWeight::sum(const std::vector<std::uint64_t>& shares,
                                const std::vector<std::uint64_t>& weights) {
    std::uint64_t result = 0;
    // Gilboa bit-decomposition multiplication in Z_(2^64). Q has share x_Q,
    // R has private w and x_R: OT shares x_Q*w, R locally adds x_R*w.
    if (session_.role == Role::Responder) {
        if (shares.size() != weights.size()) { throw std::invalid_argument("private weight count"); }
        std::vector<std::array<Block, 2>> messages(shares.size() * 64);
        for (std::size_t i = 0; i < shares.size(); ++i) {
            result += shares[i] * weights[i];
            for (unsigned bit = 0; bit < 64; ++bit) {
                const auto mask = session_.random_word();
                result += mask;
                messages[i * 64 + bit] = {word(0 - mask), word((weights[i] << bit) - mask)};
            }
        }
        session_.send_ot(messages);
    } else {
        if (!weights.empty()) { throw std::invalid_argument("Q must not receive private weights"); }
        std::vector<Bit> choices(shares.size() * 64);
        for (std::size_t i = 0; i < shares.size(); ++i) {
            for (unsigned bit = 0; bit < 64; ++bit) { choices[i * 64 + bit] = (shares[i] >> bit) & 1; }
        }
        for (auto message : session_.receive_ot(choices)) { result += low_word(message); }
    }
    return result;
}

std::vector<Bit> OtMsb::msb(const std::vector<std::uint64_t>& shares) {
    Circuit circuit;
    std::vector<Circuit::Wire> outputs;
    for (auto value : shares) {
        std::array<Circuit::Wire, 64> p{}, g{};
        for (unsigned i = 0; i < 64; ++i) {
            const auto bit = (value >> i) & 1;
            const auto a = circuit.input(session_.role == Role::Querier ? bit : 0);
            const auto b = circuit.input(session_.role == Role::Responder ? bit : 0);
            p[i] = circuit.xor_gate(a, b);
            if (i != 63) { g[i] = circuit.and_gate(a, b); }
        }
        const auto high_xor = p[63];
        // Parallel-prefix carry into bit 63. Generate/propagate terms are
        // disjoint, hence the usual carry OR can be implemented as XOR.
        for (unsigned step = 1; step < 63; step *= 2) {
            const auto old_p = p;
            const auto old_g = g;
            for (unsigned i = step; i < 63; ++i) {
                g[i] = circuit.xor_gate(old_g[i], circuit.and_gate(old_p[i], old_g[i - step]));
                p[i] = circuit.and_gate(old_p[i], old_p[i - step]);
            }
        }
        outputs.push_back(circuit.xor_gate(high_xor, g[62]));
    }
    circuit.run(session_);
    std::vector<Bit> result;
    for (auto output : outputs) { result.push_back(circuit.output(output)); }
    return result;
}

std::vector<Bit> OtMsb::compare_to_querier(std::uint64_t lower, std::uint64_t upper,
                                        std::uint64_t threshold) {
    if (threshold == 0 || threshold > kRootAreaUnits) { throw std::invalid_argument("comparison threshold"); }
    if (session_.role == Role::Querier) {
        lower -= threshold;
        upper -= threshold;
    }
    auto signs = msb({lower, upper});
    if (session_.role == Role::Querier) {
        signs[0] ^= 1;
        signs[1] ^= 1;
    }
    return reveal_to_q(session_, signs);
}

void Ot::send_data(const std::string& data, std::size_t public_capacity) {
    if (session_.role != Role::Responder || data.size() > public_capacity) {
        throw std::invalid_argument("OT sender role or data exceeds public capacity");
    }
    // One seed OT, then fixed-size ciphertexts under domain-separated PRG keys.
    std::vector<std::array<Block, 2>> seeds(1);
    seeds[0] = {session_.prng.get<Block>(), session_.prng.get<Block>()};
    session_.send_ot(seeds);
    const auto size = 1 + sizeof(std::uint64_t) + public_capacity;
    for (unsigned choice = 0; choice < 2; ++choice) {
        std::vector<Bit> ciphertext(size, 0);
        if (choice == 1) {
            ciphertext[0] = 1;
            const std::uint64_t length = data.size();
            std::memcpy(ciphertext.data() + 1, &length, sizeof(length));
            std::memcpy(ciphertext.data() + 1 + sizeof(length), data.data(), data.size());
        }
        oc::PRNG stream(seeds[0][choice]);
        std::vector<Bit> pad(size);
        stream.get(pad.data(), pad.size());
        for (std::size_t i = 0; i < size; ++i) { ciphertext[i] ^= pad[i]; }
        session_.send(ciphertext);
    }
}

std::optional<std::string> Ot::receive_data(bool choice, std::size_t public_capacity) {
    if (session_.role != Role::Querier) { throw std::invalid_argument("OT receiver must be Q"); }
    const auto seeds = session_.receive_ot({static_cast<Bit>(choice)});
    const auto size = 1 + sizeof(std::uint64_t) + public_capacity;
    std::array<std::vector<Bit>, 2> ciphertexts{std::vector<Bit>(size), std::vector<Bit>(size)};
    session_.receive(ciphertexts[0]);
    session_.receive(ciphertexts[1]);
    auto& selected = ciphertexts[choice];
    oc::PRNG stream(seeds[0]);
    std::vector<Bit> pad(size);
    stream.get(pad.data(), pad.size());
    for (std::size_t i = 0; i < size; ++i) { selected[i] ^= pad[i]; }
    if (!choice) {
        if (selected[0] != 0) { throw std::runtime_error("invalid null OT envelope"); }
        return std::nullopt;
    }
    std::uint64_t length = 0;
    std::memcpy(&length, selected.data() + 1, sizeof(length));
    if (selected[0] != 1 || length > public_capacity) { throw std::runtime_error("invalid data OT envelope"); }
    return std::string(reinterpret_cast<const char*>(selected.data() + 1 + sizeof(length)), length);
}

}  // namespace prism_s2::crypto
