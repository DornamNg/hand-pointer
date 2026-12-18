#pragma once

#include <array>

#include <Eigen/Core>

namespace hand_pointer {

/// A square, rotated region of an image, in pixels.
///
/// MediaPipe's `NormalizedRect` carries a width and a height that only differ
/// until `square_long` runs; after that the two are equal in pixels, so one
/// `side_px` says everything. `rotation_rad` is positive counter-clockwise in
/// image coordinates, matching `NormalizedRect.rotation`.
struct RoiWindow {
    double centre_x_px = 0.0;
    double centre_y_px = 0.0;
    double side_px = 0.0;
    double rotation_rad = 0.0;
    /// False when the landmarks do not describe a hand-sized region (all points
    /// identical, non-finite, or a side that rounds to nothing). The caller must
    /// then fall back to the palm detector rather than crop a zero-size window.
    bool valid = false;
};

/// The region MediaPipe's hand graph would look at next frame, given this
/// frame's landmarks.
///
/// Reproduces, in order:
///   * `HandLandmarksToRectCalculator` -- axis-aligned box, re-measured in the
///     frame rotated by `rotation_rad`, then rotated back around the
///     axis-aligned centre;
///   * `RectTransformationCalculator` with the options
///     `hand_landmark_landmarks_to_roi.pbtxt` sets: `shift_y = -0.1` applied
///     before squaring, then `square_long`, then `scale_x = scale_y = 2.0`.
///
/// `points_px` are the 21 landmarks in image pixels, in MediaPipe's order
/// (0 wrist, 5 index PIP, 9 middle PIP, 17 ring PIP).
RoiWindow roi_from_landmarks(const std::array<Eigen::Vector2d, 21>& points_px);

/// Image pixels -> crop pixels for a `side` x `side` crop whose centre is
/// (side/2, side/2). Homogeneous, row-major, translation in column 2.
Eigen::Matrix3d roi_to_crop(const RoiWindow& roi, int side);

/// Crop pixels -> image pixels.
Eigen::Matrix3d roi_from_crop(const RoiWindow& roi, int side);

/// Which landmark indices the rotation is measured from. Exposed so the test can
/// state the same numbers rather than restate the formula.
constexpr int kRoiWristIndex = 0;
constexpr int kRoiIndexPipIndex = 5;
constexpr int kRoiMiddlePipIndex = 9;
constexpr int kRoiRingPipIndex = 17;

/// `shift_y` and `scale` from the graph, named so a change in MediaPipe is a
/// one-line change here.
constexpr double kRoiShiftY = -0.1;
constexpr double kRoiScale = 2.0;

}  // namespace hand_pointer
