#include <s2/s2cell.h>
#include <s2/s2cell_id.h>
#include <s2/s2error.h>
#include <s2/s2latlng.h>
#include <s2/s2loop.h>
#include <s2/s2polygon.h>
#include <s2/s2region_coverer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr std::uint64_t kScale = std::uint64_t{1} << 52;
// ExactArea sums two S2::Area triangles (documented max about 5e-15 sr each).
// Double that budget to cover vertex/normalization and arithmetic rounding.
constexpr long double kCellAreaError = 2e-14L;
struct Sensor { std::string id; double lat; double lon; S2CellId p; };
struct CellWeight { S2CellId id; std::uint64_t lower; std::uint64_t upper; double area; };

int classify(const S2Polygon& query, S2CellId id) {
    const S2Cell cell(id);
    if (query.Contains(cell)) { return 1; }
    return query.MayIntersect(cell) ? 2 : 0;
}

std::vector<CellWeight> weights(S2CellId p, unsigned depth) {
    const long double parent = S2Cell(p).ExactArea();
    if (parent <= kCellAreaError) { throw std::runtime_error("P area below numerical resolution"); }
    std::vector<CellWeight> result;
    for (auto id = p.child_begin(p.level() + depth); id != p.child_end(p.level() + depth); id = id.next()) {
        const double area = S2Cell(id).ExactArea();
        const long double low = std::max(0.0L, static_cast<long double>(area) - kCellAreaError);
        const long double high = static_cast<long double>(area) + kCellAreaError;
        // Directed outward rounding, NEVER add tolerance to the acceptance bound.
        const auto lower = static_cast<std::uint64_t>(std::floor(std::nextafter(
            low / (parent + kCellAreaError) * kScale, 0.0L)));
        const auto upper = static_cast<std::uint64_t>(std::ceil(std::nextafter(
            high / (parent - kCellAreaError) * kScale, INFINITY)));
        result.push_back({id, lower, upper, area});
    }
    return result;
}

void check_output(const std::ofstream& output) {
    if (!output) { throw std::runtime_error("cannot write geometry output"); }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        // Inputs are test-harness data. Q files depend ONLY on polygon vertices;
        // R files depend ONLY on that sensor's own coordinates. Oracle is separate.
        if (argc != 6) {
            throw std::invalid_argument("usage: prism_s2_geography sensors.txt vertices.txt output_dir L0 d_max");
        }
        const auto start = std::chrono::steady_clock::now();
        const unsigned level = std::stoul(argv[4]), maximum = std::stoul(argv[5]);
        if (level > 16 || maximum > 4 || level + maximum > 20) {
            throw std::invalid_argument("dataset experiment requires L0<=16 and d_max<=4");
        }
        const std::filesystem::path output_dir(argv[3]);
        std::filesystem::create_directories(output_dir);
        std::ifstream locations(argv[1]), vertices(argv[2]);
        if (!locations || !vertices) { throw std::invalid_argument("cannot open input"); }
        std::vector<Sensor> sensors;
        Sensor sensor;
        while (locations >> sensor.id >> sensor.lat >> sensor.lon) {
            if (!S2LatLng::FromDegrees(sensor.lat, sensor.lon).is_valid()) {
                throw std::invalid_argument("invalid lat/lon");
            }
            sensor.p = S2CellId(S2LatLng::FromDegrees(sensor.lat, sensor.lon)).parent(level);
            sensors.push_back(sensor);
        }
        std::map<std::string, std::vector<S2Point>> points;
        std::string name;
        double lat, lon;
        while (vertices >> name >> lat >> lon) {
            const auto ll = S2LatLng::FromDegrees(lat, lon);
            if (!ll.is_valid()) { throw std::invalid_argument("invalid query vertex"); }
            points[name].push_back(ll.ToPoint());
        }
        if (sensors.empty() || points.empty()) { throw std::invalid_argument("empty geography inputs"); }
        std::map<std::string, std::unique_ptr<S2Polygon>> queries;
        std::size_t max_roots = 0;
        std::ofstream mapping(output_dir / "sensor_s2_cells.csv");
        mapping << "sensor_id,latitude,longitude,s2_cell_id,s2_token,L0,p_area_sr\n" << std::setprecision(17);
        for (auto& entry : points) {
            auto loop = std::make_unique<S2Loop>(entry.second);
            loop->Normalize();
            if (!loop->IsValid()) { throw std::invalid_argument("invalid polygon loop"); }
            auto query = std::make_unique<S2Polygon>(std::move(loop));
            if (!query->IsValid() || query->is_empty()) { throw std::invalid_argument("invalid query polygon"); }
            S2RegionCoverer::Options options;
            options.set_fixed_level(level);
            S2RegionCoverer coverer(options);
            std::vector<S2CellId> roots;
            coverer.GetCovering(*query, &roots);
            max_roots = std::max(max_roots, roots.size());
            std::ofstream q_file(output_dir / (entry.first + ".qgeom"));
            for (unsigned d = 0; d <= maximum; ++d) {
                for (auto root : roots) {
                    for (auto id = root.child_begin(level + d); id != root.child_end(level + d); id = id.next()) {
                        const auto c = classify(*query, id);
                        if (c) { q_file << d << ' ' << id.id() << ' ' << c << '\n'; }
                    }
                }
            }
            check_output(q_file);
            queries.emplace(entry.first, std::move(query));
        }
        std::ofstream oracle(output_dir / "geometry_oracle.csv");
        oracle << "query_id,sensor_id,depth,cells,inside,boundary,outside,p_area_sr,"
                  "partition_area_sr,raw_lower_units,raw_upper_units,lower,upper,reference_coverage,"
                  "reference_error,reference_contains_threshold_note\n" << std::setprecision(17);
        for (const auto& s : sensors) {
            const double area = S2Cell(s.p).ExactArea();
            mapping << s.id << ',' << s.lat << ',' << s.lon << ',' << s.p.id() << ','
                    << s.p.ToToken() << ',' << level << ',' << area << '\n';
            std::vector<std::vector<CellWeight>> rounds;
            std::ofstream r_file(output_dir / (s.id + ".rgeom"));
            for (unsigned d = 0; d <= maximum; ++d) {
                rounds.push_back(weights(s.p, d));
                for (const auto& cell : rounds.back()) {
                    r_file << d << ' ' << cell.id.id() << ' ' << cell.lower << ' ' << cell.upper << '\n';
                }
            }
            check_output(r_file);
            const S2Polygon p_polygon{S2Cell(s.p)};
            for (const auto& q : queries) {
                S2Polygon intersection;
                intersection.InitToIntersection(p_polygon, *q.second);
                if (!intersection.IsValid()) { throw std::runtime_error("invalid spherical intersection"); }
                const double reference = std::clamp(intersection.GetArea() / area, 0.0, 1.0);
                double reference_area_error = 2e-14;
                for (int loop = 0; loop < intersection.num_loops(); ++loop) {
                    reference_area_error += intersection.loop(loop)->GetCurvatureMaxError();
                }
                // Budget includes boolean-operation edge perturbation as well as
                // numerical area error, not a claim of exact real-world coverage.
                const double reference_error = std::min(1.0L,
                    (reference_area_error + kCellAreaError) / (area - kCellAreaError));
                double previous_lower = 0, previous_upper = 1;
                for (unsigned d = 0; d <= maximum; ++d) {
                    std::uint64_t lower = 0, upper = 0;
                    std::size_t inside = 0, boundary = 0;
                    long double partition = 0;
                    for (const auto& cell : rounds[d]) {
                        const auto c = classify(*q.second, cell.id);
                        if (c == 1) { lower += cell.lower; ++inside; }
                        if (c != 0) { upper += cell.upper; }
                        boundary += c == 2;
                        partition += cell.area;
                    }
                    if (std::abs(partition - area) > (rounds[d].size() + 1) * kCellAreaError) {
                        throw std::runtime_error("S2 partition area conservation failed");
                    }
                    // Intersect successive conservative intervals. Earlier
                    // decisive rounds would stop, so tightening cannot change
                    // a later first-decisive protocol threshold outcome.
                    const double low = inside == rounds[d].size() ? 1.0 : std::ldexp(double(lower), -52);
                    const double high = inside + boundary == 0 ? 0.0 : std::min(1.0, std::ldexp(double(upper), -52));
                    previous_lower = std::max(previous_lower, low);
                    previous_upper = std::min(previous_upper, high);
                    if (previous_lower > reference + reference_error ||
                        reference - reference_error > previous_upper) {
                        throw std::runtime_error("conservative S2 bounds disagree with independent intersection");
                    }
                    oracle << q.first << ',' << s.id << ',' << d << ',' << rounds[d].size() << ','
                           << inside << ',' << boundary << ',' << rounds[d].size() - inside - boundary << ','
                           << area << ',' << double(partition) << ',' << lower << ',' << upper << ','
                           << previous_lower << ',' << previous_upper << ',' << reference << ','
                           << reference_error << ",numeric_reference_not_exact\n";
                }
            }
        }
        check_output(mapping);
        check_output(oracle);
        const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::cout << "{\"sensors\":" << sensors.size() << ",\"queries\":" << queries.size()
                  << ",\"minimum_public_roots\":" << max_roots << ",\"preprocessing_ms\":" << ms << "}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "S2 geography failed: " << e.what() << '\n';
        return 1;
    }
}
