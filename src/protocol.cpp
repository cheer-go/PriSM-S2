#include "prism_s2/protocol.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace prism_s2 {
namespace {

using Clock = std::chrono::steady_clock;
double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct ProgrammingSets { std::vector<CellId> inside; std::vector<CellId> boundary; };

// Q's programming set depends on S and the PUBLIC universe, never on R's P.
ProgrammingSets prepare_query(const SyntheticGeometry& geometry, const QuerierInput& q,
                              unsigned depth) {
    ProgrammingSets sets;
    for (auto root : geometry.roots()) {
        for (auto cell : geometry.descendants(root, depth)) {
            const auto classification = geometry.classify(cell, q.region);
            if (classification == CellClass::Inside) {
                sets.inside.push_back(cell);
            } else if (classification == CellClass::Boundary) {
                sets.boundary.push_back(cell);
            }
        }
    }
    return sets;
}

std::pair<Label, Label> fresh_labels(std::mt19937_64& rng) {
    const auto inside = rng();
    auto boundary = rng();
    while (boundary == inside) {
        boundary = rng();
    }
    return {inside, boundary};
}

double coverage(std::uint64_t units) {
    // Exact conversion: all fixture numerators fit binary64's 53-bit mantissa.
    return std::ldexp(static_cast<double>(units), -52);
}

}  // namespace

CoarseAction phase1_action(Phase1Bits bits) {
    if (bits.inside && bits.boundary) {
        throw std::logic_error("Phase 1 aborted: simultaneous inside and boundary matches");
    }
    if (bits.inside) {
        return CoarseAction::Accept;
    }
    return bits.boundary ? CoarseAction::Refine : CoarseAction::Reject;
}

const char* to_string(DecisionReason reason) {
    switch (reason) {
    case DecisionReason::CompleteInside: return "complete_inside";
    case DecisionReason::CompleteOutside: return "complete_outside";
    case DecisionReason::LowerBoundReached: return "lower_bound_reached";
    case DecisionReason::UpperBoundInsufficient: return "upper_bound_insufficient";
    case DecisionReason::MaxDepthUnresolved: return "max_depth_unresolved";
    }
    throw std::logic_error("unknown decision reason");
}

SimulationResult MockController::run(const SyntheticGeometry& geometry, const QuerierInput& q,
                                     const ResponderInput& r, Config config) const {
    static_assert(std::numeric_limits<double>::is_iec559 &&
                  std::numeric_limits<double>::digits == 53, "binary64 required");
    const auto start = Clock::now();
    if (!std::isfinite(config.rho_req) || config.rho_req <= 0 || config.rho_req > 1) {
        throw std::invalid_argument("rho_req must be finite and in (0, 1]");
    }
    if (config.max_depth > kMaxS2Level - geometry.initial_level() ||
        config.max_depth > kSyntheticMaxDepth) {
        throw std::invalid_argument("max_depth exceeds level 30 or synthetic depth 25");
    }
    if (r.p.depth != 0 || geometry.area_units(r.p) != kRootAreaUnits) {
        throw std::invalid_argument("P must be an initial-level root grid region");
    }
    geometry.validate_query(q.region);
    SimulationResult result;
    result.controller.config = config;
    result.controller.initial_level = geometry.initial_level();
    std::mt19937_64 rng(config.seed);
    const auto action = phase1(geometry, q, r, rng, result);
    if (action == CoarseAction::Refine) {
        phase2(geometry, q, r, rng, result);
    }
    phase3(r, result);
    result.controller.timings.total_ms = elapsed_ms(start);
    return result;
}

CoarseAction MockController::phase1(const SyntheticGeometry& geometry, const QuerierInput& q,
                                    const ResponderInput& r, std::mt19937_64& rng,
                                    SimulationResult& result) const {
    auto start = Clock::now();
    const auto sets = prepare_query(geometry, q, 0);
    result.controller.timings.geometry_preprocessing_ms += elapsed_ms(start);

    start = Clock::now();
    const auto labels = fresh_labels(rng);
    MockOpprf opprf(rng(), labels.first, labels.second);
    opprf.program_joint(sets.inside, sets.boundary);
    const auto y = opprf.evaluate(r.p);
    const MockPeqt peqt;
    result.querier.coarse_bits = {peqt.equal_to_querier(labels.first, y),
                                  peqt.equal_to_querier(labels.second, y)};
    const auto action = phase1_action(result.querier.coarse_bits);
    if (action == CoarseAction::Accept) {
        result.querier.accepted = true;
        result.controller.reason = DecisionReason::CompleteInside;
        result.controller.final_bounds = {1, 1};
    } else if (action == CoarseAction::Reject) {
        result.controller.reason = DecisionReason::CompleteOutside;
        result.controller.final_bounds = {0, 0};
    }
    result.controller.timings.phase1_ms += elapsed_ms(start);
    return action;
}

void MockController::phase2(const SyntheticGeometry& geometry, const QuerierInput& q,
                            const ResponderInput& r, std::mt19937_64& rng,
                            SimulationResult& result) const {
    for (unsigned depth = 1; depth <= result.controller.config.max_depth; ++depth) {
        auto start = Clock::now();
        const auto sets = prepare_query(geometry, q, depth);
        // R enumerates the ENTIRE original P each round. Denominator stays Area(P).
        const auto cells = geometry.descendants(r.p, depth);
        std::vector<std::uint64_t> weights;
        std::uint64_t partition_units = 0;
        for (auto cell : cells) {
            const auto area = geometry.area_units(cell);
            weights.push_back(area);
            partition_units += area;
        }
        result.controller.timings.geometry_preprocessing_ms += elapsed_ms(start);
        if (partition_units != kRootAreaUnits) {
            throw std::logic_error("partition does not conserve Area(P)");
        }

        start = Clock::now();
        const auto labels = fresh_labels(rng);
        MockOpprf opprf(rng(), labels.first, labels.second);
        opprf.program_joint(sets.inside, sets.boundary);
        const auto values = opprf.evaluate_batch(cells);
        MockSsPeqt sspeqt(rng());
        MockB2A b2a(rng());
        MockOtMsb compare(rng());
        ArithmeticShares lower{{0}, {0}};
        ArithmeticShares upper{{0}, {0}};
        RoundReport report;
        report.depth = depth;
        report.level = geometry.initial_level() + depth;
        report.cells = cells.size();
        report.partition_area = coverage(partition_units);
        for (std::size_t j = 0; j < cells.size(); ++j) {
            const auto in = sspeqt.equal_shares(labels.first, values[j]);
            const auto bd = sspeqt.equal_shares(labels.second, values[j]);
            const auto in_a = b2a.convert(in.q, in.r);
            const auto bd_a = b2a.convert(bd.q, bd.r);
            // Each side's local arithmetic is modulo 2^64. Weights are private
            // R-side geometry inspected by this mock controller, NOT public to Q.
            lower.q.value += in_a.q.value * weights[j];
            lower.r.value += in_a.r.value * weights[j];
            upper.q.value += (in_a.q.value + bd_a.q.value) * weights[j];
            upper.r.value += (in_a.r.value + bd_a.r.value) * weights[j];

            // Diagnostic reconstruction is confined to the test controller.
            const bool is_in = in.q.value != in.r.value;
            const bool is_bd = bd.q.value != bd.r.value;
            if (is_in && is_bd) {
                throw std::logic_error("Phase 2 aborted: simultaneous matches");
            }
            report.inside += is_in;
            report.boundary += is_bd;
            report.outside += !is_in && !is_bd;
        }
        const auto bits = compare.compare_to_querier(lower, upper, result.controller.config.rho_req);
        result.querier.comparison_bits.push_back(bits);
        report.bounds = {coverage(lower.q.value + lower.r.value),
                         coverage(upper.q.value + upper.r.value)};
        result.controller.rounds.push_back(report);
        result.controller.final_bounds = report.bounds;
        result.controller.refinement_depth = depth;
        result.controller.timings.phase2_ms += elapsed_ms(start);
        if (bits.accept) {
            result.querier.accepted = true;
            result.controller.reason = DecisionReason::LowerBoundReached;
            return;
        }
        if (!bits.possible) {
            result.controller.reason = DecisionReason::UpperBoundInsufficient;
            return;
        }
    }
    result.controller.reason = DecisionReason::MaxDepthUnresolved;
}

void MockController::phase3(const ResponderInput& r, SimulationResult& result) const {
    const auto start = Clock::now();
    const MockOt ot;
    result.querier.data = ot.select_to_querier({std::nullopt, r.data}, result.querier.accepted);
    result.controller.timings.phase3_ms += elapsed_ms(start);
}

}  // namespace prism_s2
