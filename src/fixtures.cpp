#include "prism_s2/fixtures.h"

#include <stdexcept>

namespace prism_s2 {

std::vector<std::string> fixture_names() {
    return {"complete_inside", "complete_outside", "high_coverage", "low_coverage",
            "multi_round", "max_depth_rejection", "threshold_equal"};
}

Fixture make_fixture(const std::string& name) {
    std::uint64_t covered = 0;
    double reference = 0;
    if (name == "complete_inside") {
        covered = kRootAreaUnits;
        reference = 1;
    } else if (name == "complete_outside") {
        covered = 0;
        reference = 0;
    } else if (name == "high_coverage") {
        covered = kRootAreaUnits / 8 * 7;
        reference = 0.875;
    } else if (name == "low_coverage") {
        covered = kRootAreaUnits / 2;
        reference = 0.5;
    } else if (name == "multi_round" || name == "max_depth_rejection") {
        covered = kRootAreaUnits / 16 * 13;
        reference = 0.8125;
    } else if (name == "threshold_equal") {
        covered = kRootAreaUnits / 4 * 3;
        reference = 0.75;
    } else {
        throw std::invalid_argument("unknown fixture: " + name);
    }
    std::map<std::uint32_t, std::vector<AreaInterval>> regions;
    if (covered != 0) {
        regions[1].push_back({0, covered});
    }
    return {name, {SyntheticQuery(std::move(regions))}, {{1, 0, 0}, "traffic-data"}, reference};
}

}  // namespace prism_s2
