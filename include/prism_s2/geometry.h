#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <vector>

namespace prism_s2 {

// Stage A only: exact dyadic synthetic spherical-area units. Not S2 CellIds.
constexpr std::uint64_t kRootAreaUnits = std::uint64_t{1} << 52;
constexpr unsigned kMaxS2Level = 30;
constexpr unsigned kSyntheticMaxDepth = 25;

struct CellId {
    std::uint32_t root = 1;
    unsigned depth = 0;
    std::uint64_t path = 0;
};

bool operator<(CellId a, CellId b);
bool operator==(CellId a, CellId b);

struct AreaInterval {
    std::uint64_t begin;
    std::uint64_t end;
};

// Intervals are coordinates in an abstract area measure, not lat/lon or a map.
class SyntheticQuery {
public:
    explicit SyntheticQuery(std::map<std::uint32_t, std::vector<AreaInterval>> regions = {});
    const std::vector<AreaInterval>& intervals(std::uint32_t root) const;

private:
    friend class SyntheticGeometry;
    std::map<std::uint32_t, std::vector<AreaInterval>> regions_;
};

enum class CellClass { Inside, Outside, Boundary };

class SyntheticGeometry {
public:
    explicit SyntheticGeometry(unsigned initial_level = 10, std::uint32_t root_count = 2);
    unsigned initial_level() const { return initial_level_; }
    std::vector<CellId> roots() const;
    std::array<CellId, 4> children(CellId cell) const;
    std::vector<CellId> descendants(CellId root, unsigned depth) const;
    std::uint64_t area_units(CellId cell) const;
    double spherical_area(CellId cell) const;
    CellClass classify(CellId cell, const SyntheticQuery& query) const;
    void validate_query(const SyntheticQuery& query) const;

private:
    AreaInterval interval(CellId cell) const;
    unsigned initial_level_;
    std::uint32_t root_count_;
};

}  // namespace prism_s2
