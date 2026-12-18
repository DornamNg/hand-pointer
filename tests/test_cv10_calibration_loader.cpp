#include <algorithm>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "hand_pointer/cv10_calibration_loader.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::vector<std::uint8_t> read_fixture() {
    const auto path = std::filesystem::path(HAND_POINTER_CALIBRATION_PATH);
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

void test_locator_calibration() {
    const auto bytes = read_fixture();
    std::string error;
    const auto calibration =
        hand_pointer::parse_cv10_locator_calibration(bytes.data(),
                                                     bytes.size(), &error);
    check(calibration.has_value(), "locator calibration is parsed");
    if (!calibration.has_value()) {
        std::cerr << error << '\n';
        return;
    }

    check(std::abs(calibration->left.intrinsics(0, 0) - 235.07178345947582) <
              1e-9,
          "left fx matches the kit");
    check(std::abs(calibration->left.intrinsics(1, 1) - 235.30168969375404) <
              1e-9,
          "left fy matches the kit");
    check(std::abs(calibration->left.intrinsics(0, 2) - 320.85286829367607) <
              1e-9,
          "left cx matches the kit");
    check(std::abs(calibration->left.intrinsics(1, 2) - 244.4249110718963) <
              1e-9,
          "left cy matches the kit");
    check(std::abs(calibration->right.intrinsics(0, 0) -
                   234.81716117344303) < 1e-9,
          "right fx matches the kit");
    check(calibration->left.raw_distortion[0] >
              calibration->left.raw_distortion[1],
          "left radial distortion coefficients preserve sign");
    check(std::abs(calibration->left.distortion(3) - 0.043031495000551555) <
              1e-12,
          "OpenCV p2 coefficient is mapped from the kit");
    check(calibration->left.distortion_model == 1 &&
              calibration->right.distortion_model == 1,
          "distortion model is preserved");

    check((calibration->right_translation_m -
           Eigen::Vector3d(-0.11111069517552047, 0.01741646728619989,
                           -0.04623112144117964))
                  .norm() < 1e-9,
          "right camera translation matches kit tcm");

    // The kit stores the quaternion vector-first, (x, y, z, w); Eigen takes it
    // scalar-first. Getting that backwards is silent: the quaternion still
    // normalises, the translation sits at the same offset, and the pose simply
    // turns 179.26 deg instead of 49.82. Pin the angle so the order cannot
    // drift back unnoticed.
    const double trace = calibration->right_rotation.trace();
    const double angle_deg =
        std::acos(std::max(-1.0, std::min(1.0, (trace - 1.0) * 0.5))) *
        180.0 / 3.14159265358979323846;
    check(std::abs(angle_deg - 49.816) < 0.01,
          "the stored quaternion is read vector-first, giving a 49.8 deg cant");
    check(std::abs(calibration->right_rotation(1, 0)) > 0.2,
          "the cant is about the vertical axis, not a roll about the optical "
          "axis");
    check(std::abs(calibration->right_translation_m.norm() - 0.12159866983165485) <
              1e-9,
          "stereo baseline is 121.6mm");
}

void test_truncated_input_is_rejected() {
    const auto bytes = read_fixture();
    std::string error;
    check(!hand_pointer::parse_cv10_locator_calibration(
               bytes.data(), 0x27F, &error)
               .has_value(),
          "truncated calibration is rejected");
    check(!hand_pointer::parse_cv10_locator_calibration(nullptr, bytes.size(),
                                                        &error)
               .has_value(),
          "null calibration is rejected");
}

}  // namespace

int main() {
    test_locator_calibration();
    test_truncated_input_is_rejected();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "CV10 calibration loader tests passed\n";
    return 0;
}
