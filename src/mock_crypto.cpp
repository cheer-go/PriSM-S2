#include "prism_s2/mock_crypto.h"

#include <cmath>
#include <stdexcept>

namespace prism_s2 {
namespace {

// Deterministic mixing is only a functional stand-in for off-domain OPPRF output.
std::uint64_t mix(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

}  // namespace

MockOpprf::MockOpprf(std::uint64_t seed, Label inside, Label boundary)
    : seed_(seed), inside_(inside), boundary_(boundary) {
    if (inside == boundary) {
        throw std::invalid_argument("OPPRF labels must differ");
    }
}

void MockOpprf::program_joint(const std::vector<CellId>& inside,
                              const std::vector<CellId>& boundary) {
    std::map<CellId, Label> next;
    for (auto key : inside) {
        next.emplace(key, inside_);
    }
    for (auto key : boundary) {
        if (!next.emplace(key, boundary_).second) {
            throw std::invalid_argument("duplicate or conflicting OPPRF programming key");
        }
    }
    programmed_ = std::move(next);
}

Label MockOpprf::evaluate(CellId key) const {
    const auto found = programmed_.find(key);
    if (found != programmed_.end()) {
        return found->second;
    }
    auto output = mix(mix(mix(seed_ ^ key.root) ^ key.depth) ^ key.path);
    // Eliminate accidental label matches in the logic fixture, not a security claim.
    while (output == inside_ || output == boundary_) {
        output = mix(output);
    }
    return output;
}

std::vector<Label> MockOpprf::evaluate_batch(const std::vector<CellId>& keys) const {
    std::vector<Label> result;
    result.reserve(keys.size());
    for (auto key : keys) {
        result.push_back(evaluate(key));
    }
    return result;
}

bool MockPeqt::equal_to_querier(Label q_label, Label r_value) const {
    return q_label == r_value;
}

BooleanShares MockSsPeqt::equal_shares(Label q_label, Label r_value) {
    const bool q = (rng_() & 1) != 0;
    return {{q}, {q != (q_label == r_value)}};
}

ArithmeticShares MockB2A::convert(QBooleanShare q, RBooleanShare r) {
    const auto mask = rng_();
    return {{mask}, {static_cast<std::uint64_t>(q.value != r.value) - mask}};
}

BooleanShares MockOtMsb::msb_shares(QArithmeticShare q, RArithmeticShare r) {
    const bool msb = ((q.value + r.value) >> 63) != 0;
    const bool mask = (rng_() & 1) != 0;
    return {{mask}, {mask != msb}};
}

ComparisonBits MockOtMsb::compare_to_querier(ArithmeticShares lower_area,
                                            ArithmeticShares upper_area, double rho_req) {
    if (!std::isfinite(rho_req) || rho_req <= 0 || rho_req > 1) {
        throw std::invalid_argument("rho_req must be finite and in (0, 1]");
    }
    const auto lower = lower_area.q.value + lower_area.r.value;
    const auto upper = upper_area.q.value + upper_area.r.value;
    if (lower > upper || upper > kRootAreaUnits) {
        throw std::invalid_argument("invalid shared area bounds");
    }
    // Scaling binary64 by 2^52 is exact. Integer areas require ceil(rho * A).
    // Differences are in [-2^52, 2^52], so the modulo-2^64 MSB is a sign bit.
    const auto threshold = static_cast<std::uint64_t>(std::ceil(std::ldexp(rho_req, 52)));
    lower_area.q.value -= threshold;
    upper_area.q.value -= threshold;
    const auto lower_sign = msb_shares(lower_area.q, lower_area.r);
    const auto upper_sign = msb_shares(upper_area.q, upper_area.r);
    // Only these two directed decision bits leave the mock controller.
    return {lower_sign.q.value == lower_sign.r.value,
            upper_sign.q.value == upper_sign.r.value};
}

std::optional<std::string> MockOt::select_to_querier(
    const std::pair<std::optional<std::string>, std::optional<std::string>>& messages,
    bool choice) const {
    return choice ? messages.second : messages.first;
}

}  // namespace prism_s2
