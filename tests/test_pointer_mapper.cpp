#include <iostream>
#include <string_view>

#include "hand_pointer/pointer_mapper.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

hand_pointer::HandObservation observation(std::int64_t timestamp_ns) {
    hand_pointer::HandObservation value;
    value.found = true;
    value.timestamp_ns = timestamp_ns;
    value.wrist.position_m = Eigen::Vector3d(0.0, 0.0, -0.5);
    value.index_tip.position_m = Eigen::Vector3d(0.0, 0.0, -0.7);
    value.thumb_tip.position_m = Eigen::Vector3d(0.02, 0.0, -0.6);
    return value;
}

void test_aim_and_select_mapping() {
    hand_pointer::PointerMapper mapper;
    constexpr std::int64_t ms = 1'000'000;
    const hand_pointer::PinchEvent pinch{true, false};
    const auto sample =
        mapper.map(observation(1000 * ms), 1010 * ms, pinch);

    check(sample.tracked, "fresh hand sample is tracked");
    check((sample.aim_origin_m - Eigen::Vector3d(0.0, 0.0, -0.5)).norm() <
              1e-12,
          "aim origin is the wrist");
    check((sample.aim_forward - Eigen::Vector3d(0.0, 0.0, -1.0)).norm() <
              1e-12,
          "aim direction points from wrist to index tip");
    check(sample.select_pressed, "pressed event is forwarded");
    check(!sample.select_released, "release event is not invented");
}

void test_stale_missing_and_degenerate_hand_are_not_tracked() {
    hand_pointer::PointerMapper mapper;
    constexpr std::int64_t ms = 1'000'000;
    const hand_pointer::PinchEvent no_event;
    check(!mapper.map(observation(1000 * ms), 1101 * ms, no_event).tracked,
          "sample older than 100ms is not tracked");
    check(mapper.map(observation(1000 * ms), 1100 * ms, no_event).tracked,
          "sample exactly 100ms old is still tracked");

    auto missing = observation(1000 * ms);
    missing.found = false;
    check(!mapper.map(missing, 1010 * ms, no_event).tracked,
          "missing hand is not tracked");

    auto degenerate = observation(1000 * ms);
    degenerate.index_tip.position_m = degenerate.wrist.position_m;
    check(!mapper.map(degenerate, 1010 * ms, no_event).tracked,
          "coincident wrist and index tip are not tracked");
}

}  // namespace

int main() {
    test_aim_and_select_mapping();
    test_stale_missing_and_degenerate_hand_are_not_tracked();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "pointer mapper tests passed\n";
    return 0;
}
