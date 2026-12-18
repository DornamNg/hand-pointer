#include "hand_pointer/hand_pairer.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <utility>

namespace hand_pointer {

const char* pair_reject_reason_text(PairRejectReason reason) {
    switch (reason) {
        case PairRejectReason::kNone:
            return "none";
        case PairRejectReason::kNotFound:
            return "not_found";
        case PairRejectReason::kLowConfidence:
            return "low_confidence";
        case PairRejectReason::kWrongSide:
            return "wrong_side";
        case PairRejectReason::kEpipolarDistance:
            return "epipolar_distance";
        case PairRejectReason::kScaleRatio:
            return "scale_ratio";
        case PairRejectReason::kTriangulationInvalid:
            return "triangulation_invalid";
    }
    return "unknown";
}

HandPairer::HandPairer(StereoTriangulator triangulator,
                       HandPairerConfig config)
    : triangulator_(std::move(triangulator)), config_(config) {}

HandPairer::PalmGeometry HandPairer::palm_geometry(
    const TriangulationResult& wrist,
    const TriangulationResult& index_mcp,
    const TriangulationResult& pinky_mcp,
    const TriangulationResult& thumb_tip) const {
    PalmGeometry geometry;
    if (!index_mcp.valid || !pinky_mcp.valid) {
        return geometry;  // the roots sit at the edge of the shared view
    }
    geometry.width_m =
        (index_mcp.position_m - pinky_mcp.position_m).norm();
    geometry.measured = geometry.width_m > 1e-4;

    if (wrist.valid) {
        geometry.length_m =
            (index_mcp.position_m - wrist.position_m).norm();
    }

    if (!geometry.measured || !wrist.valid || !thumb_tip.valid) {
        return geometry;
    }

    // Scalar triple product: u x v is the palm normal, and its projection on
    // the wrist-to-thumb direction says which side of the palm the thumb is on.
    // Dividing by the three lengths makes it a sine, so the value means the
    // same at 25 cm and at 60 cm, and a degenerate (nearly collinear) palm
    // shows up as a magnitude near zero instead of as a random sign.
    const Eigen::Vector3d u = index_mcp.position_m - wrist.position_m;
    const Eigen::Vector3d v = pinky_mcp.position_m - wrist.position_m;
    const Eigen::Vector3d w = thumb_tip.position_m - wrist.position_m;
    const double scale = u.norm() * v.norm() * w.norm();
    if (!(scale > 1e-9)) {
        return geometry;
    }
    const double chirality = u.cross(v).dot(w) / scale;
    if (std::abs(chirality) < config_.min_chirality_magnitude) {
        return geometry;  // flat palm: the sign would be noise, not a side
    }
    geometry.chirality_measured = true;
    geometry.chirality = chirality;
    geometry.side = chirality * config_.right_hand_sign > 0.0
                        ? HandSide::kRight
                        : HandSide::kLeft;
    return geometry;
}

PairDiagnosis HandPairer::diagnose_gates(const HandCandidate& left,
                                        const HandCandidate& right) const {
    PairDiagnosis diagnosis;
    diagnosis.left_scale_px = left.hand_scale_px;
    diagnosis.right_scale_px = right.hand_scale_px;
    diagnosis.left_confidence = left.confidence;
    diagnosis.right_confidence = right.confidence;
    diagnosis.left_side = left.side;
    diagnosis.right_side = right.side;
    if (left.hand_scale_px > 0.0 && right.hand_scale_px > 0.0) {
        diagnosis.scale_ratio = left.hand_scale_px / right.hand_scale_px;
    }

    if (!left.found || !right.found) {
        diagnosis.reason = PairRejectReason::kNotFound;
        return diagnosis;
    }
    if (left.confidence < config_.min_confidence ||
        right.confidence < config_.min_confidence) {
        diagnosis.reason = PairRejectReason::kLowConfidence;
        return diagnosis;
    }
    // Both eyes should call it a right hand: the left camera sees the same hand
    // and MediaPipe labels it per image, so a mismatch can mean the two views
    // are looking at different hands. It can also mean the same hand seen from
    // two angles -- which is why the default policy does not trust the label at
    // all and the geometry gate below decides instead (see SidePolicy).
    if (left.side != HandSide::kRight || right.side != HandSide::kRight) {
        bool tolerated = false;
        if (config_.side_policy == SidePolicy::kIgnore ||
            config_.side_policy == SidePolicy::kGeometry ||
            config_.side_policy == SidePolicy::kAny) {
            tolerated = true;
        } else if (config_.side_policy == SidePolicy::kLenient) {
            // One view still has to see a right hand, and the two views must
            // agree on the hand's size to within the lenient band. Two different
            // hands at 12 cm baseline essentially never match that closely.
            const bool one_is_right =
                left.side == HandSide::kRight || right.side == HandSide::kRight;
            const bool scales_near_match =
                diagnosis.scale_ratio >= config_.lenient_scale_ratio_min &&
                diagnosis.scale_ratio <= config_.lenient_scale_ratio_max;
            tolerated = one_is_right && scales_near_match;
        }
        if (!tolerated) {
            diagnosis.reason = PairRejectReason::kWrongSide;
            return diagnosis;
        }
    }

    diagnosis.epipolar_px = triangulator_.epipolar_distance_px(
        left.landmarks_px[0], right.landmarks_px[0]);
    // Unmeasurable means the wrist pixel lies outside the calibrated fisheye
    // circle (the sensor corners are extrapolation) or its ray never reaches
    // the other eye's model, so there is no epipolar curve to compare with.
    // Treat that as inconclusive rather than failed: triangulating the wrist
    // refuses the pair with unproject_failed a moment later, and the reject
    // line then names the real cause instead of "epipolar_distance" with a
    // 1e12 residual -- which is what a hand held up close to one lens produced
    // for 107 frames in the loss test. A measurable residual that is too large
    // still rejects right here.
    if (StereoTriangulator::is_epipolar_measurable(diagnosis.epipolar_px) &&
        diagnosis.epipolar_px > config_.max_epipolar_distance_px) {
        diagnosis.reason = PairRejectReason::kEpipolarDistance;
        return diagnosis;
    }

    if (left.hand_scale_px <= 0.0 || right.hand_scale_px <= 0.0) {
        diagnosis.reason = PairRejectReason::kScaleRatio;
        return diagnosis;
    }
    if (diagnosis.scale_ratio < config_.min_scale_ratio ||
        diagnosis.scale_ratio > config_.max_scale_ratio) {
        diagnosis.reason = PairRejectReason::kScaleRatio;
        return diagnosis;
    }
    return diagnosis;
}

PairDiagnosis HandPairer::diagnose(const HandCandidate& left,
                                   const HandCandidate& right) const {
    PairDiagnosis diagnosis = diagnose_gates(left, right);
    if (diagnosis.reason != PairRejectReason::kNone) {
        return diagnosis;
    }
    const auto landmark = [this, &left, &right](HandLandmarkIndex index) {
        const auto slot = static_cast<std::size_t>(index);
        return triangulator_.triangulate(left.landmarks_px[slot],
                                         right.landmarks_px[slot]);
    };
    const auto wrist = landmark(HandLandmarkIndex::kWrist);
    const auto index_tip = landmark(HandLandmarkIndex::kIndexTip);
    const auto thumb_tip = landmark(HandLandmarkIndex::kThumbTip);
    for (const auto& [index, result] :
         {std::pair{HandLandmarkIndex::kWrist, wrist},
          std::pair{HandLandmarkIndex::kIndexTip, index_tip},
          std::pair{HandLandmarkIndex::kThumbTip, thumb_tip}}) {
        if (!result.valid) {
            diagnosis.reason = PairRejectReason::kTriangulationInvalid;
            diagnosis.failing_landmark = index;
            diagnosis.failing_landmark_result = result;
            return diagnosis;
        }
    }

    const auto palm = palm_geometry(wrist, landmark(HandLandmarkIndex::kIndexMcp),
                                    landmark(HandLandmarkIndex::kPinkyMcp),
                                    thumb_tip);
    diagnosis.chirality_measured = palm.chirality_measured;
    diagnosis.chirality = palm.chirality;
    if (config_.side_policy == SidePolicy::kGeometry &&
        palm.chirality_measured && palm.side != HandSide::kRight) {
        // The triple product needs the thumb tip's position, and that is the
        // weakest of the four points: with the palm facing the camera the thumb
        // lies against the palm, so its parallax nearly vanishes and the sign
        // of the product becomes noise. Measured on a real palm-facing run:
        // epipolar residual 0.7 px, scale ratio 0.998, both eyes labelling it a
        // right hand with 0.9 confidence, chirality -0.19 -- i.e. every gate
        // but this one passed, and this one was wrong.
        //
        // So a disagreement is no longer a rejection on its own; only both eyes
        // agreeing that it is *not* a right hand is. When they agree with each
        // other but not with the 3D triangle, the 2D evidence is the stronger
        // of the two and the pair is kept, with the conflict recorded.
        const bool labels_say_not_right =
            left.side != HandSide::kRight && right.side != HandSide::kRight;
        if (labels_say_not_right) {
            diagnosis.reason = PairRejectReason::kWrongSide;
            return diagnosis;
        }
        diagnosis.chirality_conflict = true;
    } else if (config_.side_policy == SidePolicy::kAny &&
               palm.chirality_measured) {
        // kAny accepts either hand, so nothing is rejected here; the flag still
        // records the frames where both eyes and the triangle disagree about
        // which hand this is. Mixed labels are not a conflict: the triangle is
        // rotation invariant and the labels are not (see SidePolicy).
        diagnosis.chirality_conflict =
            left.side == right.side && left.side != palm.side;
    }
    return diagnosis;
}

std::optional<HandObservation> HandPairer::pair(
    const HandCandidate& left,
    const HandCandidate& right,
    std::int64_t timestamp_ns) const {
    if (diagnose_gates(left, right).reason != PairRejectReason::kNone) {
        return std::nullopt;
    }

    const auto landmark = [this, &left, &right](HandLandmarkIndex index) {
        const auto slot = static_cast<std::size_t>(index);
        return triangulator_.triangulate(left.landmarks_px[slot],
                                         right.landmarks_px[slot]);
    };

    const auto wrist = landmark(HandLandmarkIndex::kWrist);
    const auto index_tip = landmark(HandLandmarkIndex::kIndexTip);
    const auto thumb_tip = landmark(HandLandmarkIndex::kThumbTip);
    if (!wrist.valid || !index_tip.valid || !thumb_tip.valid) {
        return std::nullopt;
    }

    HandObservation observation;
    observation.timestamp_ns = timestamp_ns;
    const double confidence = std::min(left.confidence, right.confidence);
    observation.wrist = {wrist.position_m, confidence};
    observation.index_tip = {index_tip.position_m, confidence};
    observation.thumb_tip = {thumb_tip.position_m, confidence};
    observation.quality.rays_measured = true;
    observation.quality.index_ray_gap_m = index_tip.ray_gap_m;

    // Palm measurements are optional. The finger roots sit right at the edge of
    // the shared field of view, so requiring them would throw away usable
    // frames; leaving them unmeasured only disables the gates that need them
    // ("is the index actually out", "which hand is this").
    const auto palm = palm_geometry(wrist, landmark(HandLandmarkIndex::kIndexMcp),
                                    landmark(HandLandmarkIndex::kPinkyMcp),
                                    thumb_tip);
    observation.quality.palm_measured = palm.measured;
    observation.quality.palm_width_m = palm.width_m;
    observation.quality.palm_length_m = palm.length_m;
    observation.quality.chirality_measured = palm.chirality_measured;
    observation.quality.chirality = palm.chirality;

    // All 21 landmarks. Same two rays as the three named points above, so the
    // other sixteen cost microseconds of geometry, not another inference --
    // the network has always produced 21. Points whose presence is low in
    // either eye are left unmeasured rather than triangulated from a guess.
    for (std::size_t i = 0; i < kHandLandmarkCount; ++i) {
        if (std::min(left.landmark_presence[i], right.landmark_presence[i]) <
            config_.min_landmark_presence) {
            continue;
        }
        const auto tri = triangulator_.triangulate(left.landmarks_px[i],
                                                   right.landmarks_px[i]);
        if (!tri.valid) {
            continue;
        }
        observation.landmarks_m[i] = {tri.position_m, confidence};
        observation.landmark_measured[i] = true;
    }
    // The three named points are always filled, even when the presence gate
    // would have skipped them: every downstream stage depends on them.
    for (const auto& [index, value] :
         {std::pair{HandLandmarkIndex::kWrist, observation.wrist},
          std::pair{HandLandmarkIndex::kIndexTip, observation.index_tip},
          std::pair{HandLandmarkIndex::kThumbTip, observation.thumb_tip}}) {
        const auto slot = static_cast<std::size_t>(index);
        observation.landmarks_m[slot] = value;
        observation.landmark_measured[slot] = true;
    }

    // The side is what the geometry says, never what the label said. When the
    // palm triangle is unusable there is nothing to contradict the assumption,
    // and a right hand is the only one the product supports.
    if (config_.side_policy == SidePolicy::kAny) {
        // Either hand is supported. The triangle labels the side when it is
        // measurable; a flat palm falls back to the labels when both eyes agree
        // (a left hand then still reports kLeft), and to the right-hand default
        // when they do not. Both labels agreeing on the opposite side from the
        // triangle keeps the labels' side and records the conflict, the same
        // fallback kGeometry uses for a right hand with a noisy thumb tip.
        const bool labels_agree = left.side == right.side;
        if (palm.chirality_measured) {
            if (labels_agree && left.side != palm.side) {
                // Both eyes agreeing against the triangle: the labels win, as
                // in kGeometry, and the disagreement is recorded.
                observation.side = left.side;
                observation.quality.chirality_conflict = true;
            } else {
                observation.side = palm.side;
            }
        } else {
            observation.side = labels_agree ? left.side : HandSide::kRight;
        }
    } else {
        observation.side =
            palm.chirality_measured ? palm.side : HandSide::kRight;
        if (config_.side_policy == SidePolicy::kGeometry &&
            palm.chirality_measured && palm.side != HandSide::kRight) {
            // A left hand passes every other gate -- it is the same shape, seen
            // through the same cameras -- so this is the only thing that refuses it.
            // But only when the eyes agree with the triangle: the thumb tip is the
            // point this product leans on, and its parallax collapses when the palm
            // faces the camera (see diagnose_pair).
            const bool labels_say_not_right =
                left.side != HandSide::kRight && right.side != HandSide::kRight;
            if (labels_say_not_right) {
                return std::nullopt;
            }
            observation.quality.chirality_conflict = true;
            observation.side = HandSide::kRight;
        }
    }

    observation.found = true;
    return observation;
}

std::optional<HandObservation> HandPairer::pair_best(
    const std::vector<HandCandidate>& left,
    const std::vector<HandCandidate>& right,
    std::int64_t timestamp_ns) const {
    std::optional<HandObservation> best;
    double best_score = -1e30;
    for (const auto& left_candidate : left) {
        for (const auto& right_candidate : right) {
            auto observation =
                pair(left_candidate, right_candidate, timestamp_ns);
            if (!observation.has_value()) {
                continue;
            }
            const double epipolar_error =
                triangulator_.epipolar_distance_px(
                    left_candidate.landmarks_px[0],
                    right_candidate.landmarks_px[0]);
            const double scale_ratio =
                left_candidate.hand_scale_px /
                right_candidate.hand_scale_px;
            const double score =
                std::min(left_candidate.confidence,
                         right_candidate.confidence) -
                epipolar_error / 100.0 - std::abs(scale_ratio - 1.0);
            if (score > best_score) {
                best_score = score;
                best = std::move(observation);
            }
        }
    }
    return best;
}

}  // namespace hand_pointer
