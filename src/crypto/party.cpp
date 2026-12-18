#include "prism_s2/crypto.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace prism_s2::crypto {
namespace {

using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::size_t count_at(unsigned depth) { return std::size_t{1} << (2 * depth); }

std::uint64_t threshold(const Parameters& p) {
    return static_cast<std::uint64_t>(std::ceil(std::ldexp(p.rho_req, 52)));
}

void handshake(Session& session, const Parameters& p) {
    // Explicit serialization prevents ABI padding from entering the transcript.
    std::uint64_t rho_bits = 0;
    std::memcpy(&rho_bits, &p.rho_req, sizeof(rho_bits));
    const std::array<std::uint64_t, 8> fields{
        p.filter_only ? 3U : (p.fixed_rounds ? 2U : 1U), threshold(p), p.max_depth, p.initial_level,
        p.root_count, p.payload_capacity, 128, rho_bits};
    std::vector<Bit> own;
    for (auto value : fields) {
        for (unsigned byte = 0; byte < 8; ++byte) { own.push_back((value >> (8 * byte)) & 255); }
    }
    std::vector<Bit> peer(own.size());
    session.exchange(own, peer);
    if (own != peer) { throw std::runtime_error("public protocol parameters do not match"); }
}

std::pair<Block, Block> fresh_labels(Session& session) {
    const auto inside = session.prng.get<Block>();
    auto boundary = session.prng.get<Block>();
    while (inside == boundary) { boundary = session.prng.get<Block>(); }
    return {inside, boundary};
}

void finish(Session& session, PartyReport& report, Clock::time_point start) {
    // Synchronize completion before measuring each party's counters.
    std::vector<Bit> done{1}, peer(1);
    session.exchange(done, peer);
    if (peer[0] != 1) { throw std::runtime_error("invalid completion message"); }
    report.total_ms = elapsed(start);
    report.bytes_sent = session.socket.bytesSent();
    report.bytes_received = session.socket.bytesReceived();
}

void phase3_q(Session& session, PartyReport& report, const Parameters& p) {
    const auto start = Clock::now();
    report.data = Ot(session).receive_data(report.accepted, p.payload_capacity);
    ++report.payload_ot_calls;
    report.phase3_ms = elapsed(start);
}

void phase3_r(Session& session, PartyReport& report, const Parameters& p, const std::string& data) {
    const auto start = Clock::now();
    Ot(session).send_data(data, p.payload_capacity);
    ++report.payload_ot_calls;
    report.phase3_ms = elapsed(start);
}

}  // namespace

void validate_parameters(const Parameters& p) {
    if (p.filter_only && (p.max_depth != 0 || p.fixed_rounds)) {
        throw std::invalid_argument("filter-only requires max-depth 0 and adaptive mode");
    }
    static_assert(std::numeric_limits<double>::is_iec559 &&
                  std::numeric_limits<double>::digits == 53, "binary64 required");
    if (!std::isfinite(p.rho_req) || p.rho_req <= 0 || p.rho_req > 1 || p.initial_level > 30 ||
        p.max_depth > kSyntheticMaxDepth || p.max_depth > 30 - p.initial_level ||
        p.root_count == 0 || p.payload_capacity > (std::size_t{1} << 30)) {
        throw std::invalid_argument("invalid public parameters");
    }
    if (p.root_count > std::numeric_limits<std::uint32_t>::max() / count_at(p.max_depth)) {
        throw std::invalid_argument("public capacity exceeds 32-bit Paxos index range");
    }
}

PartyReport run_querier(Session& session, const SyntheticQuery& query, Parameters p) {
    const SyntheticGeometry geometry(p.initial_level, p.root_count);
    geometry.validate_query(query);
    const QueryGeometry provider = [&](unsigned depth) {
        std::vector<QueryCell> cells;
        for (auto root : geometry.roots()) {
            for (auto cell : geometry.descendants(root, depth)) {
                const auto c = geometry.classify(cell, query);
                if (c != CellClass::Outside) { cells.push_back({cell, c == CellClass::Inside}); }
            }
        }
        return cells;
    };
    return run_prepared_querier(session, provider, p);
}

PartyReport run_prepared_querier(Session& session, const QueryGeometry& geometry, Parameters p) {
    if (session.role != Role::Querier) { throw std::invalid_argument("querier role required"); }
    validate_parameters(p);
    const auto total_start = Clock::now();
    handshake(session, p);
    PartyReport report;

    // Phase 1: Q prepares ONLY from its own S and public candidate universe.
    auto start = Clock::now();
    auto labels = fresh_labels(session);
    const auto prepare = [&](unsigned depth, const std::pair<Block, Block>& secret_labels) {
        std::vector<ProgramEntry> programmed;
        for (const auto& cell : geometry(depth)) {
            if (p.filter_only && !cell.inside) {
                throw std::invalid_argument("filter-only requires an empty boundary set");
            }
            programmed.push_back({cell.id, cell.inside ? secret_labels.first : secret_labels.second});
        }
        return programmed;
    };
    auto entries = prepare(0, labels);
    report.geometry_ms += elapsed(start);
    start = Clock::now();
    Opprf(session).program(entries, 1, p.root_count);
    const auto coarse = Peqt(session).equal_to_querier({labels.first, labels.second});
    if (coarse[0] && coarse[1]) { throw std::runtime_error("Phase 1 double match: aborted"); }
    report.accepted = coarse[0];
    bool refine = coarse[1];
    if (!refine) {
        report.first_decision_depth = 0;
        report.reason = report.accepted ? "complete_inside" : "complete_outside";
    }
    session.send(std::array<Bit, 1>{static_cast<Bit>(refine)});
    report.phase1_ms = elapsed(start);

    // Phase 2: only two comparison bits are reconstructed to Q per round.
    if (refine) {
        report.reason = "max_depth_unresolved";
        for (unsigned depth = 1; depth <= p.max_depth; ++depth) {
            start = Clock::now();
            labels = fresh_labels(session);
            entries = prepare(depth, labels);
            const auto n = count_at(depth);
            report.geometry_ms += elapsed(start);
            start = Clock::now();
            Opprf(session).program(entries, n, p.root_count * n);
            std::vector<Block> inputs;
            for (std::size_t j = 0; j < n; ++j) {
                inputs.push_back(labels.first);
                inputs.push_back(labels.second);
            }
            const auto arithmetic = B2A(session).convert(SsPeqt(session).equal(inputs));
            std::vector<std::uint64_t> in(n), possible(n);
            for (std::size_t j = 0; j < n; ++j) {
                in[j] = arithmetic[2 * j];
                possible[j] = arithmetic[2 * j] + arithmetic[2 * j + 1];
            }
            const auto lower = PrivateWeight(session).sum(in, {});
            const auto upper = PrivateWeight(session).sum(possible, {});
            const auto bits = OtMsb(session).compare_to_querier(lower, upper, threshold(p));
            report.depth = depth;
            if (!report.first_decision_depth && (bits[0] || !bits[1])) {
                report.first_decision_depth = depth;
                report.accepted = bits[0];
                report.reason = bits[0] ? "lower_bound_reached" : "upper_bound_insufficient";
            }
            refine = depth < p.max_depth && (p.fixed_rounds || !report.first_decision_depth);
            // Reveals continuation/stop, not the accept or possible bit separately.
            session.send(std::array<Bit, 1>{static_cast<Bit>(refine)});
            report.phase2_ms += elapsed(start);
            if (!refine) { break; }
        }
    }
    if (!p.filter_only) { phase3_q(session, report, p); }
    finish(session, report, total_start);
    return report;
}

PartyReport run_responder(Session& session, CellId fixed_p, const std::string& data, Parameters p) {
    const SyntheticGeometry geometry(p.initial_level, p.root_count);
    if (fixed_p.depth != 0 || geometry.area_units(fixed_p) != kRootAreaUnits) {
        throw std::invalid_argument("R must supply an initial-level P");
    }
    const ResponderGeometry provider = [&](unsigned depth) {
        ResponderGeometryRound round;
        round.cells = geometry.descendants(fixed_p, depth);
        for (auto cell : round.cells) {
            round.lower_weights.push_back(geometry.area_units(cell));
            round.upper_weights.push_back(geometry.area_units(cell));
        }
        return round;
    };
    return run_prepared_responder(session, provider, data, p);
}

PartyReport run_prepared_responder(Session& session, const ResponderGeometry& geometry,
                                  const std::string& data, Parameters p) {
    if (session.role != Role::Responder) { throw std::invalid_argument("responder role required"); }
    validate_parameters(p);
    if (data.size() > p.payload_capacity) { throw std::invalid_argument("data exceeds public capacity"); }
    const auto total_start = Clock::now();
    handshake(session, p);
    PartyReport report;
    report.reason = "not_revealed";

    // Phase 1: R sees its own OPPRF output but never the secret class labels.
    auto start = Clock::now();
    const auto initial = geometry(0);
    if (initial.cells.size() != 1) { throw std::invalid_argument("R initial geometry requires one P"); }
    const auto coarse = Opprf(session).evaluate(initial.cells, p.root_count);
    Peqt(session).equal_to_querier({coarse[0], coarse[0]});
    std::array<Bit, 1> control{};
    session.receive(control);
    report.phase1_ms = elapsed(start);
    if (p.filter_only && control[0]) { throw std::runtime_error("filter-only entered refinement"); }

    // Phase 2: P and all weights stay inside R's process.
    if (control[0]) {
        for (unsigned depth = 1; depth <= p.max_depth; ++depth) {
            start = Clock::now();
            const auto round = geometry(depth);
            const auto& cells = round.cells;
            if (cells.size() != count_at(depth) || round.lower_weights.size() != cells.size() ||
                round.upper_weights.size() != cells.size()) {
                throw std::invalid_argument("R geometry does not partition entire P");
            }
            report.geometry_ms += elapsed(start);
            start = Clock::now();
            const auto values = Opprf(session).evaluate(cells, p.root_count * cells.size());
            std::vector<Block> inputs;
            for (auto value : values) { inputs.push_back(value); inputs.push_back(value); }
            const auto arithmetic = B2A(session).convert(SsPeqt(session).equal(inputs));
            std::vector<std::uint64_t> in(cells.size()), possible(cells.size());
            for (std::size_t j = 0; j < cells.size(); ++j) {
                in[j] = arithmetic[2 * j];
                possible[j] = arithmetic[2 * j] + arithmetic[2 * j + 1];
            }
            const auto lower = PrivateWeight(session).sum(in, round.lower_weights);
            const auto upper = PrivateWeight(session).sum(possible, round.upper_weights);
            OtMsb(session).compare_to_querier(lower, upper, threshold(p));
            report.depth = depth;
            session.receive(control);
            report.phase2_ms += elapsed(start);
            if (!control[0]) { break; }
        }
    }
    if (!p.filter_only) { phase3_r(session, report, p, data); }
    finish(session, report, total_start);
    return report;
}

std::string component_self_test(Session& session) {
    std::ostringstream json;
    json << '{';
    const auto array = [&](const char* key, const auto& values) {
        json << '"' << key << "\":[";
        bool first = true;
        for (auto value : values) {
            if (!first) { json << ','; }
            first = false;
            json << static_cast<std::uint64_t>(value);
        }
        json << "],";
    };
    const bool q = session.role == Role::Querier;
    // Same key twice, absent key twice, and keys that differ only in root/path.
    const std::vector<CellId> keys{{1, 0, 0}, {2, 0, 0}, {1, 1, 0}, {1, 1, 1},
                                   {1, 1, 2}, {1, 0, 0}, {1, 1, 2}};
    std::vector<Block> opprf_values;
    if (q) {
        const auto labels = fresh_labels(session);
        Opprf(session).program({{keys[0], labels.first}, {keys[1], labels.second}}, keys.size(), 8);
        opprf_values = {labels.first, labels.second};
    } else {
        opprf_values = Opprf(session).evaluate(keys, 8);
    }
    std::vector<std::uint64_t> flattened;
    for (auto block : opprf_values) {
        flattened.push_back(block.get<std::uint64_t>(0));
        flattened.push_back(block.get<std::uint64_t>(1));
    }
    array("opprf_local", flattened);

    std::vector<Block> equality_inputs;
    // Compare full 128-bit labels, including differences in the upper half.
    for (unsigned i = 0; i < 256; ++i) {
        const auto high = (!q && i % 2) ? (std::uint64_t{1} << (i % 64)) : 0;
        equality_inputs.push_back(oc::toBlock(high, 1234));
    }
    const auto eq = SsPeqt(session).equal(equality_inputs);
    array("equality_share", eq);
    const auto arithmetic = B2A(session).convert(eq);
    array("arithmetic_share", arithmetic);
    std::vector<std::uint64_t> weights;
    if (!q) { for (unsigned i = 0; i < 256; ++i) { weights.push_back(17 + i * i); } }
    array("weighted_sum_share", std::array<std::uint64_t, 1>{PrivateWeight(session).sum(arithmetic, weights)});

    std::vector<std::uint64_t> msb_inputs;
    for (unsigned i = 0; i < 64; ++i) { msb_inputs.push_back(session.random_word()); }
    msb_inputs[0] = 0;
    msb_inputs[1] = q ? 0 : (std::uint64_t{1} << 63);
    msb_inputs[2] = q ? std::numeric_limits<std::uint64_t>::max() : 1;
    msb_inputs[3] = q ? ((std::uint64_t{1} << 63) - 1) : 1;
    array("msb_input_share", msb_inputs);
    array("msb_output_share", OtMsb(session).msb(msb_inputs));

    const auto unit = kRootAreaUnits / 4 * 3;
    const std::uint64_t q_mask = 12345678901234567890ULL;
    const auto local = [&](std::uint64_t value) { return q ? q_mask : value - q_mask; };
    array("compare_equal", OtMsb(session).compare_to_querier(local(unit), local(unit), unit));
    array("compare_below", OtMsb(session).compare_to_querier(local(unit - 1), local(unit - 1), unit));
    array("compare_above", OtMsb(session).compare_to_querier(local(unit), local(unit + 1), unit + 1));
    array("peqt_output", Peqt(session).equal_to_querier(equality_inputs));

    // Test data includes NUL, high-bit bytes, and a valid empty string.
    const std::string payload("\0\xff\x7f" "real-OT", 10);
    bool ot_ok = true;
    if (q) {
        ot_ok &= !Ot(session).receive_data(false, 32).has_value();
        ot_ok &= Ot(session).receive_data(true, 32) == std::optional<std::string>{payload};
        ot_ok &= Ot(session).receive_data(true, 32) == std::optional<std::string>{""};
    } else {
        Ot(session).send_data(payload, 32);
        Ot(session).send_data(payload, 32);
        Ot(session).send_data("", 32);
    }
    std::vector<Bit> done{1}, peer(1);
    session.exchange(done, peer);
    json << "\"ot_ok\":" << (ot_ok ? "true" : "false") << ','
         << "\"bytes_sent\":" << session.socket.bytesSent() << ','
         << "\"bytes_received\":" << session.socket.bytesReceived() << '}';
    return json.str();
}

}  // namespace prism_s2::crypto
