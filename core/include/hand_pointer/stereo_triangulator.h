#pragma once

#include <Eigen/Core>

#include "hand_pointer/camera_calibration.h"
#include "hand_pointer/cv10_fisheye_kb4.h"

namespace hand_pointer {

/// How a pixel is turned back into a ray. The CV10 locator stores a fisheye
/// theta-polynomial, so the OpenCV radtan model that camera_calibration.h
/// implements is the wrong inverse for this kit -- and not slightly wrong: the
/// right eye sees the working volume 60-70 degrees off its own axis, where the
/// two models disagree by hundreds of millimetres of range.
enum class StereoCameraModel {
    /// `PinholeCamera::distortion` as k1,k2,p1,p2,k3, rays as (x-cx)/fx.
    /// Correct for a normal rectilinear lens; kept for the tests that describe
    /// one.
    kPinholeRadtan,
    /// Monado T_DISTORTION_FISHEYE_KB4, see cv10_fisheye_kb4.h. Coefficients
    /// are taken with the kit's slot order (raw[0], raw[1], raw[3], raw[4]) and
    /// the pose as recorded with `p_right = R*p_left + t`. That is the
    /// combination the reference pipeline was validated against on real
    /// captures, so the triangulator fixes it instead of exposing the ablation
    /// knobs here.
    kFisheyeKb4,
};

/// Why triangulation declined a pixel pair.
///
/// These are physical conditions, not tunable scores, and they fail for
/// different reasons: a pixel outside the fisheye clamp is a calibration or
/// pose problem, a reprojection error is a landmark problem, and a pair that
/// lands behind an eye is a pairing problem. An invalid result that does not
/// say which one leaves a replay diagnostician guessing.
enum class TriangulationReject {
    kNone = 0,
    kUnprojectFailed,   // the pixel is outside one eye's calibrated field
    kParallelRays,      // the two rays carry no depth
    kBehindCamera,      // closest approach lands behind one eye
    kTooFar,            // beyond max_depth_m
    kOutsideModel,      // reprojection falls outside the fisheye theta clamp
    kReprojectionError, // the two pixels do not agree on one 3D point
};

const char* triangulation_reject_text(TriangulationReject reason);

struct TriangulationResult {
    Eigen::Vector3d position_m = Eigen::Vector3d::Zero();
    double reprojection_error_px = 0.0;
    /// Distance between the two back-projected rays at their closest approach.
    /// A well-matched stereo point puts this near zero; it is the only honest
    /// measure of whether a pair of image points describes one 3D point.
    double ray_gap_m = 0.0;
    bool valid = false;
    /// Set on both paths: kNone when valid. position_m and
    /// reprojection_error_px are still filled on the rejections that got far
    /// enough to compute them, so a rejected point is inspectable.
    TriangulationReject reject = TriangulationReject::kNone;
};

class StereoTriangulator {
public:
    /// \param max_reprojection_error_px A degeneracy bound, not an acceptance
    ///        threshold. The default is set at roughly the ray-gap gate the
    ///        pinch machine already applies (15 mm at a 0.3 m working point),
    ///        so it only catches pairs whose two rays describe different
    ///        points. A tighter bound is tempting and wrong here: on real
    ///        captures the landmarks disagree by 2-3 px as a matter of course,
    ///        and the frames where they disagree most are the ones where the
    ///        user is actually pinching, because the fingertips overlap. Each
    ///        such rejection costs more than a noisy frame -- a missing
    ///        observation clears the pinch latch, so a run of them loses every
    ///        subsequent click.
    explicit StereoTriangulator(
        StereoCalibration calibration,
        StereoCameraModel model = StereoCameraModel::kPinholeRadtan,
        double max_reprojection_error_px = 12.0,
        double max_depth_m = 10.0);

    TriangulationResult triangulate(const Eigen::Vector2d& left_pixel,
                                    const Eigen::Vector2d& right_pixel) const;

    double epipolar_distance_px(const Eigen::Vector2d& left_pixel,
                                const Eigen::Vector2d& right_pixel) const;

    /// Value epipolar_distance_px returns when there is no distance to report:
    /// a pixel falls outside the calibrated fisheye circle (the image corners
    /// are extrapolation) or no depth along the left ray lands inside the right
    /// model. Finite and astronomically large so a plain `> threshold` still
    /// refuses the pair; is_epipolar_measurable() tells it apart from a real
    /// residual so the caller can name the true failure instead.
    static constexpr double kEpipolarUnmeasurablePx = 1e12;
    static bool is_epipolar_measurable(double distance_px) {
        return distance_px < kEpipolarUnmeasurablePx;
    }

    StereoCameraModel model() const { return model_; }

private:
    /// Fisheye only: the fundamental matrix assumes a projective camera, so the
    /// epipolar curve in the right image is traced by projecting the left ray
    /// at a sweep of depths and taking the closest landing point.
    double epipolar_distance_kb4(const Eigen::Vector2d& left_pixel,
                                 const Eigen::Vector2d& right_pixel) const;

    StereoCalibration calibration_;
    StereoCameraModel model_ = StereoCameraModel::kPinholeRadtan;
    Kb4StereoRig kb4_;
    double max_reprojection_error_px_ = 12.0;
    double max_depth_m_ = 10.0;
};

}  // namespace hand_pointer
