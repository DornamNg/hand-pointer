// Geometry of the ROI path, checked against numbers worked out by hand rather
// than against the implementation.
//
// The reference is MediaPipe's own graph, quoted here so a reader can check the
// test without opening the source:
//   scale_x = scale_y = 2.0, shift_y = -0.1, square_long = true   (ROI pbtxt)
//   rotation = +90 deg - atan2(-(y_pip - y_wrist), x_pip - x_wrist)
//   shift applied before squaring, using the raw box size
//   crop is 224x224, image -> crop is rotate(-rotation) then scale

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string_view>

#include "hand_pointer/roi_window.h"

namespace {

/// Not M_PI: the project builds with -std=c++17 and no GNU extensions, so the
/// macro is not guaranteed to be declared on every libc.
constexpr double kPi = 3.14159265358979323846;

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void check_near(double actual,
                double expected,
                double tolerance,
                std::string_view message) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::cerr << "FAIL: " << message << " (got " << actual << ", want "
                  << expected << ", tol " << tolerance << ")\n";
        ++failures;
    }
}

using Points = std::array<Eigen::Vector2d, 21>;

/// A hand pointing straight up the image, wrist at the bottom.
///
/// Chosen so every number below is exact in integers:
///   axis-aligned box  x 280..360, y 270..400  -> centre (320, 335), 80 x 130
///   index PIP (300,300), middle PIP (320,295), ring PIP (340,300)
///   wrist (320,400)  ->  the up vector is (0, -102.5), so rotation is exactly 0
Points upright_hand() {
    Points points;
    points[0] = {320.0, 400.0};   // wrist
    points[1] = {300.0, 380.0};   // thumb CMC
    points[2] = {290.0, 360.0};   // thumb MCP
    points[3] = {285.0, 345.0};   // thumb IP
    points[4] = {280.0, 332.0};   // thumb tip      (x min)
    points[5] = {300.0, 300.0};   // index PIP
    points[6] = {300.0, 290.0};
    points[7] = {300.0, 282.0};
    points[8] = {300.0, 275.0};   // index tip
    points[9] = {320.0, 295.0};   // middle PIP
    points[10] = {320.0, 285.0};
    points[11] = {320.0, 277.0};
    points[12] = {320.0, 270.0};  // middle tip     (y min)
    points[13] = {338.0, 300.0};
    points[14] = {338.0, 292.0};
    points[15] = {338.0, 285.0};
    points[16] = {338.0, 278.0};  // ring tip
    points[17] = {340.0, 300.0};  // ring PIP
    points[18] = {350.0, 305.0};
    points[19] = {355.0, 310.0};
    points[20] = {360.0, 315.0};  // pinky tip      (x max)
    return points;
}

/// Same hand turned 90 degrees counter-clockwise about the wrist, i.e. pointing
/// right along +x. The transform must undo that so the crop still sees a hand
/// pointing up.
Points hand_pointing_right() {
    Points points = upright_hand();
    const Eigen::Vector2d pivot(320.0, 400.0);
    // Image y points down, so +90 degrees turns the up vector (0,-1) into
    // (1,0): the hand now points right. -90 would point it left.
    const double angle = kPi / 2.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    for (Eigen::Vector2d& point : points) {
        const Eigen::Vector2d d = point - pivot;
        point = pivot + Eigen::Vector2d(d.x() * c - d.y() * s,
                                        d.x() * s + d.y() * c);
    }
    return points;
}

void test_upright_hand() {
    const hand_pointer::RoiWindow roi =
        hand_pointer::roi_from_landmarks(upright_hand());

    check(roi.valid, "an upright hand gives a usable window");
    // rotation is exactly 0: the up vector is (0, -102.5).
    check_near(roi.rotation_rad, 0.0, 1e-12, "upright hand has zero rotation");
    // centre is the box centre, lifted by 0.1 * height = 13 px.
    check_near(roi.centre_x_px, 320.0, 1e-9, "upright centre x");
    check_near(roi.centre_y_px, 322.0, 1e-9, "upright centre y");
    // square_long: side = long side 130, then scale 2 -> 260.
    check_near(roi.side_px, 260.0, 1e-9, "upright side");
}

void test_centre_maps_to_crop_centre() {
    const hand_pointer::RoiWindow roi =
        hand_pointer::roi_from_landmarks(upright_hand());
    const Eigen::Matrix3d forward = hand_pointer::roi_to_crop(roi, 224);

    const Eigen::Vector3d centre(roi.centre_x_px, roi.centre_y_px, 1.0);
    const Eigen::Vector3d mapped = forward * centre;
    check_near(mapped.x(), 112.0, 1e-9, "ROI centre lands at crop centre x");
    check_near(mapped.y(), 112.0, 1e-9, "ROI centre lands at crop centre y");

    // The wrist is 78 px below the centre, at 0.8615 px per crop px.
    const double scale = 224.0 / roi.side_px;
    const Eigen::Vector3d wrist = forward * Eigen::Vector3d(320.0, 400.0, 1.0);
    check_near(wrist.x(), 112.0, 1e-9, "wrist x in crop");
    check_near(wrist.y(), 112.0 + 78.0 * scale, 1e-9, "wrist y in crop");
}

void test_rotation_is_undone() {
    const Points points = hand_pointing_right();
    const hand_pointer::RoiWindow roi =
        hand_pointer::roi_from_landmarks(points);

    check(roi.valid, "a sideways hand gives a usable window");
    // The hand points along +x, so the box has to rotate 90 deg to stand up.
    check_near(roi.rotation_rad, kPi / 2.0, 1e-9,
               "sideways hand rotates the window by +90 deg");

    // Feed the transform the wrist and the middle fingertip: the crop must see
    // the fingertip above the wrist (smaller y), whatever the image did.
    const Eigen::Matrix3d forward = hand_pointer::roi_to_crop(roi, 224);
    const Eigen::Vector3d wrist = forward * Eigen::Vector3d(points[0].x(), points[0].y(), 1.0);
    const Eigen::Vector3d tip = forward * Eigen::Vector3d(points[12].x(), points[12].y(), 1.0);
    check(tip.y() < wrist.y(), "middle fingertip sits above the wrist in the crop");
    check_near(tip.x(), wrist.x(), 1e-6, "wrist and middle tip share a column in the crop");
}

void test_round_trip() {
    const hand_pointer::RoiWindow roi =
        hand_pointer::roi_from_landmarks(hand_pointing_right());
    const Eigen::Matrix3d forward = hand_pointer::roi_to_crop(roi, 224);
    const Eigen::Matrix3d backward = hand_pointer::roi_from_crop(roi, 224);

    double worst = 0.0;
    for (int gy = 0; gy < 5; ++gy) {
        for (int gx = 0; gx < 5; ++gx) {
            const Eigen::Vector3d image(100.0 + 80.0 * gx, 120.0 + 60.0 * gy, 1.0);
            const Eigen::Vector3d back = backward * (forward * image);
            worst = std::max(worst, (back - image).norm());
        }
    }
    check(worst < 1e-9, "forward then inverse returns the original point");
    if (worst >= 1e-9) {
        std::cerr << "     worst round-trip error " << worst << " px\n";
    }
}

void test_degenerate_input_is_rejected() {
    Points points;
    points.fill(Eigen::Vector2d(320.0, 240.0));
    const hand_pointer::RoiWindow collapsed =
        hand_pointer::roi_from_landmarks(points);
    check(!collapsed.valid, "21 identical landmarks do not make a window");

    Points bad = upright_hand();
    bad[7] = Eigen::Vector2d(std::nan(""), 282.0);
    const hand_pointer::RoiWindow non_finite =
        hand_pointer::roi_from_landmarks(bad);
    check(!non_finite.valid, "a non-finite landmark is rejected");

    // A zero-size window must not divide by zero downstream.
    const Eigen::Matrix3d identity = hand_pointer::roi_to_crop(collapsed, 224);
    check(identity(0, 0) == 1.0 && identity(1, 1) == 1.0 &&
              identity(0, 2) == 0.0 && identity(1, 2) == 0.0,
          "a collapsed window yields the identity transform");
}

}  // namespace

int main() {
    test_upright_hand();
    test_centre_maps_to_crop_centre();
    test_rotation_is_undone();
    test_round_trip();
    test_degenerate_input_is_rejected();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "roi_window: all checks passed\n";
    return 0;
}
