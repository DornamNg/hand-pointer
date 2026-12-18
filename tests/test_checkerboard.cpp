#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include <Eigen/Geometry>

#include "hand_pointer/checkerboard.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"

namespace {

constexpr int kWidth = 640;
constexpr int kHeight = 480;
constexpr std::uint8_t kBackground = 70;
constexpr std::uint8_t kDark = 28;
constexpr std::uint8_t kWhite = 216;
constexpr double kDegrees = 180.0 / 3.14159265358979323846;

int failures = 0;

void check(bool condition, const std::string& what) {
    if (condition) {
        std::cout << "ok   " << what << '\n';
        return;
    }
    std::cerr << "FAIL " << what << '\n';
    ++failures;
}

void check_near(double value,
                double expected,
                double tolerance,
                const std::string& what) {
    if (std::abs(value - expected) <= tolerance) {
        std::cout << "ok   " << what << " (" << value << " vs " << expected
                  << ")\n";
        return;
    }
    std::cerr << "FAIL " << what << " (got " << value << ", want " << expected
              << " +-" << tolerance << ")\n";
    ++failures;
}

// Renders the board through the exact same fisheye model the solver inverts.
// Any bias left in the pipeline therefore comes from detection or from the
// pose solve, never from a mismatched forward model.
struct BoardRender {
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
};

std::vector<std::uint8_t> render_board(
    const hand_pointer::FisheyeKb4Camera& camera,
    const hand_pointer::CheckerboardSpec& spec,
    const BoardRender& board,
    int supersample,
    double noise) {
    const double square = spec.square_m;
    const int squares_x = spec.columns + 1;
    const int squares_y = spec.rows + 1;

    std::vector<std::uint8_t> image(static_cast<std::size_t>(kWidth) * kHeight);
    std::uint32_t state = 0x12345678u;

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            double total = 0.0;
            int samples = 0;
            for (int sy = 0; sy < supersample; ++sy) {
                for (int sx = 0; sx < supersample; ++sx) {
                    const double u =
                        x - 0.5 + (static_cast<double>(sx) + 0.5) / supersample;
                    const double v =
                        y - 0.5 + (static_cast<double>(sy) + 0.5) / supersample;
                    ++samples;

                    Eigen::Vector3d direction;
                    if (!camera.unproject(Eigen::Vector2d(u, v), &direction)) {
                        total += kBackground;
                        continue;
                    }
                    const Eigen::Vector3d normal = board.rotation.col(2);
                    const double denominator = normal.dot(direction);
                    if (std::abs(denominator) < 1e-12) {
                        total += kBackground;
                        continue;
                    }
                    const double distance = normal.dot(board.translation_m) /
                                            denominator;
                    if (!(distance > 0.0)) {
                        total += kBackground;
                        continue;
                    }
                    const Eigen::Vector3d point =
                        board.rotation.transpose() *
                        (distance * direction - board.translation_m);

                    // +1 so that board point (0,0) is an interior lattice
                    // crossing of the printed pattern.
                    const double gx = point.x() / square + 1.0;
                    const double gy = point.y() / square + 1.0;
                    if (gx < 0.0 || gy < 0.0 ||
                        gx > static_cast<double>(squares_x) ||
                        gy > static_cast<double>(squares_y)) {
                        total += kBackground;
                        continue;
                    }
                    const int column = static_cast<int>(std::floor(gx));
                    const int row = static_cast<int>(std::floor(gy));
                    total += ((column + row) % 2 == 0) ? kDark : kWhite;
                }
            }
            double value = total / static_cast<double>(samples);
            state = state * 1664525u + 1013904223u;
            const double jitter =
                (static_cast<double>(state % 1000u) / 1000.0 - 0.5) * 2.0 * noise;
            value += jitter;
            image[static_cast<std::size_t>(y) * kWidth +
                  static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(
                    std::clamp(std::lround(value), 0L, 255L));
        }
    }
    return image;
}

hand_pointer::GrayView view_of(const std::vector<std::uint8_t>& image) {
    hand_pointer::GrayView view;
    view.pixels = image.data();
    view.width = kWidth;
    view.height = kHeight;
    view.stride = kWidth;
    return view;
}

// The board sits theta_deg off the optical axis with its first edge pointing
// radially outwards, so it spans roughly theta_deg +/- 14 degrees. That is the
// only regime where the two candidate coefficient mappings differ enough to be
// told apart: near the axis they are indistinguishable.
BoardRender make_pose(double theta_deg,
                      double distance_m,
                      double tilt_deg,
                      double roll_deg) {
    const double theta = theta_deg / kDegrees;
    const Eigen::Vector3d axis(std::sin(theta), 0.0, std::cos(theta));
    const Eigen::Vector3d radial(std::cos(theta), 0.0, -std::sin(theta));

    Eigen::Matrix3d rotation;
    rotation.col(2) = -axis;   // board +Z faces the camera
    rotation.col(0) = radial;  // board +X runs away from the optical axis
    rotation.col(1) = rotation.col(2).cross(rotation.col(0)).normalized();

    rotation = rotation *
               Eigen::AngleAxisd(roll_deg / kDegrees, Eigen::Vector3d::UnitZ())
                   .toRotationMatrix() *
               Eigen::AngleAxisd(tilt_deg / kDegrees, Eigen::Vector3d::UnitY())
                   .toRotationMatrix();

    BoardRender board;
    board.rotation = rotation;
    board.translation_m = distance_m * axis;
    return board;
}

double rotation_error_deg(const Eigen::Matrix3d& a, const Eigen::Matrix3d& b) {
    const Eigen::Matrix3d relative = a.transpose() * b;
    const double cosine =
        std::clamp((relative.trace() - 1.0) * 0.5, -1.0, 1.0);
    return std::acos(cosine) * kDegrees;
}

void test_synthetic_roundtrip(
    const hand_pointer::StereoCalibration& calibration) {
    const hand_pointer::CheckerboardSpec spec{6, 4, 0.025};
    const auto shader = hand_pointer::make_kb4_camera(
        calibration.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    const auto first_four = hand_pointer::make_kb4_camera(
        calibration.left, hand_pointer::Kb4CoefficientMapping::kFirstFourRaw);

    const BoardRender truth = make_pose(48.0, 0.30, 15.0, 20.0);
    const std::vector<std::uint8_t> image =
        render_board(shader, spec, truth, 2, 2.0);

    const hand_pointer::ChessboardDetection detection =
        hand_pointer::detect_checkerboard(view_of(image),
                                          hand_pointer::CheckerboardOptions{});
    std::cout << "     candidates=" << detection.candidate_count
              << " lattice=" << detection.lattice_columns << "x"
              << detection.lattice_rows
              << " corners=" << detection.corners.size() << '\n';
    check(static_cast<int>(detection.corners.size()) == spec.corner_count(),
          "every printed corner is detected");
    check((detection.lattice_columns == spec.columns &&
           detection.lattice_rows == spec.rows) ||
              (detection.lattice_columns == spec.rows &&
               detection.lattice_rows == spec.columns),
          "the lattice has the printed shape");

    double max_theta_deg = 0.0;
    for (const auto& corner : detection.corners) {
        Eigen::Vector3d direction;
        if (shader.unproject(corner.pixel, &direction)) {
            max_theta_deg =
                std::max(max_theta_deg,
                         std::atan2(std::hypot(direction.x(), direction.y()),
                                    direction.z()) *
                             kDegrees);
        }
    }
    std::cout << "     max field angle of detected corners: " << max_theta_deg
              << " deg\n";
    check(max_theta_deg > 55.0,
          "the synthetic board reaches a field angle that separates the "
          "coefficient mappings");

    const auto fit = hand_pointer::fit_checkerboard(shader, spec, detection);
    check(fit.has_value(), "the pose solves");
    if (!fit.has_value()) {
        return;
    }
    std::cout << "     left p95=" << fit->pose.error.p95_px
              << " rms=" << fit->pose.error.rms_px
              << " count=" << fit->pose.error.count << '\n';
    check(fit->pose.error.count >= 20, "most corners survive as inliers");
    check(fit->pose.error.p95_px < 0.35,
          "the exact mapping reprojects below 0.35px");

    check_near(rotation_error_deg(fit->pose.rotation, truth.rotation), 0.0, 1.5,
               "the recovered board orientation matches the render");
    check_near((fit->pose.translation_m - truth.translation_m).norm() * 1000.0,
               0.0, 3.0, "the recovered board distance matches the render");

    // The whole point of the tool: the wrong coefficient mapping must lose.
    // The absolute number is modest because a planar pose re-fit absorbs the
    // smooth part of a distortion error; what survives is the shape mismatch.
    // That is exactly why a single view is only ever a screening test and the
    // verdict has to come from several placements across the field.
    const auto wrong = hand_pointer::fit_checkerboard(first_four, spec, detection);
    check(wrong.has_value(), "the ablation mapping still solves");
    if (!wrong.has_value()) {
        return;
    }
    std::cout << "     ablation p95=" << wrong->pose.error.p95_px
              << " rms=" << wrong->pose.error.rms_px << '\n';
    check(wrong->pose.error.p95_px > 1.0,
          "the ablation mapping leaves a residual above a pixel");
    check(wrong->pose.error.p95_px > 5.0 * fit->pose.error.p95_px,
          "the two mappings are separable by more than 5x at this field angle");
}

void test_partial_board(const hand_pointer::StereoCalibration& calibration) {
    const hand_pointer::CheckerboardSpec spec{6, 4, 0.025};
    const auto camera = hand_pointer::make_kb4_camera(
        calibration.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);

    // Push the board past the bottom edge so only part of it is imaged.
    const BoardRender truth = make_pose(20.0, 0.30, 0.0, 0.0);
    BoardRender shifted = truth;
    shifted.translation_m += Eigen::Vector3d(0.0, 0.085, 0.0);

    const std::vector<std::uint8_t> image =
        render_board(camera, spec, shifted, 2, 2.0);
    const auto detection = hand_pointer::detect_checkerboard(
        view_of(image), hand_pointer::CheckerboardOptions{});
    std::cout << "     partial lattice=" << detection.lattice_columns << "x"
              << detection.lattice_rows
              << " corners=" << detection.corners.size() << '\n';
    check(detection.corners.size() >= 12,
          "a clipped board still yields a usable sub-grid");

    const auto fit = hand_pointer::fit_checkerboard(camera, spec, detection);
    check(fit.has_value(), "a clipped board still solves");
    if (fit.has_value()) {
        std::cout << "     partial p95=" << fit->pose.error.p95_px << '\n';
        check(fit->pose.error.p95_px < 0.35,
              "a clipped board reprojects as accurately as a full one");
    }
}

void test_missing_corner_accounting(
    const hand_pointer::StereoCalibration& calibration) {
    const hand_pointer::CheckerboardSpec spec{6, 4, 0.025};
    const auto camera = hand_pointer::make_kb4_camera(
        calibration.left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    const BoardRender truth = make_pose(30.0, 0.32, 10.0, 5.0);
    const std::vector<std::uint8_t> image =
        render_board(camera, spec, truth, 2, 0.0);
    const auto detection = hand_pointer::detect_checkerboard(
        view_of(image), hand_pointer::CheckerboardOptions{});
    const auto fit = hand_pointer::fit_checkerboard(camera, spec, detection);
    check(fit.has_value(), "the pose solves for the accounting test");
    if (!fit.has_value()) {
        return;
    }

    const hand_pointer::CheckerboardSpec larger{8, 6, 0.025};
    const hand_pointer::ReprojectionError error =
        hand_pointer::measure_checkerboard_reprojection(
            camera, larger, detection, fit->orientation, fit->pose.rotation,
            fit->pose.translation_m);
    std::cout << "     larger-board missing=" << error.missing
              << " count=" << error.count << '\n';
    check(error.missing == larger.corner_count() - spec.corner_count(),
          "corners absent from the image are reported as missing");
    check(error.count == spec.corner_count(),
          "every detected corner is measured against the declared board");
}

// The detector normalises lattice indices to start at zero and grows them in
// whichever direction the corners turned up, so the two eyes can number the very
// same board two different ways. The extrinsic measurement must be immune to
// that: the pose comes from the left eye, so only the numbering may be resolved,
// never the pose. Before this was handled the right eye's rows came out reversed
// on a perfectly rendered pair and the tool reported a 50 px extrinsic error.
void test_stereo_extrinsic_roundtrip(
    const hand_pointer::StereoCalibration& calibration) {
    const hand_pointer::CheckerboardSpec spec{6, 4, 0.025};
    const auto rig = hand_pointer::make_kb4_stereo_rig(
        calibration, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kLeftToRight);
    const auto reversed = hand_pointer::make_kb4_stereo_rig(
        calibration, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kRightToLeft);

    const BoardRender left_board = make_pose(48.0, 0.30, 15.0, 20.0);
    BoardRender right_board;
    right_board.rotation = rig.right_rotation * left_board.rotation;
    right_board.translation_m =
        rig.right_rotation * left_board.translation_m + rig.right_translation_m;

    const auto left_image = render_board(rig.left, spec, left_board, 2, 2.0);
    const auto right_image = render_board(rig.right, spec, right_board, 2, 2.0);
    const auto left_detection = hand_pointer::detect_checkerboard(
        view_of(left_image), hand_pointer::CheckerboardOptions{});
    const auto right_detection = hand_pointer::detect_checkerboard(
        view_of(right_image), hand_pointer::CheckerboardOptions{});
    check(static_cast<int>(left_detection.corners.size()) == spec.corner_count(),
          "the left eye sees every corner");
    check(static_cast<int>(right_detection.corners.size()) ==
              spec.corner_count(),
          "the right eye sees every corner");

    const auto fit = hand_pointer::fit_checkerboard(rig.left, spec, left_detection);
    check(fit.has_value(), "the left pose solves for the stereo test");
    if (!fit.has_value()) {
        return;
    }

    const Eigen::Matrix3d right_rotation =
        rig.right_rotation * fit->pose.rotation;
    const Eigen::Vector3d right_translation =
        rig.right_rotation * fit->pose.translation_m + rig.right_translation_m;
    const auto match = hand_pointer::match_checkerboard_lattice(
        rig.right, spec, right_detection, right_rotation, right_translation);
    std::cout << "     right match p95=" << match.error.p95_px
              << " hypotheses=" << match.hypotheses
              << " flip=" << static_cast<int>(match.correspondence.flip) << '\n';
    check(match.error.count == spec.corner_count(),
          "the matched view explains every corner");
    check(match.error.p95_px < 0.5,
          "the correct extrinsic reprojects below half a pixel");

    // The same measurement, with the numbering the two eyes disagreed on.
    hand_pointer::ChessboardDetection relabelled = right_detection;
    for (auto& corner : relabelled.corners) {
        corner.lattice.y() =
            right_detection.lattice_rows - 1 - corner.lattice.y();
    }
    const auto flipped = hand_pointer::match_checkerboard_lattice(
        rig.right, spec, relabelled, right_rotation, right_translation);
    check(flipped.error.p95_px < 0.5,
          "a reversed lattice numbering measures the same extrinsic");

    const Eigen::Matrix3d wrong_rotation =
        reversed.right_rotation * fit->pose.rotation;
    const Eigen::Vector3d wrong_translation =
        reversed.right_rotation * fit->pose.translation_m +
        reversed.right_translation_m;
    const auto wrong = hand_pointer::match_checkerboard_lattice(
        rig.right, spec, right_detection, wrong_rotation, wrong_translation);
    std::cout << "     reversed direction p95=" << wrong.error.p95_px << '\n';
    check(wrong.error.count == 0 ||
              wrong.error.p95_px > 3.0 * match.error.p95_px,
          "the opposite extrinsic direction loses by more than 3x");
}

void test_blank_image_is_rejected() {    std::vector<std::uint8_t> image(static_cast<std::size_t>(kWidth) * kHeight,
                                    128);
    const auto detection = hand_pointer::detect_checkerboard(
        view_of(image), hand_pointer::CheckerboardOptions{});
    check(detection.corners.empty(),
          "a flat image produces no lattice instead of noise corners");

    hand_pointer::GrayView empty;
    check(hand_pointer::detect_checkerboard(empty, {}).corners.empty(),
          "an invalid view is rejected");
}

}  // namespace

int main() {
    std::ifstream input(HAND_POINTER_CALIBRATION_PATH, std::ios::binary);
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        bytes.data(), bytes.size(), &error);
    check(calibration.has_value(), "the rig calibration loads: " + error);
    if (!calibration.has_value()) {
        return 1;
    }

    std::cout << "\n-- synthetic roundtrip --\n";
    test_synthetic_roundtrip(*calibration);
    std::cout << "\n-- partial board --\n";
    test_partial_board(*calibration);
    std::cout << "\n-- missing corner accounting --\n";
    test_missing_corner_accounting(*calibration);
    std::cout << "\n-- stereo extrinsic roundtrip --\n";
    test_stereo_extrinsic_roundtrip(*calibration);
    std::cout << "\n-- degenerate inputs --\n";
    test_blank_image_is_rejected();

    if (failures != 0) {
        std::cerr << "\n" << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "\nall checkerboard checks passed\n";
    return 0;
}
