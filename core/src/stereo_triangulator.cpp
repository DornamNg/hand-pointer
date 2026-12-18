#include "hand_pointer/stereo_triangulator.h"

#include <Eigen/LU>

#include <algorithm>
#include <cmath>
#include <utility>

namespace hand_pointer {
namespace {

/// Unit ray through an already-undistorted pixel, in that camera's frame.
Eigen::Vector3d ray_direction(const PinholeCamera& camera,
                              const Eigen::Vector2d& ideal_pixel) {
    const double fx = camera.intrinsics(0, 0);
    const double fy = camera.intrinsics(1, 1);
    const double cx = camera.intrinsics(0, 2);
    const double cy = camera.intrinsics(1, 2);
    Eigen::Vector3d direction((ideal_pixel.x() - cx) / fx,
                              (ideal_pixel.y() - cy) / fy, 1.0);
    return direction.normalized();
}

constexpr double kEpipolarNearDepthM = 0.02;
// Each level scans uniformly in 1/depth -- parallax is linear there, so the
// samples stay equally spaced in the image -- then brackets the winner. Three
// levels of 64/32/16 resolve the curve far below one pixel without assuming it
// is unimodal, which it is not once the right model's theta clamp starts
// rejecting samples.
constexpr int kEpipolarLevelSamples[] = {64, 32, 16};

}  // namespace

const char* triangulation_reject_text(TriangulationReject reason) {
    switch (reason) {
        case TriangulationReject::kNone:
            return "none";
        case TriangulationReject::kUnprojectFailed:
            return "unproject_failed";
        case TriangulationReject::kParallelRays:
            return "parallel_rays";
        case TriangulationReject::kBehindCamera:
            return "behind_camera";
        case TriangulationReject::kTooFar:
            return "too_far";
        case TriangulationReject::kOutsideModel:
            return "outside_model";
        case TriangulationReject::kReprojectionError:
            return "reprojection_error";
    }
    return "unknown";
}

namespace {

/// A rejection that still says which gate it was, and carries whatever was
/// already computed so the caller can print it.
TriangulationResult rejected(TriangulationReject reason) {
    TriangulationResult result;
    result.reject = reason;
    return result;
}

}  // namespace

StereoTriangulator::StereoTriangulator(StereoCalibration calibration,
                                       StereoCameraModel model,
                                       double max_reprojection_error_px,
                                       double max_depth_m)
    : calibration_(std::move(calibration)),
      model_(model),
      max_reprojection_error_px_(max_reprojection_error_px),
      max_depth_m_(max_depth_m) {
    if (model_ == StereoCameraModel::kFisheyeKb4) {
        kb4_ = make_kb4_stereo_rig(calibration_,
                                   Kb4CoefficientMapping::kSkipThirdRaw,
                                   AxisHandedness::kAsRecorded,
                                   PoseDirection::kLeftToRight);
    }
}

TriangulationResult StereoTriangulator::triangulate(
    const Eigen::Vector2d& left_pixel,
    const Eigen::Vector2d& right_pixel) const {
    const bool fisheye = model_ == StereoCameraModel::kFisheyeKb4;

    // What the reprojection is compared against: ideal coordinates for the
    // pinhole model, because that is the space undistort_pixel inverts; the raw
    // observed pixels for the fisheye, because that is the space the detector
    // reported and therefore the space the 2 px gate is meaningful in.
    Eigen::Vector2d left_measure = left_pixel;
    Eigen::Vector2d right_measure = right_pixel;
    Eigen::Vector3d left_ray = Eigen::Vector3d::Zero();
    Eigen::Vector3d right_ray = Eigen::Vector3d::Zero();

    if (fisheye) {
        if (!kb4_.left.unproject(left_pixel, &left_ray) ||
            !kb4_.right.unproject(right_pixel, &right_ray)) {
            // Outside the calibrated theta range of one eye.
            return rejected(TriangulationReject::kUnprojectFailed);
        }
    } else {
        left_measure = undistort_pixel(calibration_.left, left_pixel);
        right_measure = undistort_pixel(calibration_.right, right_pixel);
        left_ray = ray_direction(calibration_.left, left_measure);
        right_ray = ray_direction(calibration_.right, right_measure);
    }

    // A direction is covector-like under a pose change: p_right = R*p_left + t
    // moves points, so a direction expressed in the left frame is R^T*d.
    const Eigen::Vector3d right_ray_left =
        calibration_.right_rotation.transpose() * right_ray;
    const Eigen::Vector3d right_centre =
        -calibration_.right_rotation.transpose() *
        calibration_.right_translation_m;

    // Closest approach of the two rays. Rays are unit length, so the normal
    // equations collapse to this. `offset` is the left ray origin minus the
    // right ray origin (the left camera centre is the origin).
    const double cosine = left_ray.dot(right_ray_left);
    const double denominator = 1.0 - cosine * cosine;
    if (!std::isfinite(denominator) || std::abs(denominator) < 1e-9) {
        // Parallel rays carry no depth.
        return rejected(TriangulationReject::kParallelRays);
    }
    const Eigen::Vector3d offset = -right_centre;
    const double left_projection = left_ray.dot(offset);
    const double right_projection = right_ray_left.dot(offset);
    const double along_left =
        (cosine * right_projection - left_projection) / denominator;
    const double along_right =
        (right_projection - cosine * left_projection) / denominator;

    const Eigen::Vector3d point_on_left = left_ray * along_left;
    const Eigen::Vector3d point_on_right =
        right_centre + right_ray_left * along_right;
    const Eigen::Vector3d point = 0.5 * (point_on_left + point_on_right);
    if (!point.allFinite() || along_left <= 0.0 || along_right <= 0.0) {
        return rejected(TriangulationReject::kBehindCamera);
    }

    const Eigen::Vector3d point_in_right =
        calibration_.right_rotation * point +
        calibration_.right_translation_m;
    if (point.norm() > max_depth_m_) {
        TriangulationResult result = rejected(TriangulationReject::kTooFar);
        result.position_m = point;
        return result;
    }
    if (!fisheye && (point.z() <= 0.01 || point_in_right.z() <= 0.01)) {
        TriangulationResult result = rejected(TriangulationReject::kBehindCamera);
        result.position_m = point;
        return result;
    }

    Eigen::Vector2d left_reprojection;
    Eigen::Vector2d right_reprojection;
    if (fisheye) {
        // project() is also the gate for "in front of the camera" (z > 0) and
        // "inside the calibrated field" (theta <= the 1.25 rad clamp), so a
        // reconstruction pushed off the model by its own reprojection error is
        // rejected here rather than silently kept.
        if (!kb4_.left.project(point, &left_reprojection) ||
            !kb4_.right.project(point_in_right, &right_reprojection)) {
            TriangulationResult result =
                rejected(TriangulationReject::kOutsideModel);
            result.position_m = point;
            return result;
        }
    } else {
        left_reprojection = project_pixel(calibration_.left, point);
        right_reprojection = project_pixel(calibration_.right, point_in_right);
    }

    const double error =
        std::max((left_reprojection - left_measure).norm(),
                 (right_reprojection - right_measure).norm());
    if (!std::isfinite(error) || error > max_reprojection_error_px_) {
        TriangulationResult result =
            rejected(TriangulationReject::kReprojectionError);
        result.position_m = point;
        result.reprojection_error_px = error;
        result.ray_gap_m = (point_on_left - point_on_right).norm();
        return result;
    }

    return {point, error, (point_on_left - point_on_right).norm(), true};
}

double StereoTriangulator::epipolar_distance_px(
    const Eigen::Vector2d& left_pixel,
    const Eigen::Vector2d& right_pixel) const {
    if (model_ == StereoCameraModel::kFisheyeKb4) {
        return epipolar_distance_kb4(left_pixel, right_pixel);
    }

    const Eigen::Vector2d left =
        undistort_pixel(calibration_.left, left_pixel);
    const Eigen::Vector2d right =
        undistort_pixel(calibration_.right, right_pixel);
    const Eigen::Vector3d translation = calibration_.right_translation_m;
    Eigen::Matrix3d skew;
    skew << 0.0, -translation.z(), translation.y(),
        translation.z(), 0.0, -translation.x(),
        -translation.y(), translation.x(), 0.0;
    const Eigen::Matrix3d fundamental =
        calibration_.right.intrinsics.inverse().transpose() * skew *
        calibration_.right_rotation * calibration_.left.intrinsics.inverse();

    const Eigen::Vector3d left_homogeneous(left.x(), left.y(), 1.0);
    const Eigen::Vector3d right_homogeneous(right.x(), right.y(), 1.0);
    const Eigen::Vector3d right_line = fundamental * left_homogeneous;
    const Eigen::Vector3d left_line =
        fundamental.transpose() * right_homogeneous;
    const double numerator =
        std::abs(right_homogeneous.dot(right_line));
    const double denominator =
        std::sqrt(right_line.x() * right_line.x() +
                  right_line.y() * right_line.y() +
                  left_line.x() * left_line.x() +
                  left_line.y() * left_line.y());
    return denominator > 1e-12 ? numerator / denominator : kEpipolarUnmeasurablePx;
}

double StereoTriangulator::epipolar_distance_kb4(
    const Eigen::Vector2d& left_pixel,
    const Eigen::Vector2d& right_pixel) const {
    Eigen::Vector3d left_ray;
    if (!kb4_.left.unproject(left_pixel, &left_ray)) {
        return kEpipolarUnmeasurablePx;
    }

    const auto distance_at = [&](double inverse_depth) {
        const Eigen::Vector3d point = left_ray * (1.0 / inverse_depth);
        Eigen::Vector2d pixel;
        if (!kb4_.right.project(
                kb4_.right_rotation * point + kb4_.right_translation_m,
                &pixel)) {
            return kEpipolarUnmeasurablePx;  // this depth is not in the right model
        }
        return (pixel - right_pixel).norm();
    };

    // Uniform in 1/depth, from the far limit up to the near one: parallax is
    // linear there, so consecutive samples stay roughly equally spaced in the
    // image instead of crowding against the sensor centre.
    const double near_inverse =
        1.0 / std::min(kEpipolarNearDepthM, max_depth_m_);
    const double far_inverse = 1.0 / max_depth_m_;
    double low = far_inverse;
    double high = near_inverse;
    double best = kEpipolarUnmeasurablePx;

    for (const int sample_count : kEpipolarLevelSamples) {
        if (sample_count < 2 || high <= low) {
            break;
        }
        const double step = (high - low) / (sample_count - 1);
        double best_inverse = low;
        double level_best = kEpipolarUnmeasurablePx;
        for (int index = 0; index < sample_count; ++index) {
            const double inverse_depth = low + index * step;
            const double distance = distance_at(inverse_depth);
            if (distance < level_best) {
                level_best = distance;
                best_inverse = inverse_depth;
            }
        }
        best = std::min(best, level_best);
        low = std::max(far_inverse, best_inverse - step);
        high = std::min(near_inverse, best_inverse + step);
    }
    return best;
}

}  // namespace hand_pointer
