#include "prism_s2/fixtures.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

std::uint64_t parse_unsigned(const std::string& text) {
    if (text.empty() || text.front() == '-' || text.front() == '+') {
        throw std::invalid_argument("expected unsigned integer: " + text);
    }
    std::size_t used = 0;
    const auto value = std::stoull(text, &used);
    if (used != text.size()) {
        throw std::invalid_argument("invalid integer: " + text);
    }
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace prism_s2;
    try {
        Config config;
        unsigned initial_level = 10;
        std::string scenario = "all";
        bool custom_rho = false;
        bool custom_depth = false;
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--help") {
                std::cout << "Stage A: synthetic geometry / non-cryptographic mocks.\n"
                             "Controller debug CSV; not a party transcript.\n"
                             "Usage: prism_s2_experiment [--scenario all|NAME] [--rho R] "
                             "[--max-depth D] [--initial-level L] [--seed N]\n";
                return 0;
            }
            if (i + 1 == argc) {
                throw std::invalid_argument("missing value for " + option);
            }
            const std::string value = argv[++i];
            if (option == "--scenario") {
                scenario = value;
            } else if (option == "--rho") {
                std::size_t used = 0;
                config.rho_req = std::stod(value, &used);
                if (used != value.size()) {
                    throw std::invalid_argument("invalid rho_req");
                }
                custom_rho = true;
            } else if (option == "--max-depth" || option == "--initial-level") {
                const auto number = parse_unsigned(value);
                if (number > std::numeric_limits<unsigned>::max()) {
                    throw std::invalid_argument("integer exceeds unsigned range");
                }
                if (option == "--max-depth") {
                    config.max_depth = static_cast<unsigned>(number);
                    custom_depth = true;
                } else {
                    initial_level = static_cast<unsigned>(number);
                }
            } else if (option == "--seed") {
                config.seed = parse_unsigned(value);
            } else {
                throw std::invalid_argument("unknown option: " + option);
            }
        }
        const SyntheticGeometry geometry(initial_level);
        const auto names = scenario == "all" ? fixture_names() : std::vector<std::string>{scenario};
        write_csv_header(std::cout);
        for (const auto& name : names) {
            const auto fixture = make_fixture(name);
            auto case_config = config;
            if (!custom_depth && name == "max_depth_rejection") {
                case_config.max_depth = 2;
            }
            if (!custom_rho && name == "threshold_equal") {
                case_config.rho_req = 0.75;
            }
            const auto result = MockController{}.run(geometry, fixture.q, fixture.r, case_config);
            write_csv_report(std::cout, name, result, fixture.reference_coverage);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
