#pragma once

#include <array>
#include <cstdint>

#include <Eigen/Core>

namespace hand_pointer {

enum class HandSide {
    kLeft,
    kRight,
};

struct Landmark3 {
    Eigen::Vector3d position_m = Eigen::Vector3d::Zero();
    double confidence = 0.0;
};

/// What a stereo pair adds beyond the three points one eye can give.
///
/// Both flags start false because a pair can be perfectly usable without them:
/// the finger roots are often clipped by the frame, and the two rays can be so
/// skewed that the triangulator refuses the extra point. The pinch gates then
/// skip their check rather than act on a guessed value.
struct StereoQuality {
    bool rays_measured = false;
    double index_ray_gap_m = 0.0;    // distance between the index-tip rays, m
    bool palm_measured = false;
    /// The 3D chirality disagreed with both eyes' own handedness labels, and
    /// the frame was kept anyway. Counted in the summary so the rate of these
    /// is visible: a high rate means the chirality gate is not the arbiter it
    /// was designed to be, and a low one means it is costing frames.
    bool chirality_conflict = false;
    double palm_width_m = 0.0;       // index MCP to pinky MCP, m
    /// Wrist to index MCP. Same two triangulations as the width, so it is
    /// available together with it -- and it is the length that does not change
    /// when the fingers move, which is what a size-normalised pinch threshold
    /// has to divide by.
    double palm_length_m = 0.0;
    /// Which hand the 3D points describe. Computed from the palm triangle, not
    /// read off MediaPipe's per-image label: the label flips between eyes on the
    /// same hand, while the triple product below is rotation invariant and only
    /// changes under a mirror (see HandPairer::chirality).
    bool chirality_measured = false;
    /// sin of the angle between the palm normal and the wrist-to-thumb
    /// direction; positive for a right hand with the default sign convention,
    /// and near zero when the three palm points are almost collinear.
    double chirality = 0.0;
};

/// MediaPipe's own landmark numbering, used as the array slot so that
/// `landmarks_px[i]` means landmark i and nothing has to be translated.
/// Before 2026-12-15 these were packed into slots 0..4 (0,8,4,5,17) because
/// only five points were kept; the other sixteen were discarded on every frame
/// even though MediaPipe had already computed them.
enum class HandLandmarkIndex : std::size_t {
    kWrist = 0,
    kThumbTip = 4,
    kIndexMcp = 5,
    kIndexTip = 8,
    /// Middle-finger root: the other end of the palm's symmetry axis from the
    /// wrist. The probe filters the midpoint of the two as the palm centre the
    /// 2D cursor maps (mirror-symmetric, unlike the index fingertip).
    kMiddleMcp = 9,
    kPinkyMcp = 17,
};

inline constexpr std::size_t kHandLandmarkCount = 21;

struct HandObservation {
    bool found = false;
    HandSide side = HandSide::kRight;
    Landmark3 wrist;
    Landmark3 index_tip;
    Landmark3 thumb_tip;
    /// All 21 landmarks in the left camera frame, triangulated when both eyes
    /// saw the point with enough presence. `landmark_measured[i]` is false
    /// when the point was skipped (occluded, low presence, or the two rays
    /// did not meet); the three named fields above are always valid.
    std::array<Landmark3, kHandLandmarkCount> landmarks_m = {};
    std::array<bool, kHandLandmarkCount> landmark_measured = {};
    StereoQuality quality;
    std::int64_t timestamp_ns = 0;
};

struct HandCandidate {
    bool found = false;
    HandSide side = HandSide::kRight;
    double confidence = 0.0;
    double hand_scale_px = 0.0;
    std::array<Eigen::Vector2d, kHandLandmarkCount> landmarks_px = {};
    /// Per-point presence from MediaPipe (1.0 when the model does not report
    /// it). Fingertips that are occluded by another finger come back with a
    /// low value and a guessed position; the pairer uses this to refuse them
    /// rather than triangulate a guess.
    std::array<double, kHandLandmarkCount> landmark_presence = {};
};

}  // namespace hand_pointer
