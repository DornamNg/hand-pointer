#include <cmath>
#include <iostream>
#include <string_view>

#include "hand_pointer/one_euro_filter.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_constant_and_invalid_time() {
    hand_pointer::OneEuroFilter3 filter;
    constexpr std::int64_t ms = 1'000'000;
    const Eigen::Vector3d value(0.1, -0.2, 0.5);
    const auto first = filter.filter(value, 1000 * ms);
    check((first - value).norm() < 1e-12,
          "first filter sample is returned unchanged");

    Eigen::Vector3d stable = value;
    for (int index = 1; index <= 30; ++index) {
        stable = filter.filter(value, (1000 + index * 22) * ms);
    }
    check((stable - value).norm() < 1e-9,
          "constant input remains stable");

    const auto same_time = filter.filter(Eigen::Vector3d(1.0, 2.0, 3.0),
                                        1660 * ms);
    check((same_time - value).norm() < 1e-9,
          "same timestamp keeps the prior filtered value");
    const auto backward = filter.filter(Eigen::Vector3d(1.0, 2.0, 3.0),
                                        1500 * ms);
    check((backward - value).norm() < 1e-9,
          "backward timestamp keeps the prior filtered value");
}

void test_motion_reduces_a_single_jump() {
    hand_pointer::OneEuroFilter3 filter;
    constexpr std::int64_t ms = 1'000'000;
    filter.filter(Eigen::Vector3d::Zero(), 1000 * ms);
    const auto filtered =
        filter.filter(Eigen::Vector3d(0.1, 0.0, 0.0), 1022 * ms);
    check(filtered.x() > 0.0 && filtered.x() < 0.1,
          "one noisy jump is attenuated");
}

}  // namespace

int main() {
    test_constant_and_invalid_time();
    test_motion_reduces_a_single_jump();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "one euro filter tests passed\n";
    return 0;
}
