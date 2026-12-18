#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void check_near(double actual, double expected, double tolerance,
                std::string_view message) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::cerr << "FAIL: " << message << " (actual " << actual
                  << ", expected " << expected << ", tolerance " << tolerance
                  << ")\n";
        ++failures;
    }
}

constexpr double kDegrees = 180.0 / 3.14159265358979323846;

hand_pointer::StereoCalibration load_calibration() {
    std::ifstream input(HAND_POINTER_CALIBRATION_PATH, std::ios::binary);
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        bytes.data(), bytes.size(), &error);
    if (!calibration.has_value()) {
        std::cerr << "FAIL: cannot load the calibration fixture: " << error
                  << '\n';
        ++failures;
        return {};
    }
    return *calibration;
}

Eigen::Vector3d direction_at(double theta_deg, double azimuth_deg) {
    const double theta = theta_deg / kDegrees;
    const double azimuth = azimuth_deg / kDegrees;
    return {std::sin(theta) * std::cos(azimuth),
            std::sin(theta) * std::sin(azimuth), std::cos(theta)};
}

void test_coefficient_mapping(const hand_pointer::StereoCalibration& calib) {
    const auto skip_third = hand_pointer::make_kb4_camera(
        calib.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    check_near(skip_third.fx, 235.07178345947582, 1e-9,
               "left fx is carried over unchanged");
    check_near(skip_third.fy, 235.30168969375404, 1e-9,
               "left fy is carried over unchanged");
    check_near(skip_third.cx, 320.85286829367607, 1e-9,
               "left cx is carried over unchanged");
    check_near(skip_third.cy, 244.4249110718963, 1e-9,
               "left cy is carried over unchanged");

    const auto& raw = calib.left.raw_distortion;
    check_near(skip_third.k1, raw[0], 0.0, "k1 is raw[0]");
    check_near(skip_third.k2, raw[1], 0.0, "k2 is raw[1]");
    check_near(skip_third.k3, raw[3], 0.0,
               "k3 skips raw[2] and takes raw[3]");
    check_near(skip_third.k4, raw[4], 0.0, "k4 is raw[4]");
    check_near(skip_third.k3, 0.043031495000551555, 1e-15,
               "left k3 is the stored 0.043 coefficient");

    const auto first_four = hand_pointer::make_kb4_camera(
        calib.left, hand_pointer::Kb4CoefficientMapping::kFirstFourRaw);
    check_near(first_four.k3, raw[2], 0.0, "ablation k3 is raw[2]");
    check_near(first_four.k4, raw[3], 0.0, "ablation k4 is raw[3]");

    // The two mappings are indistinguishable near the optical axis and very
    // different at the edge: this is why a checkerboard has to be imaged with
    // corners close to the border.
    Eigen::Vector2d mid_skip_px;
    Eigen::Vector2d mid_first_px;
    Eigen::Vector2d edge_skip_px;
    Eigen::Vector2d edge_first_px;
    check(skip_third.project(direction_at(45.0, 0.0), &mid_skip_px) &&
              first_four.project(direction_at(45.0, 0.0), &mid_first_px),
          "45 degree rays project under both mappings");
    check(skip_third.project(direction_at(70.0, 0.0), &edge_skip_px) &&
              first_four.project(direction_at(70.0, 0.0), &edge_first_px),
          "70 degree rays project under both mappings");

    const double mid_difference = std::abs(mid_skip_px.x() - mid_first_px.x());
    check(mid_difference < 1.0,
          "the two mappings agree within 1px at 45 degrees");

    const double edge_distance =
        std::abs(edge_skip_px.x() - edge_first_px.x());
    if (edge_distance <= 20.0) {
        std::cerr << "edge distance was " << edge_distance << " px\n";
    }
    check(edge_distance > 20.0,
          "the two mappings differ by more than 20px at 70 degrees");
}

void test_optical_axis_and_round_trip(
    const hand_pointer::StereoCalibration& calib) {
    const auto camera = hand_pointer::make_kb4_camera(
        calib.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);

    Eigen::Vector2d center;
    check(camera.project(Eigen::Vector3d(0.0, 0.0, 1.0), &center),
          "the optical axis projects");
    check_near(center.x(), camera.cx, 1e-9, "optical axis lands on cx");
    check_near(center.y(), camera.cy, 1e-9, "optical axis lands on cy");

    Eigen::Vector2d scaled_center;
    check(camera.project(Eigen::Vector3d(0.0, 0.0, 7.5), &scaled_center),
          "a scaled optical axis projects");
    check_near(scaled_center.x(), camera.cx, 1e-9,
               "the projection is scale invariant");

    double worst_angle_error_deg = 0.0;
    for (int theta_deg = 5; theta_deg <= 70; theta_deg += 5) {
        for (int azimuth_deg = 0; azimuth_deg < 360; azimuth_deg += 30) {
            const Eigen::Vector3d ray =
                direction_at(static_cast<double>(theta_deg),
                             static_cast<double>(azimuth_deg));
            Eigen::Vector2d pixel;
            if (!camera.project(ray, &pixel)) {
                std::cerr << "FAIL: " << theta_deg << "deg ray failed to project\n";
                ++failures;
                continue;
            }
            Eigen::Vector3d recovered;
            if (!camera.unproject(pixel, &recovered)) {
                std::cerr << "FAIL: " << theta_deg << "deg pixel failed to unproject\n";
                ++failures;
                continue;
            }
            // Compare the vectors, not acos(): acos near 1 amplifies a 1e-16
            // dot-product error into a 1e-8 rad angle error.
            const double error_rad =
                std::asin(std::min(1.0, (ray.normalized().cross(
                                              recovered.normalized()))
                                             .norm()));
            worst_angle_error_deg =
                std::max(worst_angle_error_deg, error_rad * kDegrees);
        }
    }
    if (worst_angle_error_deg > 1e-7) {
        std::cerr << "worst round-trip error was " << worst_angle_error_deg
                  << " deg\n";
    }
    check(worst_angle_error_deg < 1e-7,
          "project/unproject round trips inside 1e-7 degrees");
}

void test_field_of_view_anchors(
    const hand_pointer::StereoCalibration& calib) {
    const auto camera = hand_pointer::make_kb4_camera(
        calib.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);

    Eigen::Vector3d ray;
    check(camera.unproject(Eigen::Vector2d(0.0, camera.cy), &ray),
          "the horizontal image edge unprojects");
    const double horizontal_deg =
        std::atan2(ray.head<2>().norm(), ray.z()) * kDegrees;
    check_near(horizontal_deg, 70.268, 0.05,
               "the horizontal edge is at 70.27 degrees");

    check(camera.unproject(Eigen::Vector2d(camera.cx, 0.0), &ray),
          "the vertical image edge unprojects");
    const double vertical_deg =
        std::atan2(ray.head<2>().norm(), ray.z()) * kDegrees;
    check_near(vertical_deg, 53.893, 0.05,
               "the vertical edge is at 53.89 degrees");

    std::cout << "horizontal_fov_deg=" << 2.0 * horizontal_deg
              << " vertical_fov_deg=" << 2.0 * vertical_deg << '\n';

    // fx * rd(1.25) = 326.9px against a 320.9px horizontal edge: the model is
    // calibrated just past the border, so the corners are extrapolation.
    const double max_radius_px = camera.fx * camera.max_normalized_radius();
    check_near(max_radius_px, 326.87, 0.05,
               "the valid radius is 326.9px on the left camera");
    check(max_radius_px > camera.cx,
          "the valid radius covers the horizontal edge");

    check(!camera.unproject(Eigen::Vector2d(0.0, 0.0), &ray),
          "the sensor corner lies outside the calibrated model");
    check(!camera.is_inside_valid_fov(Eigen::Vector2d(0.0, 0.0)),
          "the sensor corner is flagged as outside the model");
    check(camera.is_inside_valid_fov(Eigen::Vector2d(0.0, camera.cy)),
          "the horizontal edge is flagged as inside the model");
}

void test_valid_theta_limit(const hand_pointer::StereoCalibration& calib) {
    const auto camera = hand_pointer::make_kb4_camera(
        calib.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    Eigen::Vector2d pixel;

    check(camera.project(direction_at(71.5, 0.0), &pixel),
          "a 71.5 degree ray is still inside the shader clamp");
    check(!camera.project(direction_at(72.5, 0.0), &pixel),
          "a 72.5 degree ray is rejected by the shader clamp");
    check(!camera.project(Eigen::Vector3d(0.0, 0.0, -1.0), &pixel),
          "a ray behind the camera is rejected");
    check(!camera.project(Eigen::Vector3d(1.0, 0.0, 0.0), &pixel),
          "a ray on the focal plane is rejected");
    check(!camera.unproject(Eigen::Vector2d(0.0, camera.cy), nullptr),
          "a null output is rejected");
}

void test_stereo_rig_conventions(
    const hand_pointer::StereoCalibration& calib) {
    const auto as_recorded = hand_pointer::make_kb4_stereo_rig(
        calib, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kLeftToRight);
    check((as_recorded.right_rotation - calib.right_rotation).norm() < 1e-12,
          "the as-recorded rig keeps the stored rotation");
    check((as_recorded.right_translation_m -
           calib.right_translation_m).norm() < 1e-12,
          "the as-recorded rig keeps the stored translation");

    const Eigen::AngleAxisd rotation(as_recorded.right_rotation);
    // 49.82 deg about (0.015, -0.906, -0.423): the two world cameras look
    // outward from the nose, so the right one is turned away rather than
    // looking parallel. This number is the one the board measurements found
    // independently (50.19 deg about (0.018, -0.909, -0.418)); the 179.26 deg
    // that used to be asserted here was an artefact of reading the stored
    // quaternion scalar-first.
    check_near(rotation.angle() * kDegrees, 49.816, 0.1,
               "the recorded right-camera rotation is a 49.8 degree outward "
               "cant");
    check(rotation.axis().y() < -0.85,
          "the cant is mostly about the vertical axis, which is how a pair of "
          "eyes on a face is mounted");
    check(rotation.axis().z() < -0.3,
          "the cant also tips the right eye down, so it is not a pure yaw");
    check_near(as_recorded.right_translation_m.norm(), 0.1216, 0.001,
               "the recorded baseline is 121.6mm");

    const auto reversed = hand_pointer::make_kb4_stereo_rig(
        calib, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kRightToLeft);
    check((reversed.right_rotation * as_recorded.right_rotation -
           Eigen::Matrix3d::Identity()).norm() < 1e-9,
          "right-to-left inverts the stored rotation");
    check((reversed.right_rotation * as_recorded.right_translation_m +
           reversed.right_translation_m).norm() < 1e-9,
          "right-to-left keeps the baseline length and flips its direction");

    const auto flipped = hand_pointer::make_kb4_stereo_rig(
        calib, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kFlipYZ,
        hand_pointer::PoseDirection::kLeftToRight);
    check_near(flipped.right_translation_m.norm(), 0.1216, 0.001,
               "the F-conjugated rig keeps the baseline length");
    check_near(flipped.right_translation_m.z(),
               -as_recorded.right_translation_m.z(), 1e-12,
               "the F-conjugated rig flips the z component");
    check_near(flipped.right_translation_m.y(),
               -as_recorded.right_translation_m.y(), 1e-12,
               "the F-conjugated rig flips the y component");
    check(std::abs(flipped.right_rotation.determinant() - 1.0) < 1e-12,
          "conjugation by F still yields a proper rotation");
}

void test_reprojection() {
    hand_pointer::StereoCalibration synthetic;
    synthetic.left.intrinsics << 235.07178345947582, 0.0, 320.85286829367607,
                                 0.0, 235.30168969375404, 244.4249110718963,
                                 0.0, 0.0, 1.0;
    synthetic.right.intrinsics = synthetic.left.intrinsics;
    synthetic.left.raw_distortion = {0.22, -0.15, 0.0, 0.043, -0.005, 0.0,
                                     0.0, 0.0};
    synthetic.right.raw_distortion = synthetic.left.raw_distortion;
    synthetic.right_rotation = Eigen::Matrix3d::Identity();
    synthetic.right_translation_m << -0.064, 0.0, 0.0;

    const auto rig = hand_pointer::make_kb4_stereo_rig(
        synthetic, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kLeftToRight);

    const Eigen::Vector3d point(0.02, -0.01, 0.35);
    Eigen::Vector2d left_pixel;
    Eigen::Vector2d right_pixel;
    check(hand_pointer::reproject_kb4_stereo(rig, point, &left_pixel,
                                             &right_pixel),
          "a point in front reprojects into both views");
    check(left_pixel.x() > right_pixel.x(),
          "the right view sees the point further left for a right-hand camera");
    // fx != fy on this kit, so an off-axis point keeps a ~0.01px vertical
    // offset even with an identical rotation.
    check(std::abs((left_pixel.y() - right_pixel.y())) < 0.05,
          "an identity rotation keeps the vertical pixel within 0.05px");
    check(std::abs((left_pixel.x() - right_pixel.x()) - 42.92) < 0.05,
          "the disparity matches the 64mm baseline at 350mm");

    // The recorded pose cants the right eye outward. It therefore projects the
    // same point hundreds of pixels away from where the left eye sees it: that
    // is not a defect, it is a pair of cameras looking away from each other
    // rather than parallel. The exact pose is only knowable from a board — the
    // file's quaternion is a claim, and the placement measurements are what
    // check it (they agreed to 0.48 deg).
    std::ifstream input(HAND_POINTER_CALIBRATION_PATH, std::ios::binary);
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        bytes.data(), bytes.size(), &error);
    check(calibration.has_value(), "the calibration fixture loads for the rig");
    if (calibration.has_value()) {
        const auto real_rig = hand_pointer::make_kb4_stereo_rig(
            *calibration, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
            hand_pointer::AxisHandedness::kAsRecorded,
            hand_pointer::PoseDirection::kLeftToRight);
        const bool projected = hand_pointer::reproject_kb4_stereo(
            real_rig, point, &left_pixel, &right_pixel);
        check(projected, "the as-recorded pose still yields two pixels");
        check((right_pixel - left_pixel).norm() > 150.0,
              "the outward cant puts the same point far apart in the two "
              "views, so the pair is not parallel");
    }
}

}  // namespace

int main() {
    const auto calibration = load_calibration();
    if (failures != 0) {
        return 1;
    }

    test_coefficient_mapping(calibration);
    test_optical_axis_and_round_trip(calibration);
    test_field_of_view_anchors(calibration);
    test_valid_theta_limit(calibration);
    test_stereo_rig_conventions(calibration);
    test_reprojection();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "CV10 fisheye KB4 tests passed\n";
    return 0;
}
