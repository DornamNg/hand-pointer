#include "hand_pointer/cv10_fisheye_kb4.h"

#include <algorithm>
#include <cmath>

namespace hand_pointer {
namespace {

constexpr int kMaxNewtonIterations = 60;
constexpr double kRadiusEpsilon = 1e-12;
constexpr double kResidualTolerance = 1e-12;
constexpr double kAcceptResidual = 1e-9;

double radial_polynomial(double theta2, double k1, double k2, double k3,
                         double k4) {
    return 1.0 + theta2 * (k1 + theta2 * (k2 + theta2 * (k3 + theta2 * k4)));
}

double radial_derivative(double theta2, double k1, double k2, double k3,
                         double k4) {
    return 1.0 + theta2 * (3.0 * k1 +
                           theta2 * (5.0 * k2 +
                                     theta2 * (7.0 * k3 + theta2 * 9.0 * k4)));
}

}  // namespace

double FisheyeKb4Camera::max_normalized_radius() const {
    const double theta = kCv10FisheyeMaxThetaRad;
    return theta * radial_polynomial(theta * theta, k1, k2, k3, k4);
}

bool FisheyeKb4Camera::project(const Eigen::Vector3d& direction,
                               Eigen::Vector2d* pixel) const {
    if (pixel == nullptr || !direction.allFinite()) {
        return false;
    }
    if (!(direction.z() > 0.0)) {
        return false;
    }

    const double radial = std::hypot(direction.x(), direction.y());
    const double theta = std::atan2(radial, direction.z());
    if (theta > kCv10FisheyeMaxThetaRad) {
        return false;
    }

    const double theta2 = theta * theta;
    const double radius_distorted =
        theta * radial_polynomial(theta2, k1, k2, k3, k4);

    if (radial <= kRadiusEpsilon) {
        *pixel = Eigen::Vector2d(cx, cy);
        return true;
    }

    const double scale = radius_distorted / radial;
    *pixel = Eigen::Vector2d(fx * direction.x() * scale + cx,
                             fy * direction.y() * scale + cy);
    return true;
}

bool FisheyeKb4Camera::unproject(const Eigen::Vector2d& pixel,
                                 Eigen::Vector3d* direction) const {
    if (direction == nullptr || !pixel.allFinite() || fx <= 0.0 || fy <= 0.0) {
        return false;
    }

    const double xn = (pixel.x() - cx) / fx;
    const double yn = (pixel.y() - cy) / fy;
    const double radius_distorted = std::hypot(xn, yn);
    if (radius_distorted > max_normalized_radius()) {
        return false;
    }

    if (radius_distorted <= kRadiusEpsilon) {
        *direction = Eigen::Vector3d(0.0, 0.0, 1.0);
        return true;
    }

    // Newton on theta * poly(theta^2) - rd. theta = rd is a good start for a
    // mild fisheye (poly is within ~1.4 of unity over the valid range).
    double theta = radius_distorted;
    double residual = 0.0;
    for (int iteration = 0; iteration < kMaxNewtonIterations; ++iteration) {
        const double theta2 = theta * theta;
        const double poly = radial_polynomial(theta2, k1, k2, k3, k4);
        // d/dtheta of theta * poly(theta^2)
        const double derivative = radial_derivative(theta2, k1, k2, k3, k4);
        residual = theta * poly - radius_distorted;
        if (std::abs(residual) <= kResidualTolerance) {
            break;
        }
        if (std::abs(derivative) < kRadiusEpsilon) {
            break;
        }
        const double step = residual / derivative;
        theta -= step;
        if (theta < 0.0) {
            theta = 0.0;
        }
    }
    if (!std::isfinite(theta) || std::abs(residual) > kAcceptResidual) {
        return false;
    }

    const double sin_theta = std::sin(theta);
    const double cos_theta = std::cos(theta);
    *direction = Eigen::Vector3d(sin_theta * xn / radius_distorted,
                                 sin_theta * yn / radius_distorted,
                                 cos_theta);
    return true;
}

bool FisheyeKb4Camera::is_inside_valid_fov(const Eigen::Vector2d& pixel) const {
    if (!pixel.allFinite() || fx <= 0.0 || fy <= 0.0) {
        return false;
    }
    const double xn = (pixel.x() - cx) / fx;
    const double yn = (pixel.y() - cy) / fy;
    return std::hypot(xn, yn) <= max_normalized_radius();
}

FisheyeKb4Camera make_kb4_camera(const PinholeCamera& camera,
                                 Kb4CoefficientMapping mapping) {
    FisheyeKb4Camera kb4;
    kb4.fx = camera.intrinsics(0, 0);
    kb4.fy = camera.intrinsics(1, 1);
    kb4.cx = camera.intrinsics(0, 2);
    kb4.cy = camera.intrinsics(1, 2);
    kb4.width = 640;
    kb4.height = 480;

    const auto& raw = camera.raw_distortion;
    switch (mapping) {
        case Kb4CoefficientMapping::kSkipThirdRaw:
            kb4.k1 = raw[0];
            kb4.k2 = raw[1];
            kb4.k3 = raw[3];
            kb4.k4 = raw[4];
            break;
        case Kb4CoefficientMapping::kFirstFourRaw:
            kb4.k1 = raw[0];
            kb4.k2 = raw[1];
            kb4.k3 = raw[2];
            kb4.k4 = raw[3];
            break;
    }
    return kb4;
}

Kb4StereoRig make_kb4_stereo_rig(const StereoCalibration& calibration,
                                 Kb4CoefficientMapping mapping,
                                 AxisHandedness handedness,
                                 PoseDirection direction) {
    Kb4StereoRig rig;
    rig.left = make_kb4_camera(calibration.left, mapping);
    rig.right = make_kb4_camera(calibration.right, mapping);

    Eigen::Matrix3d rotation = calibration.right_rotation;
    Eigen::Vector3d translation = calibration.right_translation_m;

    if (direction == PoseDirection::kRightToLeft) {
        // p_left = R * p_right + t  ==>  p_right = R^T * p_left - R^T * t
        rotation = calibration.right_rotation.transpose();
        translation = -(rotation * calibration.right_translation_m);
    }

    if (handedness == AxisHandedness::kFlipYZ) {
        const Eigen::Vector3d flip(1.0, -1.0, -1.0);
        const Eigen::Matrix3d flip_matrix = flip.asDiagonal();
        rotation = flip_matrix * rotation * flip_matrix;
        translation = flip_matrix * translation;
    }

    rig.right_rotation = rotation;
    rig.right_translation_m = translation;
    return rig;
}

bool reproject_kb4_stereo(const Kb4StereoRig& rig,
                          const Eigen::Vector3d& point_in_left_camera_m,
                          Eigen::Vector2d* left_pixel,
                          Eigen::Vector2d* right_pixel) {
    if (left_pixel == nullptr || right_pixel == nullptr) {
        return false;
    }
    const Eigen::Vector3d point_in_right =
        rig.right_rotation * point_in_left_camera_m +
        rig.right_translation_m;
    if (!rig.left.project(point_in_left_camera_m, left_pixel)) {
        return false;
    }
    return rig.right.project(point_in_right, right_pixel);
}

}  // namespace hand_pointer
