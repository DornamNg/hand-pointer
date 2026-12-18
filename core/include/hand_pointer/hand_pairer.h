#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "hand_pointer/hand_observation.h"
#include "hand_pointer/stereo_triangulator.h"

namespace hand_pointer {

/// How much weight the per-image handedness label carries.
///
/// MediaPipe decides handedness from appearance, per image, and the two eyes
/// look at the same hand from 22 degrees apart at 30 cm. A hand seen edge-on
/// mid-pinch is exactly the case where the two views disagree about the label
/// while still describing the same hand -- the scales give it away (they match
/// to a fraction of a percent). Treating a mixed label as "two different hands"
/// therefore rejects the one gesture the product exists for.
enum class SidePolicy {
    /// The label is not a gate. The side comes from the triangulated palm
    /// triangle instead (chirality), which is rotation invariant: a hand that
    /// turns does not change side, only a mirror does. This is the default,
    /// because it is the only one of the four that survives a hand held
    /// edge-on.
    kGeometry,
    kStrict,   ///< both eyes must call it a right hand (historical behaviour)
    kLenient,  ///< mixed labels tolerated if the two hand scales nearly match
    kIgnore,   ///< the label is not a gate at all, and neither is geometry
    /// Either hand is accepted and the side is reported, never gated. The side
    /// comes from the palm-triangle chirality when it is measurable; when the
    /// palm is flat the two eyes' labels decide if they agree, and a right hand
    /// is assumed when they disagree. Both labels agreeing on the opposite
    /// side from the triangle still wins (the triangle's thumb tip is the
    /// weakest point) and sets chirality_conflict. This is the default: the
    /// pointer is a pointer, not a right-hand-only device, and the left hand
    /// passes every other gate identically (it is the same shape seen through
    /// the same cameras).
    kAny,
};

struct HandPairerConfig {
    double max_epipolar_distance_px = 40.0;
    double min_scale_ratio = 0.67;
    double max_scale_ratio = 1.50;
    double min_confidence = 0.30;
    /// Per-point presence gate for the 21-landmark triangulation. A point
    /// below this in either eye is left unmeasured rather than triangulated
    /// from a guess: MediaPipe reports low presence for fingertips hidden
    /// behind another finger, and those guesses jump between frames.
    double min_landmark_presence = 0.30;
    SidePolicy side_policy = SidePolicy::kAny;
    /// kLenient only: how close the two views' hand sizes must be when their
    /// labels disagree. Deliberately tighter than min/max_scale_ratio, because
    /// here it is standing in for the label rather than merely sanity-checking.
    double lenient_scale_ratio_min = 0.85;
    double lenient_scale_ratio_max = 1.18;
    /// kGeometry and kAny: the sign that means "right hand" in the triangulated
    /// frame. Measured, not assumed -- on hand7 (200 frames) and hand8 (213
    /// frames) the triple product was positive on every single frame, so +1 is
    /// the value this rig produces for a right hand. A left hand mirrors it, so
    /// kAny reports it as kLeft.
    double right_hand_sign = 1.0;
    /// kGeometry and kAny: below this magnitude the palm triangle is too close
    /// to collinear for the sign to mean anything, and the side is not guessed
    /// from geometry (kGeometry skips the gate; kAny falls back to the labels).
    /// The smallest value seen on a real right hand was 0.117 (hand7) / 0.142
    /// (hand8), so this only fires on genuinely flat geometry.
    double min_chirality_magnitude = 0.08;
};

/// Which gate refused a candidate pair. Ordered by the order they are checked,
/// so a caller can keep the most-advanced rejection of several combinations.
enum class PairRejectReason {
    kNone,
    kNotFound,
    kLowConfidence,
    kWrongSide,
    kEpipolarDistance,
    kScaleRatio,
    kTriangulationInvalid,
};

const char* pair_reject_reason_text(PairRejectReason reason);

/// Why a pair was refused, plus the numbers the gate looked at.
///
/// pair() is deliberately opaque at the call site — a rejected frame looks the
/// same whether the handedness label was wrong or the two rays missed by 40px.
/// A replay that just counts rejections cannot tell those apart, and the fix is
/// different in each case, so the measurements ride along here.
struct PairDiagnosis {
    PairRejectReason reason = PairRejectReason::kNone;
    double epipolar_px = 0.0;
    double scale_ratio = 0.0;   // left.hand_scale_px / right.hand_scale_px
    double left_scale_px = 0.0;
    double right_scale_px = 0.0;
    double left_confidence = 0.0;
    double right_confidence = 0.0;
    HandSide left_side = HandSide::kRight;
    HandSide right_side = HandSide::kRight;
    /// The measured 3D chirality, when the palm triangle was usable. Printed on
    /// rejected frames even when it is not the gate that failed, because it is
    /// the number that decides whether a hand-side rejection is real.
    bool chirality_measured = false;
    double chirality = 0.0;
    /// The 3D chirality said "not a right hand" while both eyes' own labels said
    /// it was one. The pair was accepted anyway; this flag is what makes the
    /// decision visible instead of silent, because a frame where the two
    /// signals disagree is exactly where a future bug will hide.
    bool chirality_conflict = false;
    /// Only meaningful when reason == kTriangulationInvalid: the first landmark
    /// whose rays did not meet, and the triangulator's own verdict on it. Which
    /// landmark it is matters — the fingertip leaves the field of view long
    /// before the wrist does.
    HandLandmarkIndex failing_landmark = HandLandmarkIndex::kWrist;
    TriangulationResult failing_landmark_result;
};

class HandPairer {
public:
    HandPairer(StereoTriangulator triangulator, HandPairerConfig config);

    std::optional<HandObservation> pair(const HandCandidate& left,
                                        const HandCandidate& right,
                                        std::int64_t timestamp_ns) const;

    std::optional<HandObservation> pair_best(
        const std::vector<HandCandidate>& left,
        const std::vector<HandCandidate>& right,
        std::int64_t timestamp_ns) const;

    /// Same gates as pair(), reported instead of swallowed. Costs one extra
    /// triangulation when the pair would have passed, so it belongs on the
    /// diagnostic path only — never per frame on the live path.
    PairDiagnosis diagnose(const HandCandidate& left,
                           const HandCandidate& right) const;

private:
    /// What the palm triangle says once its three points exist in 3D.
    struct PalmGeometry {
        bool measured = false;
        double width_m = 0.0;
        double length_m = 0.0;
        bool chirality_measured = false;
        double chirality = 0.0;
        HandSide side = HandSide::kRight;
    };

    /// The gates that need no triangulation. pair() runs this too, so the
    /// rejections a replay explains are always the ones the pipeline applied.
    PairDiagnosis diagnose_gates(const HandCandidate& left,
                                 const HandCandidate& right) const;

    /// Palm width, palm length and the chirality sign. Shared by pair() and
    /// diagnose() so both agree on which hand this is.
    PalmGeometry palm_geometry(const TriangulationResult& wrist,
                               const TriangulationResult& index_mcp,
                               const TriangulationResult& pinky_mcp,
                               const TriangulationResult& thumb_tip) const;

    StereoTriangulator triangulator_;
    HandPairerConfig config_;
};

}  // namespace hand_pointer
