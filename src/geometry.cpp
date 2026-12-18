#include "prism_s2/geometry.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace prism_s2 {

bool operator<(CellId a, CellId b) {
    return std::tie(a.root, a.depth, a.path) < std::tie(b.root, b.depth, b.path);
}

bool operator==(CellId a, CellId b) {
    return a.root == b.root && a.depth == b.depth && a.path == b.path;
}

SyntheticQuery::SyntheticQuery(std::map<std::uint32_t, std::vector<AreaInterval>> regions)
    : regions_(std::move(regions)) {
    for (auto& entry : regions_) {
        if (entry.first == 0) {
            throw std::invalid_argument("synthetic root ids start at 1");
        }
        auto& intervals = entry.second;
        for (const auto& interval : intervals) {
            if (interval.begin >= interval.end || interval.end > kRootAreaUnits) {
                throw std::invalid_argument("invalid synthetic area interval");
            }
        }
        std::sort(intervals.begin(), intervals.end(), [](auto a, auto b) {
            return a.begin < b.begin;
        });
        std::vector<AreaInterval> merged;
        for (auto interval : intervals) {
            if (!merged.empty() && interval.begin <= merged.back().end) {
                merged.back().end = std::max(merged.back().end, interval.end);
            } else {
                merged.push_back(interval);
            }
        }
        intervals = std::move(merged);
    }
}

const std::vector<AreaInterval>& SyntheticQuery::intervals(std::uint32_t root) const {
    static const std::vector<AreaInterval> empty;
    const auto found = regions_.find(root);
    return found == regions_.end() ? empty : found->second;
}

SyntheticGeometry::SyntheticGeometry(unsigned initial_level, std::uint32_t root_count)
    : initial_level_(initial_level), root_count_(root_count) {
    if (initial_level > kMaxS2Level || root_count == 0) {
        throw std::invalid_argument("invalid initial level or empty synthetic universe");
    }
}

std::vector<CellId> SyntheticGeometry::roots() const {
    std::vector<CellId> result;
    for (std::uint64_t id = 1; id <= root_count_; ++id) {
        result.push_back({static_cast<std::uint32_t>(id), 0, 0});
    }
    return result;
}

AreaInterval SyntheticGeometry::interval(CellId cell) const {
    if (cell.root == 0 || cell.root > root_count_ || cell.depth > kSyntheticMaxDepth ||
        cell.depth > kMaxS2Level - initial_level_ ||
        cell.path >= (std::uint64_t{1} << (2 * cell.depth))) {
        throw std::invalid_argument("invalid synthetic CellId or level");
    }
    AreaInterval range{0, kRootAreaUnits};
    for (unsigned d = 0; d < cell.depth; ++d) {
        const unsigned digit = (cell.path >> (2 * (cell.depth - d - 1))) & 3;
        const auto area = range.end - range.begin;
        if (d == 0) {
            // Unequal areas deliberately expose count-based coverage mistakes.
            const std::array<std::uint64_t, 5> offsets{0, area / 8, area / 4, area / 2, area};
            range = {range.begin + offsets[digit], range.begin + offsets[digit + 1]};
        } else {
            const auto begin = range.begin + digit * (area / 4);
            range = {begin, begin + area / 4};
        }
    }
    return range;
}

std::array<CellId, 4> SyntheticGeometry::children(CellId cell) const {
    interval(cell);
    if (cell.depth >= kSyntheticMaxDepth || cell.depth >= kMaxS2Level - initial_level_) {
        throw std::invalid_argument("subdivision exceeds synthetic resolution or S2 level limit");
    }
    std::array<CellId, 4> result{};
    for (unsigned i = 0; i < 4; ++i) {
        result[i] = {cell.root, cell.depth + 1, (cell.path << 2) | i};
    }
    return result;
}

std::vector<CellId> SyntheticGeometry::descendants(CellId root, unsigned depth) const {
    interval(root);
    if (depth < root.depth || depth > kSyntheticMaxDepth ||
        depth > kMaxS2Level - initial_level_) {
        throw std::invalid_argument("invalid descendant depth");
    }
    std::vector<CellId> result{root};
    for (unsigned d = root.depth; d < depth; ++d) {
        std::vector<CellId> next;
        next.reserve(result.size() * 4);
        for (const auto cell : result) {
            const auto subcells = children(cell);
            next.insert(next.end(), subcells.begin(), subcells.end());
        }
        result = std::move(next);
    }
    return result;
}

std::uint64_t SyntheticGeometry::area_units(CellId cell) const {
    const auto range = interval(cell);
    return range.end - range.begin;
}

double SyntheticGeometry::spherical_area(CellId cell) const {
    return std::ldexp(static_cast<double>(area_units(cell)), -52);
}

CellClass SyntheticGeometry::classify(CellId cell, const SyntheticQuery& query) const {
    const auto range = interval(cell);
    bool intersects = false;
    for (const auto& part : query.intervals(cell.root)) {
        if (part.begin <= range.begin && range.end <= part.end) {
            return CellClass::Inside;
        }
        // Closed intervals: a zero-area boundary contact is conservatively boundary.
        intersects = intersects || (part.begin <= range.end && range.begin <= part.end);
    }
    return intersects ? CellClass::Boundary : CellClass::Outside;
}

void SyntheticGeometry::validate_query(const SyntheticQuery& query) const {
    for (const auto& entry : query.regions_) {
        if (entry.first > root_count_) {
            throw std::invalid_argument("query root outside the public synthetic universe");
        }
    }
}

}  // namespace prism_s2
