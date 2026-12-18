#pragma once

#include "prism_s2/geometry.h"

#include <coproto/Socket/Socket.h>
#include <cryptoTools/Common/BitVector.h>
#include <cryptoTools/Crypto/PRNG.h>
#include <libOTe/TwoChooseOne/SoftSpokenOT/SoftSpokenShOtExt.h>

#if !defined(ENABLE_SIMPLESTOT) || !defined(ENABLE_SOFTSPOKEN_OT) || defined(ENABLE_MOCK_OT)
#error "Real crypto requires SimplestOT and SoftSpokenOT, with mock base OT disabled"
#endif

#include <optional>
#include <functional>
#include <string>
#include <vector>

namespace prism_s2::crypto {

using Block = oc::block;
using Bit = std::uint8_t;
enum class Role : unsigned { Querier = 0, Responder = 1 };

// A session owns only ONE party's inputs, PRNG, OT state and network endpoint.
// No API accepts both parties' private values or reconstructs intermediate values.
class Session {
public:
    Session(Role role, coproto::Socket socket);
    ~Session();
    Role role;
    coproto::Socket socket;
    oc::PRNG prng;

    template <typename T> void send(const T& value) {
        coproto::sync_wait(socket.send(value));
        coproto::sync_wait(socket.flush());
    }
    template <typename T> void receive(T& value) { coproto::sync_wait(socket.recv(value)); }
    void exchange(const std::vector<Bit>& own, std::vector<Bit>& peer);
    void send_ot(std::vector<std::array<Block, 2>>& messages);
    std::vector<Block> receive_ot(const std::vector<Bit>& choices);
    Bit random_bit();
    std::uint64_t random_word();

private:
    oc::SoftSpokenShOtSender<> sender_;
    oc::SoftSpokenShOtReceiver<> receiver_;
};

struct ProgramEntry { CellId key; Block value; };

// DH OPRF + randomized GF128 Paxos OKVS, semi-honest / random-oracle model.
// One sender program and one batched receiver evaluation per fresh instance.
class Opprf {
public:
    explicit Opprf(Session& session) : session_(session) {}
    void program(const std::vector<ProgramEntry>& entries, std::size_t receiver_count,
                 std::size_t public_capacity);
    std::vector<Block> evaluate(const std::vector<CellId>& keys, std::size_t public_capacity);
private:
    Session& session_;
};

class SsPeqt {
public:
    explicit SsPeqt(Session& session) : session_(session) {}
    // Q supplies its secret labels; R supplies its OPPRF outputs.
    // Returns ONLY this party's XOR shares of the equality bits.
    std::vector<Bit> equal(const std::vector<Block>& local_inputs);
private:
    Session& session_;
};

class Peqt {
public:
    explicit Peqt(Session& session) : session_(session) {}
    // Directed reconstruction: R receives no equality results.
    std::vector<Bit> equal_to_querier(const std::vector<Block>& local_inputs);
private:
    Session& session_;
};

class B2A {
public:
    explicit B2A(Session& session) : session_(session) {}
    std::vector<std::uint64_t> convert(const std::vector<Bit>& local_xor_shares);
private:
    Session& session_;
};

class PrivateWeight {
public:
    explicit PrivateWeight(Session& session) : session_(session) {}
    // R alone supplies weights. Return local shares of sum_j(z_j * weight_j).
    std::uint64_t sum(const std::vector<std::uint64_t>& local_arithmetic_shares,
                      const std::vector<std::uint64_t>& responder_weights);
private:
    Session& session_;
};

class OtMsb {
public:
    explicit OtMsb(Session& session) : session_(session) {}
    std::vector<Bit> msb(const std::vector<std::uint64_t>& local_arithmetic_shares);
    // R receives an empty vector; Q learns just accept and possible.
    std::vector<Bit> compare_to_querier(std::uint64_t local_lower, std::uint64_t local_upper,
                                      std::uint64_t public_threshold);
private:
    Session& session_;
};

class Ot {
public:
    explicit Ot(Session& session) : session_(session) {}
    void send_data(const std::string& data, std::size_t public_payload_capacity);
    std::optional<std::string> receive_data(bool choice, std::size_t public_payload_capacity);
private:
    Session& session_;
};

struct Parameters {
    double rho_req = 0.8;
    unsigned max_depth = 4;
    unsigned initial_level = 10;
    std::uint32_t root_count = 2;
    std::size_t payload_capacity = 256;
    bool fixed_rounds = false;
    bool filter_only = false;
};

void validate_parameters(const Parameters& parameters);

struct PartyReport {
    bool accepted = false;  // Q only; R does not learn the final decision.
    std::optional<std::string> data;
    unsigned depth = 0;
    std::optional<unsigned> first_decision_depth;
    unsigned payload_ot_calls = 0;
    std::string reason;
    double geometry_ms = 0;
    double phase1_ms = 0;
    double phase2_ms = 0;
    double phase3_ms = 0;
    double total_ms = 0;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
};

PartyReport run_querier(Session& session, const SyntheticQuery& query, Parameters parameters);
PartyReport run_responder(Session& session, CellId p, const std::string& data, Parameters parameters);

// Private geometry preprocessing adapters. Neither callback receives peer input.
struct QueryCell { CellId id; bool inside; };
struct ResponderGeometryRound {
    std::vector<CellId> cells;
    std::vector<std::uint64_t> lower_weights;
    std::vector<std::uint64_t> upper_weights;
};
using QueryGeometry = std::function<std::vector<QueryCell>(unsigned)>;
using ResponderGeometry = std::function<ResponderGeometryRound(unsigned)>;
PartyReport run_prepared_querier(Session& session, const QueryGeometry& geometry, Parameters parameters);
PartyReport run_prepared_responder(Session& session, const ResponderGeometry& geometry,
                                  const std::string& data, Parameters parameters);

// Test-only two-party component exercise. Diagnostic shares are local outputs
// to an external parent test process, never exchanged between Q and R.
std::string component_self_test(Session& session);

}  // namespace prism_s2::crypto
