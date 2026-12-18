#pragma once

#include "prism_s2/mock_crypto.h"

#include <iosfwd>

namespace prism_s2 {

constexpr double kDefaultRhoReq = 0.8;
constexpr unsigned kDefaultMaxDepth = 4;

struct Config {
    double rho_req = kDefaultRhoReq;
    unsigned max_depth = kDefaultMaxDepth;
    std::uint64_t seed = 1;
};

struct QuerierInput { SyntheticQuery region; };
struct ResponderInput { CellId p; std::string data; };
struct Phase1Bits { bool inside; bool boundary; };
enum class CoarseAction { Accept, Reject, Refine };
CoarseAction phase1_action(Phase1Bits bits);

// This view contains no CellIds, per-cell matches, counts, weights or bounds.
struct QuerierOutput {
    Phase1Bits coarse_bits{};
    std::vector<ComparisonBits> comparison_bits;
    bool accepted = false;
    std::optional<std::string> data;
};

struct CoverageBounds { double lower; double upper; };
enum class DecisionReason {
    CompleteInside, CompleteOutside, LowerBoundReached,
    UpperBoundInsufficient, MaxDepthUnresolved
};
const char* to_string(DecisionReason reason);

struct RoundReport {
    unsigned depth = 0;
    unsigned level = 0;
    std::size_t cells = 0;
    std::size_t inside = 0;
    std::size_t boundary = 0;
    std::size_t outside = 0;
    double partition_area = 0;
    CoverageBounds bounds{0, 1};
};

struct Timings {
    double geometry_preprocessing_ms = 0;
    double phase1_ms = 0;
    double phase2_ms = 0;
    double phase3_ms = 0;
    double total_ms = 0;
    double online_ms() const { return phase1_ms + phase2_ms + phase3_ms; }
};

// Test-controller diagnostics, NEVER a protocol output to Q.
struct ControllerReport {
    Config config;
    unsigned initial_level = 0;
    unsigned refinement_depth = 0;
    DecisionReason reason = DecisionReason::MaxDepthUnresolved;
    CoverageBounds final_bounds{0, 1};
    std::vector<RoundReport> rounds;
    Timings timings;
    // Neither a network implementation nor a cryptographic cost model exists.
    std::optional<std::uint64_t> actual_communication_bytes;
    std::optional<std::uint64_t> estimated_communication_bytes;
};

struct SimulationResult { QuerierOutput querier; ControllerReport controller; };

class MockController {
public:
    SimulationResult run(const SyntheticGeometry& geometry, const QuerierInput& q,
                         const ResponderInput& r, Config config = {}) const;

private:
    CoarseAction phase1(const SyntheticGeometry& geometry, const QuerierInput& q,
                        const ResponderInput& r, std::mt19937_64& rng,
                        SimulationResult& result) const;
    void phase2(const SyntheticGeometry& geometry, const QuerierInput& q,
                const ResponderInput& r, std::mt19937_64& rng,
                SimulationResult& result) const;
    void phase3(const ResponderInput& r, SimulationResult& result) const;
};

// Debug CSV is explicitly a controller artifact, not a party transcript.
void write_csv_header(std::ostream& out);
void write_csv_report(std::ostream& out, const std::string& scenario,
                      const SimulationResult& result, double reference_coverage);

}  // namespace prism_s2
