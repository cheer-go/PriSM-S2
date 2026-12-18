#include "prism_s2/fixtures.h"

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

using namespace prism_s2;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Function>
void require_throws(Function action) {
    bool threw = false;
    try {
        action();
    } catch (const std::exception&) {
        threw = true;
    }
    require(threw, "expected an exception");
}

SimulationResult simulate(const Fixture& fixture, Config config = {}, unsigned initial_level = 10) {
    const auto result = MockController{}.run(SyntheticGeometry(initial_level), fixture.q, fixture.r, config);
    const auto& q = result.querier;
    const auto& debug = result.controller;
    const double exact = fixture.reference_coverage;
    double previous_lower = 0;
    double previous_upper = 1;
    std::size_t expected_cells = 1;
    require(q.comparison_bits.size() == debug.rounds.size(), "comparison round mismatch");
    for (std::size_t i = 0; i < debug.rounds.size(); ++i) {
        const auto& round = debug.rounds[i];
        expected_cells *= 4;
        require(round.cells == expected_cells, "must subdivide the entire fixed P");
        require(round.depth == i + 1 && round.level == initial_level + i + 1, "incorrect level");
        require(round.partition_area == 1, "area conservation / fixed denominator failed");
        require(round.inside + round.boundary + round.outside == round.cells, "count mismatch");
        require(round.bounds.lower <= exact && exact <= round.bounds.upper, "bounds exclude truth");
        require(previous_lower <= round.bounds.lower, "lower bound decreased");
        require(round.bounds.upper <= previous_upper, "upper bound increased");
        require(q.comparison_bits[i].accept == (round.bounds.lower >= config.rho_req),
                "shared acceptance comparison differs from exact dyadic bounds");
        require(q.comparison_bits[i].possible == (round.bounds.upper >= config.rho_req),
                "shared upper comparison differs from exact dyadic bounds");
        if (i + 1 < debug.rounds.size()) {
            require(!q.comparison_bits[i].accept && q.comparison_bits[i].possible,
                    "continued after a decisive round");
        }
        previous_lower = round.bounds.lower;
        previous_upper = round.bounds.upper;
    }
    require(debug.final_bounds.lower <= exact && exact <= debug.final_bounds.upper,
            "final bounds exclude truth");
    require(debug.refinement_depth == debug.rounds.size(), "incorrect final depth");
    require(q.data.has_value() == q.accepted, "OT result inconsistent with protocol choice");
    if (q.accepted) {
        require(exact >= config.rho_req, "false acceptance");
        require(*q.data == fixture.r.data, "incorrect OT payload");
    }
    if (debug.reason == DecisionReason::UpperBoundInsufficient) {
        require(debug.final_bounds.upper < config.rho_req, "incorrect upper-bound rejection");
    }
    if (debug.reason == DecisionReason::MaxDepthUnresolved) {
        require(!q.accepted && debug.refinement_depth == config.max_depth,
                "incorrect maximum-depth rejection");
        require(debug.final_bounds.lower < config.rho_req &&
                debug.final_bounds.upper >= config.rho_req, "max depth was actually decisive");
    }
    require(!debug.actual_communication_bytes && !debug.estimated_communication_bytes,
            "mock must not invent communication measurements");
    require(debug.timings.geometry_preprocessing_ms >= 0 && debug.timings.phase1_ms >= 0 &&
            debug.timings.phase2_ms >= 0 && debug.timings.phase3_ms >= 0 &&
            debug.timings.total_ms >= debug.timings.online_ms(), "invalid timing record");
    std::cout << fixture.name << ": accepted=" << q.accepted
              << " reason=" << to_string(debug.reason) << " depth=" << debug.refinement_depth
              << " lower=" << debug.final_bounds.lower << " upper=" << debug.final_bounds.upper
              << " exact=" << exact << " runtime_ms=" << debug.timings.total_ms
              << " communication=not_measured\n";
    return result;
}

void complete_inside() {
    const auto result = simulate(make_fixture("complete_inside"));
    require(result.querier.accepted && result.controller.rounds.empty(), "coarse inside must skip refinement");
    require(result.controller.reason == DecisionReason::CompleteInside, "incorrect reason");
}

void complete_outside() {
    const auto result = simulate(make_fixture("complete_outside"));
    require(!result.querier.accepted && result.controller.rounds.empty(), "coarse outside must skip refinement");
    require(result.controller.reason == DecisionReason::CompleteOutside, "incorrect reason");
}

void high_coverage() {
    const auto result = simulate(make_fixture("high_coverage"));
    require(result.querier.accepted && result.controller.refinement_depth == 2, "high coverage not accepted");
    require(result.controller.reason == DecisionReason::LowerBoundReached, "incorrect reason");
}

void low_coverage() {
    const auto result = simulate(make_fixture("low_coverage"));
    require(!result.querier.accepted && result.controller.refinement_depth == 2, "low coverage not rejected");
    require(result.controller.reason == DecisionReason::UpperBoundInsufficient, "incorrect reason");
}

void multi_round() {
    const auto result = simulate(make_fixture("multi_round"));
    require(result.querier.accepted && result.controller.refinement_depth == 3, "must refine three times");
    require(result.controller.final_bounds.lower == 0.8125, "incorrect weighted lower bound");
}

void max_depth_rejection() {
    const auto result = simulate(make_fixture("max_depth_rejection"), {0.8, 2, 1});
    require(result.controller.reason == DecisionReason::MaxDepthUnresolved, "must distinguish unresolved");
    require(!result.querier.accepted && result.controller.final_bounds.lower == 0.75 &&
            result.controller.final_bounds.upper == 0.875, "incorrect unresolved bounds");
}

void threshold_equal() {
    const auto result = simulate(make_fixture("threshold_equal"), {0.75, 4, 1});
    require(result.querier.accepted && result.controller.refinement_depth == 2, "equality must accept");
    require(result.controller.final_bounds.lower == 0.75, "threshold fixture must be exact");
    const auto all = simulate(make_fixture("complete_inside"), {1, 4, 1});
    require(all.querier.accepted, "rho=1 must accept complete inside");
}

void custom_rho() {
    const auto fixture = make_fixture("multi_round");
    require(simulate(fixture, {0.75, 4, 1}).controller.refinement_depth == 2, "custom rho not applied");
    const auto rejected = simulate(fixture, {0.9, 4, 1});
    require(!rejected.querier.accepted &&
            rejected.controller.reason == DecisionReason::UpperBoundInsufficient,
            "higher custom rho must reject");
}

void zero_depth() {
    const auto result = simulate(make_fixture("high_coverage"), {0.8, 0, 1});
    require(result.controller.reason == DecisionReason::MaxDepthUnresolved, "d_max=0 must be unresolved");
    require(result.controller.rounds.empty() && result.controller.final_bounds.lower == 0 &&
            result.controller.final_bounds.upper == 1, "wrong zero-depth bounds");
    require(simulate(make_fixture("complete_inside"), {0.8, 0, 1}, 30).querier.accepted,
            "zero depth must still run coarse screening");
}

void double_match() {
    require_throws([] { phase1_action({true, true}); });
    require(phase1_action({true, false}) == CoarseAction::Accept, "wrong phase1 table");
    require(phase1_action({false, true}) == CoarseAction::Refine, "wrong phase1 table");
    require(phase1_action({false, false}) == CoarseAction::Reject, "wrong phase1 table");
    MockOpprf opprf(1, 2, 3);
    require_throws([&] { opprf.program_joint({{1, 0, 0}}, {{1, 0, 0}}); });
}

void area_weighting() {
    Fixture fixture{"area_weighting",
                    {SyntheticQuery({{1, {{kRootAreaUnits / 2, kRootAreaUnits}}}})},
                    {{1, 0, 0}, "weighted"}, 0.5};
    const auto result = simulate(fixture, {0.5, 1, 1});
    const auto& round = result.controller.rounds.at(0);
    require(result.querier.accepted && round.inside == 1 && round.cells == 4 &&
            round.bounds.lower == 0.5, "one of four cells has half of P's area");
    // A disconnected query also guards against treating the region as its bounding interval.
    Fixture disconnected{"disconnected",
                         {SyntheticQuery({{1, {{0, kRootAreaUnits / 8},
                                               {kRootAreaUnits / 4, kRootAreaUnits / 2}}}})},
                         {{1, 0, 0}, "disconnected"}, 0.375};
    require(!simulate(disconnected).querier.accepted, "query gaps must remain outside");
}

void shares() {
    MockSsPeqt peqt(10);
    MockB2A b2a(20);
    bool saw_q_zero = false;
    bool saw_q_one = false;
    for (unsigned i = 0; i < 256; ++i) {
        const bool expected = (i % 2) != 0;
        const auto bits = peqt.equal_shares(123, expected ? 123 : 456);
        require((bits.q.value != bits.r.value) == expected, "ssPEQT XOR reconstruction failed");
        saw_q_zero |= !bits.q.value;
        saw_q_one |= bits.q.value;
        const auto arithmetic = b2a.convert(bits.q, bits.r);
        require(arithmetic.q.value + arithmetic.r.value == static_cast<std::uint64_t>(expected),
                "B2A modulo reconstruction failed");
    }
    require(saw_q_zero && saw_q_one, "shares must be masked");
    for (bool q : {false, true}) {
        for (bool r : {false, true}) {
            const auto arithmetic = b2a.convert({q}, {r});
            require(arithmetic.q.value + arithmetic.r.value == static_cast<std::uint64_t>(q != r),
                    "B2A share combination failed");
        }
    }
    MockOtMsb msb(30);
    for (auto value : {std::uint64_t{0}, std::uint64_t{1} << 63,
                       std::numeric_limits<std::uint64_t>::max()}) {
        const std::uint64_t mask = 8123456789012345678ULL;
        const auto bits = msb.msb_shares({mask}, {value - mask});
        require((bits.q.value != bits.r.value) == ((value >> 63) != 0), "shared MSB failed");
    }
    // Independent arithmetic-share comparison checks, including default-rho equality.
    const auto units = static_cast<std::uint64_t>(std::ldexp(kDefaultRhoReq, 52));
    const auto masked = [](std::uint64_t value) -> ArithmeticShares {
        return {{12345678901234567890ULL}, {value - 12345678901234567890ULL}};
    };
    require(msb.compare_to_querier(masked(units), masked(units), 0.8).accept,
            "binary64 default-rho equality must accept");
    require(!msb.compare_to_querier(masked(units - 1), masked(units - 1), 0.8).possible,
            "one unit below default rho must reject");
    const auto zero = masked(0);
    const auto tiny = msb.compare_to_querier(zero, zero, std::numeric_limits<double>::denorm_min());
    require(!tiny.accept && !tiny.possible, "tiny positive threshold must not accept zero area");
}

void opprf() {
    MockOpprf opprf(19, 123, 456);
    opprf.program_joint({{1, 0, 0}}, {{2, 0, 0}});
    require(opprf.evaluate({1, 0, 0}) == 123, "inside label lost in joint programming");
    require(opprf.evaluate({2, 0, 0}) == 456, "boundary label lost in joint programming");
    const std::vector<CellId> missing{{1, 1, 0}, {1, 1, 1}, {1, 1, 2}, {2, 1, 1}};
    const auto values = opprf.evaluate_batch(missing);
    std::set<Label> unique;
    for (std::size_t i = 0; i < missing.size(); ++i) {
        require(values[i] == opprf.evaluate(missing[i]), "off-domain output must be consistent");
        require(values[i] != 123 && values[i] != 456, "off-domain false match");
        unique.insert(values[i]);
    }
    require(unique.size() == missing.size(), "off-domain outputs collapse in tested keys");
    MockOpprf other(20, 123, 456);
    other.program_joint({}, {});
    require(other.evaluate(missing[0]) != values[0], "OPPRF instance seed unused");
    require_throws([] { MockOpprf bad(1, 2, 2); });
}

void ot_empty() {
    auto fixture = make_fixture("complete_inside");
    fixture.r.data.clear();
    const auto accepted = simulate(fixture);
    require(accepted.querier.data && accepted.querier.data->empty(), "valid empty data lost");
    fixture = make_fixture("complete_outside");
    fixture.r.data.clear();
    require(!simulate(fixture).querier.data, "rejected result must be nullopt");
}

void invalid_inputs() {
    const auto fixture = make_fixture("high_coverage");
    for (auto rho : {0.0, -0.1, 1.1, std::numeric_limits<double>::quiet_NaN(),
                     std::numeric_limits<double>::infinity()}) {
        require_throws([&] { MockController{}.run(SyntheticGeometry{}, fixture.q, fixture.r, {rho, 4, 1}); });
    }
    require_throws([&] { MockController{}.run(SyntheticGeometry(29), fixture.q, fixture.r); });
    require_throws([&] { MockController{}.run(SyntheticGeometry(0), fixture.q, fixture.r, {0.8, 26, 1}); });
    require_throws([] { SyntheticGeometry bad(31); });
    require_throws([] { SyntheticGeometry bad(10, 0); });
    require_throws([] { SyntheticQuery bad({{1, {{5, 4}}}}); });
    require_throws([] { SyntheticQuery bad({{1, {{0, kRootAreaUnits + 1}}}}); });
    require_throws([&] {
        const QuerierInput bad{SyntheticQuery({{3, {{0, kRootAreaUnits}}}})};
        MockController{}.run(SyntheticGeometry{}, bad, fixture.r);
    });
    require_throws([&] {
        MockController{}.run(SyntheticGeometry{}, fixture.q, {{1, 1, 0}, "not initial P"});
    });
    require_throws([] { SyntheticGeometry{}.area_units({1, 1, 4}); });
}

void near_threshold() {
    const auto fixture = make_fixture("threshold_equal");
    const auto above = std::nextafter(0.75, 1.0);
    const auto below = std::nextafter(0.75, 0.0);
    const auto uncertain = simulate(fixture, {above, 2, 1});
    require(!uncertain.querier.accepted &&
            uncertain.controller.reason == DecisionReason::MaxDepthUnresolved,
            "must not add epsilon to lower bound");
    require(simulate(fixture, {below, 2, 1}).querier.accepted, "threshold below exact lower must accept");
}

void independent_roots() {
    Fixture fixture{"independent_roots",
                    {SyntheticQuery({{2, {{0, kRootAreaUnits}}}})},
                    {{1, 0, 0}, "private-P"}, 0};
    require(!simulate(fixture).querier.accepted, "wrong root matched");
    fixture.r.p.root = 2;
    fixture.reference_coverage = 1;
    require(simulate(fixture).querier.accepted, "Q must program all its candidate roots");
    fixture.q.region = SyntheticQuery({{2, {{0, kRootAreaUnits / 8 * 7}}}});
    fixture.reference_coverage = 0.875;
    require(simulate(fixture).querier.accepted, "refinement incorrectly depends on root 1");
}

void subdivision() {
    const SyntheticGeometry geometry;
    for (unsigned depth = 0; depth <= 5; ++depth) {
        const auto cells = geometry.descendants({1, 0, 0}, depth);
        std::set<CellId> unique(cells.begin(), cells.end());
        require(unique.size() == cells.size(), "duplicate descendants");
        std::uint64_t units = 0;
        double area = 0;
        for (auto cell : cells) {
            units += geometry.area_units(cell);
            area += geometry.spherical_area(cell);
            if (depth != 5) {
                std::uint64_t child_units = 0;
                for (auto child : geometry.children(cell)) {
                    child_units += geometry.area_units(child);
                }
                require(child_units == geometry.area_units(cell), "parent-child area mismatch");
            }
        }
        require(units == kRootAreaUnits && area == 1, "partition area mismatch");
    }
    const SyntheticGeometry deep(0);
    CellId cell;
    for (unsigned depth = 0; depth < kSyntheticMaxDepth; ++depth) {
        cell = deep.children(cell)[0];
    }
    require(deep.area_units(cell) == 2, "synthetic resolution limit changed");
    require_throws([&] { deep.children(cell); });
    // Normalization must preserve a connected union rather than invent boundaries.
    const SyntheticQuery union_query({{1, {{0, kRootAreaUnits / 2},
                                          {kRootAreaUnits / 2, kRootAreaUnits}}}});
    require(geometry.classify({1, 0, 0}, union_query) == CellClass::Inside, "union not normalized");
}

void seed_invariance() {
    const auto fixture = make_fixture("multi_round");
    for (std::uint64_t seed : {0ULL, 1ULL, 42ULL, 999ULL}) {
        const auto result = simulate(fixture, {0.8, 4, seed});
        require(result.querier.accepted && result.controller.refinement_depth == 3,
                "decision should not depend on masks");
        std::ostringstream csv;
        write_csv_header(csv);
        write_csv_report(csv, fixture.name, result, fixture.reference_coverage);
        require(csv.str().find("not_measured,not_measured") != std::string::npos,
                "CSV must mark unmeasured communication");
        require(csv.str().find("test_controller,synthetic_geometry,mock_crypto") != std::string::npos,
                "CSV must label implementation mode and visibility");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::map<std::string, std::function<void()>> tests{
        {"complete_inside", complete_inside}, {"complete_outside", complete_outside},
        {"high_coverage", high_coverage}, {"low_coverage", low_coverage},
        {"multi_round", multi_round}, {"max_depth_rejection", max_depth_rejection},
        {"threshold_equal", threshold_equal}, {"custom_rho", custom_rho},
        {"zero_depth", zero_depth}, {"double_match", double_match},
        {"area_weighting", area_weighting}, {"shares", shares}, {"opprf", opprf},
        {"ot_empty", ot_empty}, {"invalid_inputs", invalid_inputs},
        {"near_threshold", near_threshold}, {"independent_roots", independent_roots},
        {"subdivision", subdivision}, {"seed_invariance", seed_invariance}};
    try {
        require(argc == 2, "expected a test name");
        const auto test = tests.find(argv[1]);
        require(test != tests.end(), "unknown test");
        test->second();
        std::cout << "PASS " << argv[1] << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
