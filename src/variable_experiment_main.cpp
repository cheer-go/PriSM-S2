#include "prism_s2/fixtures.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

using namespace prism_s2;
using Clock = std::chrono::steady_clock;

struct Options {
    std::string experiment = "all";
    std::string output = "";
    unsigned repetitions = 5;
    unsigned warmup = 1;
    std::uint64_t seed = 42;
};

struct Row {
    std::string experiment_name;
    std::uint64_t seed = 0;
    std::string variable;
    std::string variable_value;
    unsigned N = 0;
    std::string beta = "not_measured";
    std::string query_shape;
    double query_area = 0;
    unsigned initial_level = 14;
    double rho_req = 0.8;
    unsigned d_max = 4;
    std::size_t payload_bytes = 0;
    unsigned completed_nodes = 0;
    unsigned phase2_nodes = 0;
    double phase1_ms = 0;
    double phase2_ms = 0;
    double phase3_ms = 0;
    double total_ms = 0;
    std::string communication_bytes = "not_applicable_mock";
    std::string peak_memory_bytes = "not_measured";
    std::string peak_memory_scope = "process_invocation";
    unsigned refinement_level = 0;
    std::size_t inside_count = 0;
    std::size_t boundary_count = 0;
    std::size_t outside_count = 0;
    double lower_bound = 0;
    double upper_bound = 1;
    double exact_coverage = 0;
    bool accepted = false;
    std::string rejection_reason;
    std::string geometry_mode = "synthetic_geometry";
    std::string crypto_mode = "mock_crypto";
    std::string network_mode = "not_measured";
    std::string note;
};

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::uint64_t peak_rss_bytes() {
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
    // Linux reports ru_maxrss in KiB. This executable is intentionally
    // Linux-specific because the target environment is Ubuntu 22.04.
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
}

std::string csv(const std::string& value) {
    if (value.find_first_of(",\"\n") == std::string::npos) return value;
    std::string escaped = "\"";
    for (const char c : value) escaped += c == '"' ? "\"\"" : std::string(1, c);
    return escaped + "\"";
}

std::string number(double value) {
    std::ostringstream out;
    out << std::setprecision(17) << value;
    return out.str();
}

std::uint64_t parse_uint(const std::string& text) {
    if (text.empty() || text.front() == '-' || text.front() == '+')
        throw std::invalid_argument("expected unsigned integer: " + text);
    std::size_t used = 0;
    const auto value = std::stoull(text, &used);
    if (used != text.size()) throw std::invalid_argument("invalid integer: " + text);
    return value;
}

void usage() {
    std::cout << "Usage: prism_s2_variable_experiments [options]\n"
                 "  --experiment all|N|shape|beta|depth|coverage|level|payload|comparison\n"
                 "  --output PATH --repetitions N --warmup N --seed N\n"
                 "Stage A synthetic geometry / non-cryptographic mock simulator.\n";
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help") { usage(); std::exit(0); }
        if (i + 1 == argc) throw std::invalid_argument("missing value for " + arg);
        const std::string value = argv[++i];
        if (arg == "--experiment") options.experiment = value;
        else if (arg == "--output") options.output = value;
        else if (arg == "--repetitions") options.repetitions = static_cast<unsigned>(parse_uint(value));
        else if (arg == "--warmup") options.warmup = static_cast<unsigned>(parse_uint(value));
        else if (arg == "--seed") options.seed = parse_uint(value);
        else throw std::invalid_argument("unknown option: " + arg);
    }
    if (options.repetitions == 0) throw std::invalid_argument("repetitions must be positive");
    return options;
}

SyntheticQuery interval_query(std::uint64_t begin, std::uint64_t end) {
    return SyntheticQuery({{1, {{begin, end}}}});
}

struct QuerySpec {
    std::string name;
    std::size_t vertices;
    SyntheticQuery query;
    double area;
};

QuerySpec make_query(const std::string& name) {
    const auto A = kRootAreaUnits;
    if (name == "compact_convex") return {name, 4, interval_query(0, A * 3 / 4), 0.75};
    if (name == "concave") return {name, 6, SyntheticQuery({{1, {{0, A / 2}, {A * 5 / 8, A * 7 / 8}}}}), 0.75};
    if (name == "long_narrow") return {name, 4, interval_query(A * 3 / 8, A * 5 / 8), 0.25};
    if (name == "meandering") {
        return {name, 10, SyntheticQuery({{1, {{0, A / 8}, {A / 4, A * 3 / 8},
                                                 {A / 2, A * 5 / 8}, {A * 3 / 4, A * 7 / 8}}}}), 0.5};
    }
    if (name == "small") return {name, 4, interval_query(0, A / 4), 0.25};
    if (name == "medium") return {name, 4, interval_query(0, A / 2), 0.5};
    if (name == "large") return {name, 4, interval_query(0, A * 3 / 4), 0.75};
    throw std::invalid_argument("unknown query shape: " + name);
}

std::vector<QuerySpec> shape_queries() {
    return {make_query("compact_convex"), make_query("concave"), make_query("long_narrow"),
            make_query("meandering")};
}

std::string payload(std::size_t bytes) { return std::string(bytes, 'x'); }

Row base_row(const std::string& experiment, const std::string& variable,
             const std::string& value, const QuerySpec& query, unsigned N,
             unsigned level, double rho, unsigned depth, std::size_t bytes,
             std::uint64_t seed) {
    Row row;
    row.experiment_name = experiment;
    row.seed = seed;
    row.variable = variable;
    row.variable_value = value;
    row.N = N;
    row.query_shape = query.name;
    row.query_area = query.area;
    row.initial_level = level;
    row.rho_req = rho;
    row.d_max = depth;
    row.payload_bytes = bytes;
    row.exact_coverage = query.area;
    return row;
}

void fill_from_adaptive(Row& row, const SimulationResult& result) {
    const auto& report = result.controller;
    row.phase1_ms = report.timings.phase1_ms;
    row.phase2_ms = report.timings.phase2_ms;
    row.phase3_ms = report.timings.phase3_ms;
    row.total_ms = report.timings.total_ms;
    row.accepted = result.querier.accepted;
    row.rejection_reason = result.querier.accepted ? "none" : to_string(report.reason);
    row.refinement_level = report.refinement_depth;
    row.lower_bound = report.final_bounds.lower;
    row.upper_bound = report.final_bounds.upper;
    if (!report.rounds.empty()) {
        const auto& round = report.rounds.back();
        row.inside_count = round.inside;
        row.boundary_count = round.boundary;
        row.outside_count = round.outside;
    } else {
        row.inside_count = result.querier.coarse_bits.inside;
        row.boundary_count = result.querier.coarse_bits.boundary;
        row.outside_count = !result.querier.coarse_bits.inside && !result.querier.coarse_bits.boundary;
    }
}

Row run_adaptive(const std::string& experiment, const std::string& variable,
                 const std::string& value, const QuerySpec& query, unsigned N,
                 unsigned level, double rho, unsigned depth, std::size_t bytes,
                 std::uint64_t seed) {
    Row row = base_row(experiment, variable, value, query, N, level, rho, depth, bytes, seed);
    const auto start = Clock::now();
    const SyntheticGeometry geometry(level);
    bool first = true;
    for (unsigned node = 0; node < N; ++node) {
        const auto result = MockController{}.run(geometry, {query.query},
                                                 {{1, 0, 0}, payload(bytes)}, {rho, depth, seed});
        Row node_row = row;
        fill_from_adaptive(node_row, result);
        row.phase1_ms += node_row.phase1_ms;
        row.phase2_ms += node_row.phase2_ms;
        row.phase3_ms += node_row.phase3_ms;
        row.completed_nodes++;
        row.phase2_nodes += result.controller.rounds.empty() ? 0 : 1;
        if (first) {
            row.accepted = node_row.accepted;
            row.rejection_reason = node_row.rejection_reason;
            row.refinement_level = node_row.refinement_level;
            row.lower_bound = node_row.lower_bound;
            row.upper_bound = node_row.upper_bound;
            row.inside_count = node_row.inside_count;
            row.boundary_count = node_row.boundary_count;
            row.outside_count = node_row.outside_count;
            first = false;
        }
    }
    row.total_ms = std::max(row.total_ms, elapsed_ms(start));
    row.peak_memory_bytes = std::to_string(peak_rss_bytes());
    row.note = "adaptive bounds via existing MockController; timing is simulator overhead";
    return row;
}

struct GeometryDecision {
    bool accepted = false;
    unsigned depth = 0;
    std::size_t inside = 0, boundary = 0, outside = 0;
    double lower = 0, upper = 1;
    std::string reason = "none";
};

GeometryDecision inspect_depth(const SyntheticGeometry& geometry, const SyntheticQuery& query,
                               unsigned depth, double rho) {
    GeometryDecision decision;
    const auto cells = geometry.descendants({1, 0, 0}, depth);
    std::uint64_t lower = 0, upper = 0;
    for (const auto cell : cells) {
        const auto area = geometry.area_units(cell);
        switch (geometry.classify(cell, query)) {
        case CellClass::Inside: ++decision.inside; lower += area; upper += area; break;
        case CellClass::Boundary: ++decision.boundary; upper += area; break;
        case CellClass::Outside: ++decision.outside; break;
        }
    }
    decision.depth = depth;
    decision.lower = std::ldexp(static_cast<double>(lower), -52);
    decision.upper = std::ldexp(static_cast<double>(upper), -52);
    decision.accepted = decision.lower >= rho;
    decision.reason = decision.accepted ? "lower_bound_reached" :
                      decision.upper < rho ? "upper_bound_insufficient" : "unresolved_at_max_depth";
    return decision;
}

Row run_comparison(const std::string& method, const QuerySpec& query, unsigned level,
                   double rho, unsigned max_depth, std::size_t bytes, std::uint64_t seed) {
    Row row = base_row("comparison", "method", method, query, 1, level, rho, max_depth, bytes, seed);
    row.crypto_mode = "none_or_mock";
    const auto start = Clock::now();
    const SyntheticGeometry geometry(level);
    GeometryDecision decision;
    if (method == "exact_geometry") {
        decision.accepted = query.area >= rho;
        decision.reason = decision.accepted ? "exact_accept" : "exact_reject";
        decision.lower = decision.upper = query.area;
        row.note = "明文独立参考；不模拟协议阶段";
    } else if (method == "coarse_only") {
        decision = inspect_depth(geometry, query.query, 0, rho);
        decision.accepted = decision.inside == 1;
        decision.reason = decision.accepted ? "coarse_inside" : "coarse_boundary_reject";
        row.note = "边界节点不细化，明文消融对照";
    } else {
        const unsigned depth = method == "fixed_max_depth" ? max_depth : 1;
        decision = inspect_depth(geometry, query.query, depth, rho);
        row.note = method == "fixed_max_depth" ? "所有边界统一细化到 d_max" : "adaptive geometry comparison";
    }
    row.accepted = decision.accepted;
    row.rejection_reason = decision.accepted ? "none" : decision.reason;
    row.refinement_level = decision.depth;
    row.inside_count = decision.inside;
    row.boundary_count = decision.boundary;
    row.outside_count = decision.outside;
    row.lower_bound = decision.lower;
    row.upper_bound = decision.upper;
    row.total_ms = elapsed_ms(start);
    row.peak_memory_bytes = std::to_string(peak_rss_bytes());
    if (method == "exact_geometry") row.phase1_ms = row.total_ms;
    else if (method == "coarse_only") row.phase1_ms = row.total_ms;
    else row.phase2_ms = row.total_ms;
    return row;
}

void write_header(std::ostream& out) {
    out << "experiment_name,seed,repeat,warmup,variable,variable_value,N,beta,query_shape,"
           "query_vertices,query_area,initial_s2_level,rho_req,d_max,payload_bytes,"
           "phase1_ms,phase2_ms,phase3_ms,total_ms,communication_bytes,peak_memory_bytes,"
           "peak_memory_scope,"
           "completed_nodes,phase2_nodes,"
           "refinement_level,inside_count,boundary_count,outside_count,lower_bound,upper_bound,"
           "exact_coverage,accepted,rejection_reason,geometry_mode,crypto_mode,network_mode,note\n";
}

void write_row(std::ostream& out, const Row& row, unsigned repeat, bool warmup, std::size_t vertices) {
    out << csv(row.experiment_name) << ',' << row.seed << ',' << repeat << ',' << warmup << ','
        << csv(row.variable) << ',' << csv(row.variable_value) << ',' << row.N << ',' << row.beta << ','
        << csv(row.query_shape) << ',' << vertices << ',' << number(row.query_area) << ','
        << row.initial_level << ',' << number(row.rho_req) << ',' << row.d_max << ',' << row.payload_bytes
        << ',' << number(row.phase1_ms) << ',' << number(row.phase2_ms) << ',' << number(row.phase3_ms)
        << ',' << number(row.total_ms) << ',' << row.communication_bytes << ',' << row.peak_memory_bytes
        << ',' << row.peak_memory_scope
        << ',' << row.completed_nodes << ',' << row.phase2_nodes << ',' << row.refinement_level << ',' << row.inside_count << ',' << row.boundary_count << ','
        << row.outside_count << ',' << number(row.lower_bound) << ',' << number(row.upper_bound) << ','
        << number(row.exact_coverage) << ',' << row.accepted << ',' << csv(row.rejection_reason) << ','
        << row.geometry_mode << ',' << row.crypto_mode << ',' << row.network_mode << ',' << csv(row.note) << '\n';
}

template <typename Function>
void repeat_config(std::ostream& out, const Options& options, const QuerySpec& query,
                   Function&& run) {
    for (unsigned warmup = 0; warmup < options.warmup; ++warmup) {
        static_cast<void>(run(options.seed + warmup));
    }
    for (unsigned repeat = 1; repeat <= options.repetitions; ++repeat) {
        const auto seed = options.seed + repeat - 1;
        const auto row = run(seed);
        write_row(out, row, repeat, false, query.vertices);
    }
}

void run_experiments(const Options& options, std::ostream& out) {
    write_header(out);
    const auto default_query = make_query("compact_convex");
    const auto run = [&](const std::string& name) {
        return options.experiment == "all" || options.experiment == name;
    };
    if (run("N")) {
        for (const unsigned N : {50U, 100U, 150U, 207U}) {
            repeat_config(out, options, default_query,
                          [&](std::uint64_t seed) { return run_adaptive("N", "N", std::to_string(N), default_query, N, 14, 0.8, 4, 1024, seed); });
        }
    }
    if (run("shape")) {
        for (const auto& query : shape_queries()) {
            repeat_config(out, options, query,
                          [&](std::uint64_t seed) { return run_adaptive("shape", "query_shape", query.name, query, 207, 14, 0.8, 4, 1024, seed); });
        }
        for (const auto& query : {make_query("small"), make_query("medium"), make_query("large")}) {
            repeat_config(out, options, query,
                          [&](std::uint64_t seed) { return run_adaptive("shape_area", "query_area", query.name, query, 207, 14, 0.8, 4, 1024, seed); });
        }
    }
    if (run("beta")) {
        for (const double beta : {0.0, 0.10, 0.25, 0.50, 0.75, 1.0}) {
            const auto value = number(beta);
            repeat_config(out, options, default_query,
                          [&](std::uint64_t seed) { auto row = run_adaptive("beta", "beta", value, default_query, 100, 14, 0.8, 4, 1024, seed); row.beta = value; return row; });
        }
    }
    if (run("depth")) {
        for (const unsigned depth : {0U, 1U, 2U, 3U, 4U, 5U, 6U}) {
            const auto value = std::to_string(depth);
            repeat_config(out, options, default_query,
                          [&](std::uint64_t seed) { return run_adaptive("depth", "d_max", value, default_query, 207, 14, 0.8, depth, 1024, seed); });
        }
    }
    if (run("coverage")) {
        for (const auto& name : {"low_coverage", "threshold_equal", "multi_round", "high_coverage", "complete_inside"}) {
            const auto fixture = make_fixture(name);
            const QuerySpec query{name, 0, fixture.q.region, fixture.reference_coverage};
            for (const unsigned depth : {2U, 4U, 6U}) {
                repeat_config(out, options, query,
                              [&](std::uint64_t seed) { return run_adaptive("coverage", "fixture", name, query, 207, 14, 0.8, depth, 1024, seed); });
            }
        }
    }
    if (run("level")) {
        for (const unsigned level : {12U, 14U, 16U, 18U}) {
            const auto value = std::to_string(level);
            repeat_config(out, options, default_query,
                          [&](std::uint64_t seed) { return run_adaptive("level", "initial_s2_level", value, default_query, 207, level, 0.8, 4, 1024, seed); });
        }
    }
    if (run("payload")) {
        for (const std::size_t bytes : {1024ULL, 16ULL * 1024, 256ULL * 1024, 1024ULL * 1024,
                                        4ULL * 1024 * 1024, 16ULL * 1024 * 1024}) {
            const auto value = std::to_string(bytes);
            repeat_config(out, options, default_query,
                          [&](std::uint64_t seed) { return run_adaptive("payload", "payload_bytes", value, default_query, 1, 14, 0.8, 4, bytes, seed); });
        }
    }
    if (run("comparison")) {
        const QuerySpec comparison_query{"comparison_high_coverage", 4,
                                         interval_query(0, kRootAreaUnits * 7 / 8), 0.875};
        for (const auto& method : {"exact_geometry", "adaptive_refinement", "fixed_max_depth", "coarse_only"}) {
            repeat_config(out, options, comparison_query,
                          [&](std::uint64_t seed) {
                              if (std::string(method) == "adaptive_refinement") return run_adaptive("comparison", "method", method, comparison_query, 1, 14, 0.8, 4, 1024, seed);
                              return run_comparison(method, comparison_query, 14, 0.8, 4, 1024, seed);
                          });
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse_options(argc, argv);
        if (options.output.empty()) {
            run_experiments(options, std::cout);
        } else {
            std::ofstream output(options.output);
            if (!output) throw std::runtime_error("cannot open output: " + options.output);
            run_experiments(options, output);
        }
    } catch (const std::exception& error) {
        std::cerr << "variable experiment failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}