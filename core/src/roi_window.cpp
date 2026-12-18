#include "hand_pointer/roi_window.h"

#include <algorithm>
#include <cmath>
#include <limits>

// Matrix3d::inverse() lives in LU; Eigen/Core only declares it.
#include <Eigen/LU>

namespace hand_pointer {
namespace {

constexpr double kPi = 3.14159265358979323846;
/// The hand's up axis is driven to -y before the box is measured, which is what
/// `kTargetAngle` means in hand_landmarks_to_rect_calculator.cc.
constexpr double kTargetAngle = kPi * 0.5;

/// Same branch structure as MediaPipe's `NormalizeRadians`: shift into
/// [-pi, pi) without a modulo that rounds toward zero on negative angles.
double normalize_radians(double angle) {
    return angle - 2.0 * kPi * std::floor((angle - (-kPi)) / (2.0 * kPi));
}

/// Wrist to the mean of the three PIP joints, rotated so that direction points
/// up. Copied term by term from `ComputeRotation` in
/// hand_landmarks_to_rect_calculator.cc, including the two-stage averaging of
/// index/ring first and middle second -- it is not the mean of three.
double hand_rotation(const std::array<Eigen::Vector2d, 21>& points_px) {
    const double x0 = points_px[kRoiWristIndex].x();
    const double y0 = points_px[kRoiWristIndex].y();

    double x1 = (points_px[kRoiIndexPipIndex].x() +
                 points_px[kRoiRingPipIndex].x()) /
                2.0;
    double y1 = (points_px[kRoiIndexPipIndex].y() +
                 points_px[kRoiRingPipIndex].y()) /
                2.0;
    x1 = (x1 + points_px[kRoiMiddlePipIndex].x()) / 2.0;
    y1 = (y1 + points_px[kRoiMiddlePipIndex].y()) / 2.0;

    return normalize_radians(kTargetAngle - std::atan2(-(y1 - y0), x1 - x0));
}

}  // namespace

RoiWindow roi_from_landmarks(const std::array<Eigen::Vector2d, 21>& points_px) {
    RoiWindow roi;

    bool finite = true;
    for (const Eigen::Vector2d& point : points_px) {
        if (!point.allFinite()) {
            finite = false;
            break;
        }
    }
    if (!finite) {
        return roi;
    }

    const double rotation = hand_rotation(points_px);
    const double reverse = normalize_radians(-rotation);
    const double cos_reverse = std::cos(reverse);
    const double sin_reverse = std::sin(reverse);
    const double cos_rotation = std::cos(rotation);
    const double sin_rotation = std::sin(rotation);

    // Axis-aligned bounding box, whose centre is the pivot the rotated box is
    // measured around.
    double min_x = points_px.front().x();
    double max_x = min_x;
    double min_y = points_px.front().y();
    double max_y = min_y;
    for (const Eigen::Vector2d& point : points_px) {
        min_x = std::min(min_x, point.x());
        max_x = std::max(max_x, point.x());
        min_y = std::min(min_y, point.y());
        max_y = std::max(max_y, point.y());
    }
    const double axis_centre_x = (max_x + min_x) / 2.0;
    const double axis_centre_y = (max_y + min_y) / 2.0;

    // Bounding box measured in the rotated frame.
    double proj_min_x = std::numeric_limits<double>::max();
    double proj_max_x = std::numeric_limits<double>::lowest();
    double proj_min_y = std::numeric_limits<double>::max();
    double proj_max_y = std::numeric_limits<double>::lowest();
    for (const Eigen::Vector2d& point : points_px) {
        const double original_x = point.x() - axis_centre_x;
        const double original_y = point.y() - axis_centre_y;
        const double projected_x =
            original_x * cos_reverse - original_y * sin_reverse;
        const double projected_y =
            original_x * sin_reverse + original_y * cos_reverse;
        proj_min_x = std::min(proj_min_x, projected_x);
        proj_max_x = std::max(proj_max_x, projected_x);
        proj_min_y = std::min(proj_min_y, projected_y);
        proj_max_y = std::max(proj_max_y, projected_y);
    }
    const double proj_centre_x = (proj_max_x + proj_min_x) / 2.0;
    const double proj_centre_y = (proj_max_y + proj_min_y) / 2.0;

    // Rotate the projected centre back around the axis-aligned centre.
    double centre_x =
        proj_centre_x * cos_rotation - proj_centre_y * sin_rotation +
        axis_centre_x;
    double centre_y =
        proj_centre_x * sin_rotation + proj_centre_y * cos_rotation +
        axis_centre_y;
    const double width = proj_max_x - proj_min_x;
    const double height = proj_max_y - proj_min_y;

    // shift_y runs before squaring, in the rotated frame, and uses the raw
    // width and height -- not the squared ones.
    if (rotation == 0.0) {
        centre_y += height * kRoiShiftY;
    } else {
        centre_x += -height * kRoiShiftY * sin_rotation;
        centre_y += height * kRoiShiftY * cos_rotation;
    }

    // square_long makes the long side the side, then scale_x/scale_y = 2.0.
    const double side = std::max(width, height) * kRoiScale;

    roi.centre_x_px = centre_x;
    roi.centre_y_px = centre_y;
    roi.side_px = side;
    roi.rotation_rad = rotation;
    roi.valid = std::isfinite(side) && side > 1e-6;
    return roi;
}

Eigen::Matrix3d roi_to_crop(const RoiWindow& roi, int side) {
    Eigen::Matrix3d matrix = Eigen::Matrix3d::Identity();
    if (side <= 0 || roi.side_px <= 0.0) {
        return matrix;
    }

    const double scale = static_cast<double>(side) / roi.side_px;
    // Rotate by -rotation so the hand's up axis lands on crop -y, then scale.
    const double c = std::cos(roi.rotation_rad) * scale;
    const double s = std::sin(roi.rotation_rad) * scale;

    matrix(0, 0) = c;
    matrix(0, 1) = s;
    matrix(1, 0) = -s;
    matrix(1, 1) = c;

    const double half = static_cast<double>(side) / 2.0;
    matrix(0, 2) = half - (matrix(0, 0) * roi.centre_x_px +
                           matrix(0, 1) * roi.centre_y_px);
    matrix(1, 2) = half - (matrix(1, 0) * roi.centre_x_px +
                           matrix(1, 1) * roi.centre_y_px);
    return matrix;
}

Eigen::Matrix3d roi_from_crop(const RoiWindow& roi, int side) {
    const Eigen::Matrix3d forward = roi_to_crop(roi, side);
    return forward.inverse();
}

}  // namespace hand_pointer
