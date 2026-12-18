#pragma once

#include "prism_s2/protocol.h"

namespace prism_s2 {

struct Fixture {
    std::string name;
    QuerierInput q;
    ResponderInput r;
    // Analytically specified fixture truth, never supplied to the protocol.
    double reference_coverage;
};

std::vector<std::string> fixture_names();
Fixture make_fixture(const std::string& name);

}  // namespace prism_s2
