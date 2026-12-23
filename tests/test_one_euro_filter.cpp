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

/// Depth noise dominates aim jitter, so the default config smooths z harder
/// than x/y (Gate 1 clip 02: 3D aim RMS 0.431 deg vs x/y-only 0.105 deg).
void test_depth_axis_is_smoothed_more_than_image_plane() {
    constexpr std::int64_t ms = 1'000'000;
    hand_pointer::OneEuroFilter3 filter;
    filter.filter(Eigen::Vector3d::Zero(), 1000 * ms);
    const auto step =
        filter.filter(Eigen::Vector3d(0.1, 0.0, 0.1), 1000 * ms + 66'666'667);
    check(step.x() > 0.0 && step.x() < 0.1, "x step is attenuated");
    check(step.z() > 0.0 && step.z() < 0.1, "z step is attenuated");
    check(step.z() < step.x(),
          "z moves less than x under the same step: depth is smoothed more");

    // Same cutoff on all axes has to stay symmetric.
    hand_pointer::OneEuroFilterConfig iso;
    iso.depth_min_cutoff_hz = iso.min_cutoff_hz;
    hand_pointer::OneEuroFilter3 symmetric(iso);
    symmetric.filter(Eigen::Vector3d::Zero(), 1000 * ms);
    const auto equal_step =
        symmetric.filter(Eigen::Vector3d(0.1, 0.0, 0.1),
                         1000 * ms + 66'666'667);
    check(std::abs(equal_step.x() - equal_step.z()) < 1e-12,
          "equal cutoffs give equal x and z response");
}

}  // namespace

int main() {
    test_constant_and_invalid_time();
    test_motion_reduces_a_single_jump();
    test_depth_axis_is_smoothed_more_than_image_plane();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "one euro filter tests passed\n";
    return 0;
}
