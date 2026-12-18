#include "prism_s2/protocol.h"

#include <iomanip>
#include <ostream>

namespace prism_s2 {
namespace {

void write_bytes(std::ostream& out, std::optional<std::uint64_t> bytes) {
    if (bytes) {
        out << *bytes;
    } else {
        out << "not_measured";
    }
}

}  // namespace

void write_csv_header(std::ostream& out) {
    out << "scenario,report_view,geometry,crypto,rho_req,d_max,L0,seed,accepted,reason,"
           "final_depth,round_depth,level,cells,inside,boundary,outside,partition_area_sr,"
           "lower,upper,reference_coverage,bounds_contain_reference,data_present,"
           "geometry_preprocessing_ms,phase1_mock_ms,phase2_mock_ms,phase3_mock_ms,"
           "online_mock_ms,total_ms,actual_communication_bytes,estimated_communication_bytes,"
           "adaptive_stopping_leakage\n";
}

void write_csv_report(std::ostream& out, const std::string& scenario,
                      const SimulationResult& result, double reference_coverage) {
    const auto& debug = result.controller;
    const auto& timing = debug.timings;
    const auto write_round = [&](const RoundReport& round) {
        out << std::setprecision(17) << scenario
            << ",test_controller,synthetic_geometry,mock_crypto,"
            << debug.config.rho_req << ',' << debug.config.max_depth << ','
            << debug.initial_level << ',' << debug.config.seed << ','
            << result.querier.accepted << ',' << to_string(debug.reason) << ','
            << debug.refinement_depth << ',' << round.depth << ',' << round.level << ','
            << round.cells << ',' << round.inside << ',' << round.boundary << ','
            << round.outside << ',' << round.partition_area << ','
            << round.bounds.lower << ',' << round.bounds.upper << ',' << reference_coverage << ','
            << (round.bounds.lower <= reference_coverage && reference_coverage <= round.bounds.upper)
            << ',' << result.querier.data.has_value() << ',' << timing.geometry_preprocessing_ms
            << ',' << timing.phase1_ms << ',' << timing.phase2_ms << ',' << timing.phase3_ms
            << ',' << timing.online_ms() << ',' << timing.total_ms << ',';
        write_bytes(out, debug.actual_communication_bytes);
        out << ',';
        write_bytes(out, debug.estimated_communication_bytes);
        out << ",phase_and_stop_round_may_leak_to_R\n";
    };
    if (debug.rounds.empty()) {
        RoundReport coarse;
        coarse.level = debug.initial_level;
        coarse.cells = 1;
        coarse.inside = result.querier.coarse_bits.inside;
        coarse.boundary = result.querier.coarse_bits.boundary;
        coarse.outside = !coarse.inside && !coarse.boundary;
        coarse.partition_area = 1;
        coarse.bounds = debug.final_bounds;
        write_round(coarse);
    } else {
        for (const auto& round : debug.rounds) {
            write_round(round);
        }
    }
}

}  // namespace prism_s2
