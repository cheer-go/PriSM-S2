#include "prism_s2/crypto.h"

#include <sodium.h>
#include <stdexcept>

namespace prism_s2::crypto {
namespace {
Block fresh_seed() {
    if (sodium_init() < 0) {
        throw std::runtime_error("libsodium initialization failed");
    }
    Block seed;
    randombytes_buf(&seed, sizeof(seed));
    return seed;
}
}  // namespace

Session::Session(Role party_role, coproto::Socket endpoint)
    : role(party_role), socket(std::move(endpoint)), prng(fresh_seed()) {
    sender_.init(2, true, 1);
    receiver_.init(2, true, 1);
}

Session::~Session() {
    // Closing the peer socket also releases a peer waiting after a local error.
    try { coproto::sync_wait(socket.close()); } catch (...) {}
}

void Session::exchange(const std::vector<Bit>& own, std::vector<Bit>& peer) {
    if (role == Role::Querier) {
        send(own);
        receive(peer);
    } else {
        receive(peer);
        send(own);
    }
}

void Session::send_ot(std::vector<std::array<Block, 2>>& messages) {
    if (messages.empty()) { return; }
    coproto::sync_wait(sender_.sendChosen(messages, prng, socket));
    coproto::sync_wait(socket.flush());
}

std::vector<Block> Session::receive_ot(const std::vector<Bit>& choices) {
    if (choices.empty()) { return {}; }
    oc::BitVector choice_bits(choices.size());
    for (std::size_t i = 0; i < choices.size(); ++i) { choice_bits[i] = choices[i] & 1; }
    // SoftSpokenOT's AVX implementation requires 32-byte aligned receive storage.
    oc::AlignedVector<Block> result(choices.size());
    coproto::sync_wait(receiver_.receiveChosen(choice_bits, result, prng, socket));
    return {result.begin(), result.end()};
}

Bit Session::random_bit() { return prng.get<Bit>() & 1; }
std::uint64_t Session::random_word() { return prng.get<std::uint64_t>(); }

}  // namespace prism_s2::crypto
