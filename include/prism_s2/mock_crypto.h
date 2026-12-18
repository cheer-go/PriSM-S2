#pragma once

#include "prism_s2/geometry.h"

#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace prism_s2 {

using Label = std::uint64_t;
struct QBooleanShare { bool value; };
struct RBooleanShare { bool value; };
struct BooleanShares { QBooleanShare q; RBooleanShare r; };
struct QArithmeticShare { std::uint64_t value; };
struct RArithmeticShare { std::uint64_t value; };
struct ArithmeticShares { QArithmeticShare q; RArithmeticShare r; };
struct ComparisonBits { bool accept; bool possible; };

// All adapters below are centralized, non-cryptographic mocks. Paired shares
// belong to the test controller; each simulated party uses its own share only.
class MockOpprf {
public:
    MockOpprf(std::uint64_t seed, Label inside, Label boundary);
    void program_joint(const std::vector<CellId>& inside, const std::vector<CellId>& boundary);
    Label evaluate(CellId key) const;
    std::vector<Label> evaluate_batch(const std::vector<CellId>& keys) const;

private:
    std::uint64_t seed_;
    Label inside_;
    Label boundary_;
    std::map<CellId, Label> programmed_;
};

class MockPeqt {
public:
    bool equal_to_querier(Label q_label, Label r_value) const;
};

class MockSsPeqt {
public:
    explicit MockSsPeqt(std::uint64_t seed) : rng_(seed) {}
    BooleanShares equal_shares(Label q_label, Label r_value);

private:
    std::mt19937_64 rng_;
};

class MockB2A {
public:
    explicit MockB2A(std::uint64_t seed) : rng_(seed) {}
    ArithmeticShares convert(QBooleanShare q, RBooleanShare r);

private:
    std::mt19937_64 rng_;
};

class MockOtMsb {
public:
    explicit MockOtMsb(std::uint64_t seed) : rng_(seed) {}
    BooleanShares msb_shares(QArithmeticShare q, RArithmeticShare r);
    ComparisonBits compare_to_querier(ArithmeticShares lower_area,
                                     ArithmeticShares upper_area, double rho_req);

private:
    std::mt19937_64 rng_;
};

class MockOt {
public:
    std::optional<std::string> select_to_querier(
        const std::pair<std::optional<std::string>, std::optional<std::string>>& messages,
        bool choice) const;
};

}  // namespace prism_s2
