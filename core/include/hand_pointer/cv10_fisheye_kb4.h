#pragma once

#include <Eigen/Core>

#include "hand_pointer/camera_calibration.h"

namespace hand_pointer {

// The CV10 locator calibration stores a fisheye theta-polynomial, not the
// OpenCV radtan model that PinholeCamera::distortion was written for. The
// only direct evidence for its layout is the HwVRGlassLite projective shader
// (desktop-mode/src/dm_gfx.cpp):
//
//   float r  = length(p);
//   float th = min(atan(r), 1.25);
//   float rd = th + gDist.x*t3 + gDist.y*t5 + gDist.z*t7 + gDist.w*t9;
//   float su = (p.x * s * gIntr.x + gIntr.z) * (1.0 / 640.0);
//
// with gIntr = fx, fy, cx, cy and gDist = k0, k1, k3, k4: four terms taken out
// of the eight stored doubles with index 2 skipped. That is exactly Monado's
// T_DISTORTION_FISHEYE_KB4 with the unit leading term written out:
//
//   r_d = theta * (1 + k1*theta^2 + k2*theta^4 + k3*theta^6 + k4*theta^8)
//
// KB4 has exactly four coefficient slots, so the unit leading term is the only
// reading that fits; a "k1*theta + k2*theta^3 + ..." reading would need five.
//
// The shader clamps theta at 1.25 rad (71.6 deg). On the recorded calibration
// fx * rd(1.25) = 326.9 px while the horizontal edge sits at 320.9 px, i.e.
// the calibrated polynomial just covers the horizontal field and the four
// corners (r = 403 px) are extrapolation. Keep the clamp: it makes the model
// honest about where it stops being calibrated.
constexpr double kCv10FisheyeMaxThetaRad = 1.25;

struct FisheyeKb4Camera {
    double fx = 0.0;
    double fy = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    double k1 = 0.0;
    double k2 = 0.0;
    double k3 = 0.0;
    double k4 = 0.0;
    int width = 0;
    int height = 0;

    // Radius (in normalized (x-cx)/fx units) at kCv10FisheyeMaxThetaRad.
    double max_normalized_radius() const;

    // Projects a direction given in this camera's own frame (+Z forward, not
    // necessarily normalized). Returns false when the ray is at or behind the
    // focal plane, or outside the calibrated theta range.
    bool project(const Eigen::Vector3d& direction,
                 Eigen::Vector2d* pixel) const;

    // Inverse of project(). Returns false outside the calibrated radius.
    bool unproject(const Eigen::Vector2d& pixel,
                   Eigen::Vector3d* direction) const;

    bool is_inside_valid_fov(const Eigen::Vector2d& pixel) const;
};

enum class Kb4CoefficientMapping {
    // raw[0], raw[1], raw[3], raw[4] -> k1..k4. Matches the shader's
    // gDist = (k0, k1, k3, k4).
    kSkipThirdRaw,
    // raw[0..3] -> k1..k4. Ablation only: settles whether raw[2] is a real
    // coefficient or a skipped slot.
    kFirstFourRaw,
};

FisheyeKb4Camera make_kb4_camera(const PinholeCamera& camera,
                                 Kb4CoefficientMapping mapping);

// The recorded Tcm is a right-camera pose whose meaning is not documented by
// the vendor. Both remaining degrees of freedom are exposed instead of being
// guessed: which handedness the coordinates use, and which direction the
// stored transform points. Pick the combination by reprojection error against
// a real checkerboard, never by preference.
enum class AxisHandedness {
    kAsRecorded,
    kFlipYZ,  // R' = F R F, t' = F t with F = diag(1, -1, -1)
};

enum class PoseDirection {
    kLeftToRight,
    kRightToLeft,  // invert the stored pair before use
};

struct Kb4StereoRig {
    FisheyeKb4Camera left;
    FisheyeKb4Camera right;
    // Maps a point in left-camera coordinates to right-camera coordinates:
    //   p_right = right_rotation * p_left + right_translation_m
    Eigen::Matrix3d right_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d right_translation_m = Eigen::Vector3d::Zero();
};

Kb4StereoRig make_kb4_stereo_rig(const StereoCalibration& calibration,
                                 Kb4CoefficientMapping mapping,
                                 AxisHandedness handedness,
                                 PoseDirection direction);

// Projects one 3D point (left-camera frame, metres) into both views. This is
// the primitive the checkerboard reprojection test needs; it only checks that
// a ray reaches both sensors, not that the calibration is correct.
bool reproject_kb4_stereo(const Kb4StereoRig& rig,
                          const Eigen::Vector3d& point_in_left_camera_m,
                          Eigen::Vector2d* left_pixel,
                          Eigen::Vector2d* right_pixel);

}  // namespace hand_pointer
