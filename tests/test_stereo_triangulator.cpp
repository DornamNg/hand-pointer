#include <Eigen/Core>
#include <Eigen/Geometry>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "hand_pointer/camera_calibration.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"
#include "hand_pointer/stereo_triangulator.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

hand_pointer::StereoCalibration make_calibration() {
    hand_pointer::StereoCalibration calibration;
    calibration.left.intrinsics << 500.0, 0.0, 320.0,
                                   0.0, 500.0, 240.0,
                                   0.0, 0.0, 1.0;
    calibration.right.intrinsics = calibration.left.intrinsics;
    calibration.right_rotation = Eigen::Matrix3d::Identity();
    calibration.right_translation_m << -0.064, 0.0, 0.0;
    return calibration;
}

Eigen::Vector2d test_distort(const hand_pointer::PinholeCamera& camera,
                             const Eigen::Vector2d& pixel) {
    const double fx = camera.intrinsics(0, 0);
    const double fy = camera.intrinsics(1, 1);
    const double cx = camera.intrinsics(0, 2);
    const double cy = camera.intrinsics(1, 2);
    const double x = (pixel.x() - cx) / fx;
    const double y = (pixel.y() - cy) / fy;
    const double k1 = camera.distortion(0);
    const double k2 = camera.distortion(1);
    const double p1 = camera.distortion(2);
    const double p2 = camera.distortion(3);
    const double k3 = camera.distortion(4);
    const double r2 = x * x + y * y;
    const double radial = 1.0 + k1 * r2 + k2 * r2 * r2 + k3 * r2 * r2 * r2;
    const double x_distorted =
        x * radial + 2.0 * p1 * x * y + p2 * (r2 + 2.0 * x * x);
    const double y_distorted =
        y * radial + p1 * (r2 + 2.0 * y * y) + 2.0 * p2 * x * y;
    return {fx * x_distorted + cx, fy * y_distorted + cy};
}

void test_known_point_round_trip() {
    const auto calibration = make_calibration();
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d point(0.05, -0.02, 0.50);
    const Eigen::Vector3d point_in_right =
        calibration.right_rotation * point +
        calibration.right_translation_m;

    const Eigen::Vector2d left =
        hand_pointer::project_pixel(calibration.left, point);
    const Eigen::Vector2d right =
        hand_pointer::project_pixel(calibration.right, point_in_right);
    const auto result = triangulator.triangulate(left, right);

    check(result.valid, "a normal stereo observation is valid");
    check((result.position_m - point).norm() < 0.0001,
          "triangulated point is within 0.1mm");
    check(result.reprojection_error_px < 0.01,
          "triangulated point reprojects within 0.01px");
}

void test_swapped_views_are_rejected() {
    const auto calibration = make_calibration();
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d point(0.05, -0.02, 0.50);
    const Eigen::Vector3d point_in_right =
        point + calibration.right_translation_m;
    const Eigen::Vector2d left =
        hand_pointer::project_pixel(calibration.left, point);
    const Eigen::Vector2d right =
        hand_pointer::project_pixel(calibration.right, point_in_right);

    const auto swapped = triangulator.triangulate(right, left);
    check(!swapped.valid || swapped.reprojection_error_px > 2.0,
          "swapped left/right points are rejected");
}

void test_excessive_depth_is_rejected() {
    const auto calibration = make_calibration();
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d far_point(0.05, -0.02, 1000.0);
    const Eigen::Vector2d left =
        hand_pointer::project_pixel(calibration.left, far_point);
    const Eigen::Vector2d right = hand_pointer::project_pixel(
        calibration.right, far_point + calibration.right_translation_m);

    const auto result = triangulator.triangulate(left, right);
    check(!result.valid, "point beyond configured depth is rejected");
}

void test_distorted_points_are_undistorted() {
    auto calibration = make_calibration();
    calibration.left.distortion << 0.10, -0.01, 0.001, -0.002, 0.0;
    calibration.right.distortion = calibration.left.distortion;
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d point(0.07, 0.03, 0.45);
    const Eigen::Vector3d point_in_right =
        point + calibration.right_translation_m;
    const Eigen::Vector2d left_ideal =
        hand_pointer::project_pixel(calibration.left, point);
    const Eigen::Vector2d right_ideal =
        hand_pointer::project_pixel(calibration.right, point_in_right);
    const Eigen::Vector2d left = test_distort(calibration.left, left_ideal);
    const Eigen::Vector2d right = test_distort(calibration.right, right_ideal);

    const auto result = triangulator.triangulate(left, right);
    check(result.valid, "distorted observation is valid");
    check((result.position_m - point).norm() < 0.001,
          "distorted point triangulates within 1mm");
}

void test_epipolar_distance_supports_a_rotated_rig() {
    auto calibration = make_calibration();
    calibration.right_rotation =
        Eigen::AngleAxisd(0.17, Eigen::Vector3d::UnitY()).toRotationMatrix();
    calibration.right_translation_m << -0.09, 0.005, -0.01;
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d point(0.03, -0.01, 0.50);
    const Eigen::Vector3d point_in_right =
        calibration.right_rotation * point +
        calibration.right_translation_m;
    const Eigen::Vector2d left =
        hand_pointer::project_pixel(calibration.left, point);
    const Eigen::Vector2d right =
        hand_pointer::project_pixel(calibration.right, point_in_right);

    check(triangulator.epipolar_distance_px(left, right) < 0.01,
          "matching rotated-rig points have near-zero epipolar distance");
    Eigen::Vector2d wrong = right;
    wrong.y() += 20.0;
    check(triangulator.epipolar_distance_px(left, wrong) > 2.0,
          "wrong rotated-rig point is an epipolar outlier");
}

void test_ray_gap_separates_a_match_from_a_near_match() {
    const auto calibration = make_calibration();
    const hand_pointer::StereoTriangulator triangulator(calibration);
    const Eigen::Vector3d point(0.03, -0.01, 0.45);
    const Eigen::Vector2d left =
        hand_pointer::project_pixel(calibration.left, point);
    const Eigen::Vector2d right = hand_pointer::project_pixel(
        calibration.right, point + calibration.right_translation_m);

    const auto exact = triangulator.triangulate(left, right);
    check(exact.valid && exact.ray_gap_m < 1e-9,
          "a consistent pair puts both rays through one point");

    // 2 px across the epipolar line at 45 cm and f=500 is about 1.8 mm of
    // closest approach -- inside the reprojection gate, so it stays valid, and
    // the pinch ray gate is what has to notice it.
    Eigen::Vector2d skewed = right;
    skewed.y() += 2.0;
    const auto near_match = triangulator.triangulate(left, skewed);
    check(near_match.valid, "a 2 px skew still reprojects inside the gate");
    check(near_match.ray_gap_m > 0.0005 && near_match.ray_gap_m < 0.005,
          "the ray gap reports the skew in metres, near 1.4 mm");
    check((near_match.position_m - point).norm() < 0.02,
          "a 2 px skew moves the depth only slightly");
}

// --- fisheye KB4 -----------------------------------------------------------
//
// The CV10 kit is not a rectilinear pair. Its left eye looks straight ahead
// while the right eye is canted ~45 deg outward, which puts the working volume
// 55-65 deg off the left axis and 10-15 deg off the right one. At that geometry
// a pixel is nowhere near proportional to tan(theta), so the radtan path below
// is not a smaller-error version of the right answer, it is a different answer
// hundreds of millimetres away. Both models are exercised on the same pixels.

hand_pointer::StereoCalibration load_calibration_fixture() {
    std::ifstream input(HAND_POINTER_CALIBRATION_PATH, std::ios::binary);
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration =
        hand_pointer::parse_cv10_locator_calibration(bytes.data(),
                                                    bytes.size(), &error);
    if (!calibration.has_value()) {
        std::cerr << "FAIL: cannot load the calibration fixture: " << error
                  << '\n';
        ++failures;
        return {};
    }
    return *calibration;
}

/// One landmark pair lifted from hand7 (a real capture, MediaPipe landmarks),
/// with the point the reference Python pipeline reconstructs from it. The
/// numbers are the contract: coefficients, slot order, the R^T direction rule
/// and the closest-approach formula all have to agree to land here.
struct Kb4Anchor {
    int frame;
    int landmark;
    Eigen::Vector2d left_px;
    Eigen::Vector2d right_px;
    Eigen::Vector3d point_m;
    double ray_gap_mm;
};

const Kb4Anchor kKb4Anchors[] = {
    {60, 0, {536.022530, 446.403236}, {301.853733, 397.677240},
     {0.184587, 0.174831, 0.119785}, 3.098298},
    {60, 8, {562.633286, 284.620657}, {264.179134, 240.348015},
     {0.244304, 0.040953, 0.179473}, 0.747105},
    {120, 8, {563.297729, 290.332031}, {268.731461, 244.449291},
     {0.249010, 0.047352, 0.181333}, 0.486758},
    {120, 17, {501.490173, 377.820568}, {243.707542, 344.931536},
     {0.181974, 0.134530, 0.190879}, 0.489508},
};

void test_kb4_reproduces_the_reference_points() {
    const auto calibration = load_calibration_fixture();
    const hand_pointer::StereoTriangulator triangulator(
        calibration, hand_pointer::StereoCameraModel::kFisheyeKb4);
    check(triangulator.model() == hand_pointer::StereoCameraModel::kFisheyeKb4,
          "the triangulator reports the model it was built with");

    for (const auto& anchor : kKb4Anchors) {
        const auto result =
            triangulator.triangulate(anchor.left_px, anchor.right_px);
        if (!result.valid) {
            std::cerr << "FAIL: anchor " << anchor.frame << '/' << anchor.landmark
                      << " was rejected\n";
            ++failures;
            continue;
        }
        const double error_mm =
            (result.position_m - anchor.point_m).norm() * 1000.0;
        if (error_mm > 0.5) {
            std::cerr << "anchor " << anchor.frame << '/' << anchor.landmark
                      << " moved " << error_mm << " mm\n";
        }
        check(error_mm < 0.5,
              "the KB4 triangulator lands on the reference point within 0.5mm");
        check(std::abs(result.ray_gap_m * 1000.0 - anchor.ray_gap_mm) < 0.02,
              "the KB4 ray gap matches the reference to 0.02mm");
        // Real detections do not intersect exactly: the midpoint sits half a
        // ray gap off each ray, so 3mm of gap is ~1.8px of reprojection error at
        // this range. The two numbers are the same measurement, which is why
        // the gate is 2px and not 0.01px.
        check(result.reprojection_error_px < 1.9,
              "a real detection pair reprojects inside the 2px gate");
        check(result.reprojection_error_px > 0.0,
              "a real detection pair does not reproject exactly -- the gap is "
              "split between the two eyes");
    }
}

void test_kb4_round_trips_a_synthetic_point() {
    // Same intrinsics as the kit, harmless coefficients, parallel axes: this
    // isolates the projection/unprojection pair from the cant.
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

    const hand_pointer::StereoTriangulator triangulator(
        synthetic, hand_pointer::StereoCameraModel::kFisheyeKb4);
    const auto rig = hand_pointer::make_kb4_stereo_rig(
        synthetic, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kLeftToRight);

    const Eigen::Vector3d points[] = {
        {0.00, 0.00, 0.30},
        {0.10, -0.04, 0.28},
        {-0.10, 0.05, 0.32},
        {0.00, 0.00, 0.60},
    };
    for (const auto& point : points) {
        Eigen::Vector2d left_px;
        Eigen::Vector2d right_px;
        check(hand_pointer::reproject_kb4_stereo(rig, point, &left_px,
                                                 &right_px),
              "a synthetic point projects under both eyes");
        const auto result = triangulator.triangulate(left_px, right_px);
        check(result.valid, "a synthetic fisheye pair triangulates");
        check((result.position_m - point).norm() < 0.0001,
              "the fisheye round trip closes within 0.1mm");
        check(result.ray_gap_m < 1e-6,
              "a synthetic pair has no ray gap");
    }
}

void test_kb4_rejects_pixels_outside_the_model() {
    const auto calibration = load_calibration_fixture();
    const hand_pointer::StereoTriangulator triangulator(
        calibration, hand_pointer::StereoCameraModel::kFisheyeKb4);
    const auto& anchor = kKb4Anchors[2];

    const auto corner =
        triangulator.triangulate(Eigen::Vector2d(0.0, 0.0), anchor.right_px);
    check(!corner.valid,
          "a sensor corner outside the theta clamp is rejected, not guessed");

    const auto swapped =
        triangulator.triangulate(anchor.right_px, anchor.left_px);
    check(!swapped.valid,
          "swapping the eyes is rejected by the fisheye gate too");
}

void test_pinhole_is_far_wrong_on_the_same_pixels() {
    const auto calibration = load_calibration_fixture();
    const hand_pointer::StereoTriangulator pinhole(calibration);
    const hand_pointer::StereoTriangulator fisheye(
        calibration, hand_pointer::StereoCameraModel::kFisheyeKb4);

    for (const auto& anchor : kKb4Anchors) {
        const auto wrong = pinhole.triangulate(anchor.left_px, anchor.right_px);
        const auto right = fisheye.triangulate(anchor.left_px, anchor.right_px);
        check(right.valid, "the fisheye model accepts the real pair");
        if (!wrong.valid) {
            // This is what actually happens on the kit's geometry: the radtan
            // rays miss by enough that the midpoint no longer reprojects
            // inside the gate. Failing closed is better than answering wrong,
            // but it still means the radtan path cannot be used here at all.
            continue;
        }
        const double disagreement_m =
            (wrong.position_m - right.position_m).norm();
        if (disagreement_m <= 0.1) {
            std::cerr << "anchor " << anchor.frame << '/' << anchor.landmark
                      << " only disagreed by " << disagreement_m * 1000.0
                      << " mm\n";
        }
        check(disagreement_m > 0.1,
              "the radtan model answers more than 100mm away on this kit");
    }
}

void test_kb4_epipolar_distance() {
    const auto calibration = load_calibration_fixture();
    const hand_pointer::StereoTriangulator triangulator(
        calibration, hand_pointer::StereoCameraModel::kFisheyeKb4);

    for (const auto& anchor : kKb4Anchors) {
        const double matched =
            triangulator.epipolar_distance_px(anchor.left_px, anchor.right_px);
        // The epipolar distance of a matched pair is its ray gap expressed in
        // right-eye pixels, not zero: the 3.1mm wrist pair measures 3.6px.
        if (!(matched < 5.0)) {
            std::cerr << "anchor " << anchor.frame << '/' << anchor.landmark
                      << " epipolar distance was " << matched << " px\n";
        }
        check(matched < 5.0,
              "a matched pair sits on the epipolar curve to within 5px");
        if (anchor.ray_gap_mm < 1.0) {
            check(matched < 1.0,
                  "a sub-millimetre pair sits on the curve to within 1px");
        }

        // Vertically away from the curve, because along it a shift costs almost
        // nothing: this rig's epipolar curve is close to horizontal (the +20px
        // x-shift only measures 3-10px).
        Eigen::Vector2d off = anchor.right_px;
        off.y() += 20.0;
        check(triangulator.epipolar_distance_px(anchor.left_px, off) > 15.0,
              "a 20px vertical offset leaves the epipolar curve");
    }
}

}  // namespace

int main() {
    test_known_point_round_trip();
    test_swapped_views_are_rejected();
    test_excessive_depth_is_rejected();
    test_distorted_points_are_undistorted();
    test_epipolar_distance_supports_a_rotated_rig();
    test_ray_gap_separates_a_match_from_a_near_match();
    test_kb4_reproduces_the_reference_points();
    test_kb4_round_trips_a_synthetic_point();
    test_kb4_rejects_pixels_outside_the_model();
    test_pinhole_is_far_wrong_on_the_same_pixels();
    test_kb4_epipolar_distance();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "stereo triangulator tests passed\n";
    return 0;
}
