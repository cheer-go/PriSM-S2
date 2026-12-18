#include "prism_s2/crypto.h"

#include <coproto/Socket/AsioSocket.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <sys/resource.h>

namespace {
using namespace prism_s2;
using namespace prism_s2::crypto;

std::uint64_t number(const std::string& text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
        throw std::invalid_argument("invalid nonnegative integer");
    }
    std::size_t used = 0;
    const auto value = std::stoull(text, &used);
    if (used != text.size()) { throw std::invalid_argument("invalid integer suffix"); }
    return value;
}

unsigned small_number(const std::string& text) {
    const auto value = number(text);
    if (value > std::numeric_limits<unsigned>::max()) { throw std::invalid_argument("integer overflow"); }
    return static_cast<unsigned>(value);
}

std::string unhex(const std::string& text) {
    if (text.size() % 2) { throw std::invalid_argument("odd hex length"); }
    std::string bytes;
    for (std::size_t i = 0; i < text.size(); i += 2) {
        if (text.substr(i, 2).find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
            throw std::invalid_argument("invalid hex data");
        }
        bytes.push_back(static_cast<char>(std::stoul(text.substr(i, 2), nullptr, 16)));
    }
    return bytes;
}

std::string hex(const std::string& bytes) {
    std::ostringstream out;
    for (unsigned char byte : bytes) { out << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte); }
    return out.str();
}

std::uint64_t peak_rss_bytes() {
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) { return 0; }
    // Linux reports ru_maxrss in KiB.
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::map<std::string, std::string> options;
        for (int i = 1; i < argc; i += 2) {
            if (i + 1 >= argc) { throw std::invalid_argument("option requires value"); }
            const std::string key = argv[i];
            if (key != "--role" && key != "--address" && key != "--input" && key != "--rho" &&
                key != "--max-depth" && key != "--initial-level" && key != "--root-count" &&
                key != "--payload-capacity" && key != "--component-test" && key != "--prepared-geometry" &&
                key != "--refinement-mode" && key != "--filter-only") {
                throw std::invalid_argument("unknown option: " + key);
            }
            if (!options.emplace(key, argv[i + 1]).second) { throw std::invalid_argument("duplicate option"); }
        }
        if (options["--role"] != "querier" && options["--role"] != "responder") {
            throw std::invalid_argument("--role querier|responder required");
        }
        const auto role = options["--role"] == "querier" ? Role::Querier : Role::Responder;
        Parameters p;
        if (options.count("--rho")) {
            std::size_t used = 0;
            p.rho_req = std::stod(options["--rho"], &used);
            if (used != options["--rho"].size()) { throw std::invalid_argument("rho suffix"); }
        }
        if (options.count("--max-depth")) { p.max_depth = small_number(options["--max-depth"]); }
        if (options.count("--initial-level")) { p.initial_level = small_number(options["--initial-level"]); }
        if (options.count("--root-count")) { p.root_count = small_number(options["--root-count"]); }
        if (options.count("--payload-capacity")) { p.payload_capacity = number(options["--payload-capacity"]); }
        if (const auto mode = options.find("--refinement-mode"); mode != options.end()) {
            if (mode->second != "adaptive" && mode->second != "fixed_rounds") {
                throw std::invalid_argument("invalid refinement mode");
            }
            p.fixed_rounds = mode->second == "fixed_rounds";
        }
        if (options.count("--filter-only")) {
            if (options["--filter-only"] != "true" || options["--prepared-geometry"] != "s2" ||
                options.count("--component-test")) {
                throw std::invalid_argument("--filter-only true requires prepared S2 geometry");
            }
            p.filter_only = true;
        }
        validate_parameters(p);
        if (!options.count("--address")) { throw std::invalid_argument("--address host:port required"); }
        const bool component_test = options.count("--component-test") != 0;
        const bool prepared = options.count("--prepared-geometry") != 0;
        if (prepared && options["--prepared-geometry"] != "s2") {
            throw std::invalid_argument("--prepared-geometry requires s2");
        }
        std::vector<std::vector<QueryCell>> q_rounds(p.max_depth + 1);
        std::vector<ResponderGeometryRound> r_rounds(p.max_depth + 1);
        SyntheticQuery query;
        CellId cell;
        std::string data;
        if (!component_test) {
            if (!options.count("--input")) { throw std::invalid_argument("--input private file required"); }
            std::ifstream input(options["--input"]);
            if (!input) { throw std::runtime_error("cannot open own private input"); }
            if (prepared) {
                // Q file: depth S2CellId class(1=inside,2=boundary).
                // R file: first line payload hex, then depth S2CellId lower upper.
                if (role == Role::Responder) {
                    std::string encoded;
                    std::getline(input, encoded);
                    data = unhex(encoded);
                    if (data.size() > p.payload_capacity) { throw std::invalid_argument("data exceeds capacity"); }
                }
                std::string depth_text, id_text, first, second;
                while (input >> depth_text) {
                    if (!(input >> id_text >> first)) { throw std::invalid_argument("incomplete geometry row"); }
                    const auto depth = small_number(depth_text);
                    const auto id = number(id_text);
                    if (depth > p.max_depth || id == 0) { throw std::invalid_argument("invalid geometry key"); }
                    const CellId key{1, depth, id};
                    if (role == Role::Querier) {
                        const auto classification = number(first);
                        if (classification != 1 && classification != 2) { throw std::invalid_argument("invalid classification"); }
                        if (p.filter_only && classification != 1) {
                            throw std::invalid_argument("filter-only requires an empty boundary set");
                        }
                        q_rounds[depth].push_back({key, classification == 1});
                    } else {
                        if (!(input >> second)) { throw std::invalid_argument("missing upper weight"); }
                        const auto lower = number(first), upper = number(second);
                        if (lower > upper || upper > kRootAreaUnits * 2) { throw std::invalid_argument("invalid area interval"); }
                        r_rounds[depth].cells.push_back(key);
                        r_rounds[depth].lower_weights.push_back(lower);
                        r_rounds[depth].upper_weights.push_back(upper);
                    }
                }
            } else if (role == Role::Querier) {
                std::map<std::uint32_t, std::vector<AreaInterval>> regions;
                std::string root, begin, end;
                while (input >> root) {
                    if (!(input >> begin >> end)) { throw std::invalid_argument("incomplete Q interval"); }
                    regions[small_number(root)].push_back({number(begin), number(end)});
                }
                query = SyntheticQuery(std::move(regions));
                SyntheticGeometry(p.initial_level, p.root_count).validate_query(query);
            } else {
                std::string root;
                if (!std::getline(input, root)) { throw std::invalid_argument("missing R root"); }
                cell.root = small_number(root);
                std::string encoded;
                if (!std::getline(input, encoded)) { encoded.clear(); }
                data = unhex(encoded);
                if (data.size() > p.payload_capacity) { throw std::invalid_argument("data exceeds capacity"); }
                SyntheticGeometry(p.initial_level, p.root_count).area_units(cell);
            }
        }
        Session session(role, coproto::asioConnect(options["--address"], role == Role::Querier));
        if (component_test) {
            std::cout << component_self_test(session) << '\n';
            return 0;
        }
        PartyReport report;
        if (prepared) {
            report = role == Role::Querier
                ? run_prepared_querier(session, [&](unsigned d) { return q_rounds.at(d); }, p)
                : run_prepared_responder(session, [&](unsigned d) { return r_rounds.at(d); }, data, p);
        } else {
            report = role == Role::Querier ? run_querier(session, query, p)
                                           : run_responder(session, cell, data, p);
        }
        std::cout << std::setprecision(17)
                  << "{\"role\":\"" << options["--role"] << "\",\"accepted\":";
        if (role == Role::Querier) { std::cout << (report.accepted ? "true" : "false"); }
        else { std::cout << "null"; }
        std::cout << ",\"reason\":\"" << report.reason << "\",\"depth\":" << report.depth
                  << ",\"data_hex\":";
        if (report.data) { std::cout << '"' << hex(*report.data) << '"'; }
        else { std::cout << "null"; }
        std::cout << ",\"geometry_ms\":" << report.geometry_ms
                  << ",\"phase1_ms\":" << report.phase1_ms
                  << ",\"phase2_ms\":" << report.phase2_ms
                  << ",\"phase3_ms\":" << report.phase3_ms
                  << ",\"total_ms\":" << report.total_ms
                  << ",\"bytes_sent\":" << report.bytes_sent
                  << ",\"bytes_received\":" << report.bytes_received
                  << ",\"peak_rss_bytes\":" << peak_rss_bytes();
        if (options.count("--refinement-mode") || p.filter_only) {
            std::cout << ",\"first_decision_depth\":";
            if (report.first_decision_depth) { std::cout << *report.first_decision_depth; }
            else { std::cout << "null"; }
            std::cout << ",\"payload_ot_calls\":" << report.payload_ot_calls;
        }
        std::cout << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "real-crypto party failed: " << error.what() << '\n';
        return 1;
    }
}
