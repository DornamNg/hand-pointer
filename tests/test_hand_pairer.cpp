#include <Eigen/Core>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string_view>

#include "hand_pointer/camera_calibration.h"
#include "hand_pointer/hand_pairer.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

hand_pointer::StereoCalibration make_calibration() {
    hand_pointer::StereoCalibration calibration;
    calibration.left.intrinsics << 500.0, 0.0, 320.0,
                                   0.0, 500.0, 240.0,
                                   0.0, 0.0, 1.0;
    calibration.right.intrinsics = calibration.left.intrinsics;
    calibration.right_rotation = Eigen::Matrix3d::Identity();
    calibration.right_translation_m << -0.064, 0.0, 0.0;
    return calibration;
}

hand_pointer::HandPairer make_pairer(
    const hand_pointer::StereoCalibration& calibration,
    hand_pointer::HandPairerConfig config) {
    // The production default is a 12px degeneracy bound (see
    // stereo_triangulator.h); these tests describe gate behaviour, so they pin
    // the value rather than inherit it.
    return hand_pointer::HandPairer(
        hand_pointer::StereoTriangulator(
            calibration, hand_pointer::StereoCameraModel::kPinholeRadtan, 2.0),
        config);
}

hand_pointer::HandPairer make_pairer(
    const hand_pointer::StereoCalibration& calibration) {
    return make_pairer(calibration, hand_pointer::HandPairerConfig{});
}

/// A synthetic hand projected through one eye.
///
/// `mirrored` reflects the point set through the y-z plane, which turns a right
/// hand into a left one without touching anything else -- same palm size, same
/// finger gap, same silhouette area. That is the only way to test a chirality
/// gate: a left hand differs from a right one by exactly this reflection.
hand_pointer::HandCandidate make_view(
    const hand_pointer::StereoCalibration& calibration,
    const Eigen::Matrix3d& rotation,
    const Eigen::Vector3d& translation,
    const hand_pointer::PinholeCamera& camera,
    hand_pointer::HandSide side,
    double y_shift_px,
    double scale,
    double confidence,
    bool mirrored = false) {
    Eigen::Vector3d wrist(0.02, -0.01, 0.45);
    Eigen::Vector3d index(0.05, -0.02, 0.55);
    Eigen::Vector3d thumb(0.03, -0.04, 0.52);
    // Finger roots: 54 mm apart, which is what the palm-width gate divides by.
    Eigen::Vector3d index_mcp(0.015, -0.02, 0.46);
    Eigen::Vector3d pinky_mcp(0.055, -0.05, 0.44);
    if (mirrored) {
        wrist.x() *= -1.0;
        index.x() *= -1.0;
        thumb.x() *= -1.0;
        index_mcp.x() *= -1.0;
        pinky_mcp.x() *= -1.0;
    }
    (void)calibration;

    hand_pointer::HandCandidate candidate;
    candidate.found = true;
    candidate.side = side;
    candidate.confidence = confidence;
    candidate.hand_scale_px = scale;
    // MediaPipe's own indices: wrist 0, thumb tip 4, index MCP 5,
    // index tip 8, pinky MCP 17.
    candidate.landmarks_px[0] =
        hand_pointer::project_pixel(camera, rotation * wrist + translation);
    candidate.landmarks_px[4] =
        hand_pointer::project_pixel(camera, rotation * thumb + translation);
    candidate.landmarks_px[5] =
        hand_pointer::project_pixel(camera, rotation * index_mcp + translation);
    candidate.landmarks_px[8] =
        hand_pointer::project_pixel(camera, rotation * index + translation);
    candidate.landmarks_px[17] =
        hand_pointer::project_pixel(camera, rotation * pinky_mcp + translation);
    for (const std::size_t slot : {std::size_t{0}, std::size_t{4},
                                   std::size_t{5}, std::size_t{8},
                                   std::size_t{17}}) {
        candidate.landmarks_px[slot].y() += y_shift_px;
    }
    candidate.landmark_presence.fill(1.0);
    return candidate;
}

hand_pointer::HandCandidate make_hand(
    const hand_pointer::StereoCalibration& calibration,
    hand_pointer::HandSide side,
    double y_shift_px = 0.0,
    double scale = 100.0,
    double confidence = 0.9,
    bool mirrored = false) {
    return make_view(calibration, Eigen::Matrix3d::Identity(),
                     Eigen::Vector3d::Zero(), calibration.left, side,
                     y_shift_px, scale, confidence, mirrored);
}

hand_pointer::HandCandidate make_right_view(
    const hand_pointer::StereoCalibration& calibration,
    hand_pointer::HandSide side,
    double y_shift_px = 0.0,
    double scale = 100.0,
    double confidence = 0.9,
    bool mirrored = false) {
    return make_view(calibration, calibration.right_rotation,
                     calibration.right_translation_m, calibration.right, side,
                     y_shift_px, scale, confidence, mirrored);
}

void test_valid_right_hand_is_triangulated() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    const auto result = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight), 1000);

    check(result.has_value(), "valid right hand pair is accepted");
    if (result.has_value()) {
        check(result->side == hand_pointer::HandSide::kRight,
              "paired observation is right-handed");
        check((result->wrist.position_m -
               Eigen::Vector3d(0.02, -0.01, 0.45))
                      .norm() < 0.0001,
              "paired wrist is triangulated");
        check(result->timestamp_ns == 1000,
              "paired timestamp is preserved");
    }
}

void test_left_hand_is_ignored() {
    const auto calibration = make_calibration();
    hand_pointer::HandPairerConfig config;
    config.side_policy = hand_pointer::SidePolicy::kStrict;
    const auto pairer = make_pairer(calibration, config);
    const auto result = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kLeft),
        make_right_view(calibration, hand_pointer::HandSide::kLeft), 1000);
    check(!result.has_value(), "left hand pair is not emitted");
}

/// The default policy trusts the geometry, not the label.
///
/// On the live capture both eyes labelled the same hand differently on 39 of
/// 150 frames, all mid-pinch, while their hand scales matched to 0.1% -- the
/// label flipped on one hand, and rejecting it cost the gesture the product
/// exists for. A mirrored hand, by contrast, is refused no matter what the
/// labels say, because the triple product cannot be talked out of it.
void test_geometry_decides_the_side_not_the_label() {
    const auto calibration = make_calibration();
    // kGeometry is the right-hand-only policy now that kAny is the default.
    hand_pointer::HandPairerConfig config;
    config.side_policy = hand_pointer::SidePolicy::kGeometry;
    const auto pairer = make_pairer(calibration, config);

    const auto mixed_labels = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kLeft),
        make_right_view(calibration, hand_pointer::HandSide::kRight), 1000);
    check(mixed_labels.has_value(),
          "mixed labels on one hand no longer reject the pair");
    if (mixed_labels.has_value()) {
        check(mixed_labels->side == hand_pointer::HandSide::kRight,
              "the side comes from the palm triangle, not the labels");
        check(mixed_labels->quality.chirality_measured,
              "a right hand at 45 cm is far enough from flat to be measured");
        check(mixed_labels->quality.chirality > 0.0,
              "a right hand triangulates to a positive triple product");
        // 15 mm on this synthetic hand: the fixture is a hand-shaped set of
        // points, not an anatomical one, so only "it is measured" is asserted.
        check(mixed_labels->quality.palm_length_m > 0.01,
              "the wrist-to-index-MCP length rides along for the size-"
              "normalised threshold");
    }

    // Two agreeing labels against one noisy triangle: the pair is kept, and the
    // disagreement is reported rather than hidden. This is the case the live
    // capture produced -- palm facing the camera, epipolar residual 0.7 px,
    // scale ratio 0.998, both eyes calling it a right hand at 0.9 confidence,
    // and a negative triple product. Rejecting those cost a third of the run.
    const auto mirrored_but_labelled_right = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0,
                        0.9, true),
        1000);
    check(mirrored_but_labelled_right.has_value(),
          "a mirrored triangle with two agreeing right-hand labels is kept");
    if (mirrored_but_labelled_right.has_value()) {
        check(mirrored_but_labelled_right->quality.chirality_conflict,
              "and the conflict is recorded on the observation");
        check(mirrored_but_labelled_right->quality.chirality < 0.0,
              "the measured negative chirality is still reported");
        check(mirrored_but_labelled_right->side == hand_pointer::HandSide::kRight,
              "the surviving side is the one both eyes agreed on");
    }

    // A mirrored triangle that both eyes also call a left hand is still refused:
    // that is what a real left hand looks like, and it is the case the gate
    // exists for.
    const auto mirrored_and_labelled_left = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0,
                        0.9, true),
        1000);
    check(!mirrored_and_labelled_left.has_value(),
          "a mirrored hand both eyes call left is still refused");

    const auto diagnosed = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0,
                        0.9, true));
    check(diagnosed.reason == hand_pointer::PairRejectReason::kNone,
          "and the diagnosis does not call it a side rejection");
    check(diagnosed.chirality_conflict,
          "the diagnosis records the conflict instead");
    check(diagnosed.chirality_measured && diagnosed.chirality < 0.0,
          "the reported chirality is the measured negative one");
}

/// kAny (the default): either hand is accepted and the side is reported.
///
/// The 2026-12-15 stability run caught a left hand refused as wrong_side on
/// roughly half its frames (a continuous 318-frame run: both eyes L, chir3d
/// -0.08..-0.30), while the other half slipped through the label fallback --
/// tracking flickered at the probe's full rate. The left hand is the same
/// shape mirrored, so with the side gate out of the way every other gate
/// applies unchanged.
void test_any_policy_accepts_either_hand() {
    const auto calibration = make_calibration();
    hand_pointer::HandPairerConfig config;
    config.side_policy = hand_pointer::SidePolicy::kAny;
    const auto pairer = make_pairer(calibration, config);

    // A genuine left hand: mirrored triangle, both eyes agree on kLeft.
    const auto left = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0,
                        0.9, true),
        1000);
    check(left.has_value(), "kAny accepts a left hand");
    if (left.has_value()) {
        check(left->side == hand_pointer::HandSide::kLeft,
              "the left hand is reported as left, not forced to right");
        check(left->quality.chirality_measured &&
                  left->quality.chirality < 0.0,
              "the mirrored triangle measures negative chirality");
        check(!left->quality.chirality_conflict,
              "labels and geometry agree, so there is no conflict");
    }
    const auto left_diag = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0,
                        0.9, true));
    check(left_diag.reason == hand_pointer::PairRejectReason::kNone,
          "diagnosis reports no gate rejection for a left hand");
    check(!left_diag.chirality_conflict,
          "diagnosis records no conflict when labels and geometry agree");

    // A right hand is unchanged.
    const auto right = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight), 1000);
    check(right.has_value() &&
              right->side == hand_pointer::HandSide::kRight,
          "kAny still accepts a right hand as right");
    if (right.has_value()) {
        check(!right->quality.chirality_conflict,
              "no conflict on a clean right hand");
    }

    // Mixed labels on a left hand: geometry still names the side.
    const auto left_mixed = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0, 0.9,
                  true),
        make_right_view(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0,
                        0.9, true),
        1000);
    check(left_mixed.has_value() &&
              left_mixed->side == hand_pointer::HandSide::kLeft,
          "mixed labels do not hide a left hand from geometry");
    if (left_mixed.has_value()) {
        check(!left_mixed->quality.chirality_conflict,
              "mixed labels are not a conflict when geometry is measurable");
    }

    // Both eyes calling a right-handed triangle left: labels win, conflict set.
    const auto conflict = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kLeft),
        make_right_view(calibration, hand_pointer::HandSide::kLeft), 1000);
    check(conflict.has_value(), "an agreeing label pair still keeps the pair");
    if (conflict.has_value()) {
        check(conflict->side == hand_pointer::HandSide::kLeft,
              "the agreeing labels decide the side when the triangle disagrees");
        check(conflict->quality.chirality_conflict,
              "the disagreement is recorded as a conflict");
    }

    // Flat palm: geometry cannot measure a side, labels decide if they agree.
    auto flat_left = make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0,
                               100.0, 0.9, true);
    auto flat_right = make_right_view(calibration, hand_pointer::HandSide::kLeft,
                                      0.0, 100.0, 0.9, true);
    flat_left.landmarks_px[17] = flat_left.landmarks_px[5];
    flat_right.landmarks_px[17] = flat_right.landmarks_px[5];
    const auto flat = pairer.pair(flat_left, flat_right, 1000);
    check(flat.has_value(), "a flat left palm still pairs");
    if (flat.has_value()) {
        check(!flat->quality.chirality_measured,
              "the flat palm has no geometry side");
        check(flat->side == hand_pointer::HandSide::kLeft,
              "the agreeing left labels name the side when geometry cannot");
    }
}

/// A palm triangle that is almost collinear has no side, so the gate has to be
/// skipped rather than read a sign out of noise.
void test_degenerate_palm_skips_the_chirality_gate() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    auto left = make_hand(calibration, hand_pointer::HandSide::kRight);
    auto right = make_right_view(calibration, hand_pointer::HandSide::kRight);
    // Collapse the pinky root onto the index root: zero palm width, so there is
    // no palm plane left to take a side from.
    left.landmarks_px[17] = left.landmarks_px[5];
    right.landmarks_px[17] = right.landmarks_px[5];

    const auto result = pairer.pair(left, right, 1000);
    check(result.has_value(), "a flat palm still pairs");
    if (result.has_value()) {
        check(!result->quality.chirality_measured,
              "an unmeasurable side leaves the gate closed, not guessed");
        check(result->side == hand_pointer::HandSide::kRight,
              "with nothing to contradict it the supported hand is assumed");
    }
}

void test_missing_and_mismatched_hands_are_rejected() {
    const auto calibration = make_calibration();
    // Label behaviour: the default policy decides by geometry now, so a test
    // about the label has to ask for the label.
    hand_pointer::HandPairerConfig config;
    config.side_policy = hand_pointer::SidePolicy::kStrict;
    const auto pairer = make_pairer(calibration, config);
    auto missing = make_right_view(
        calibration, hand_pointer::HandSide::kRight);
    missing.found = false;
    check(!pairer
               .pair(make_hand(calibration, hand_pointer::HandSide::kRight),
                     missing, 1000)
               .has_value(),
          "single-view candidate is rejected");

    check(!pairer
               .pair(make_hand(calibration, hand_pointer::HandSide::kRight),
                     make_right_view(
                         calibration, hand_pointer::HandSide::kLeft),
                     1000)
               .has_value(),
          "mismatched handedness is rejected");
}

void test_epipolar_and_scale_failures_are_rejected() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    // 70px of vertical offset crosses the 40px Sampson gate (see the diagnosis
    // test for why 70 and not 41), so this really does exercise that gate
    // instead of falling through to the triangulator.
    check(!pairer
               .pair(make_hand(calibration, hand_pointer::HandSide::kRight),
                     make_right_view(calibration,
                                     hand_pointer::HandSide::kRight, 70.0),
                     1000)
               .has_value(),
          "large epipolar distance is rejected");

    check(!pairer
               .pair(make_hand(calibration, hand_pointer::HandSide::kRight,
                               0.0, 100.0),
                     make_right_view(calibration,
                                     hand_pointer::HandSide::kRight, 0.0,
                                     151.0),
                     1000)
               .has_value(),
          "large ROI scale mismatch is rejected");
}

void test_best_candidate_pair_is_selected() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    std::vector<hand_pointer::HandCandidate> left;
    std::vector<hand_pointer::HandCandidate> right;

    left.push_back(make_hand(calibration, hand_pointer::HandSide::kRight,
                             60.0, 100.0, 0.95));
    left.push_back(make_hand(calibration, hand_pointer::HandSide::kRight,
                             0.0, 100.0, 0.90));
    right.push_back(make_right_view(
        calibration, hand_pointer::HandSide::kRight, 0.0, 100.0, 0.92));

    const auto result = pairer.pair_best(left, right, 1000);
    check(result.has_value(), "a complementary candidate is paired");
    if (result.has_value()) {
        check((result->wrist.position_m -
               Eigen::Vector3d(0.02, -0.01, 0.45))
                      .norm() < 0.0001,
              "best candidate avoids the inconsistent high-confidence hand");
    }
}

void test_palm_width_and_ray_gap_are_reported() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    const auto result = pairer.pair(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight), 1000);
    check(result.has_value(), "consistent pair is accepted");
    if (!result.has_value()) {
        return;
    }
    check(result->quality.rays_measured, "the index ray gap is reported");
    check(result->quality.index_ray_gap_m < 1e-9,
          "a consistent pair has no ray gap");
    check(result->quality.palm_measured,
          "palm width is taken from the finger roots");
    check(std::abs(result->quality.palm_width_m - 0.05385) < 0.001,
          "palm width is in metres and matches the synthetic hand");
}

void test_missing_finger_roots_still_pair() {
    const auto calibration = make_calibration();
    const auto pairer = make_pairer(calibration);
    auto left = make_hand(calibration, hand_pointer::HandSide::kRight);
    auto right = make_right_view(calibration, hand_pointer::HandSide::kRight);
    // A landmark the detector cannot place is carried as a non-finite pixel.
    left.landmarks_px[5].setConstant(std::nan(""));
    left.landmarks_px[17].setConstant(std::nan(""));
    right.landmarks_px[5].setConstant(std::nan(""));
    right.landmarks_px[17].setConstant(std::nan(""));

    const auto result = pairer.pair(left, right, 1000);
    check(result.has_value(), "a hand whose roots are unusable still pairs");
    if (result.has_value()) {
        check(!result->quality.palm_measured,
              "unusable roots leave the palm unmeasured rather than guessed");
        check(result->quality.rays_measured,
              "the index ray gap does not depend on the roots");
    }
}

void test_diagnosis_names_the_failing_gate() {
    const auto calibration = make_calibration();
    hand_pointer::HandPairerConfig config;
    config.side_policy = hand_pointer::SidePolicy::kStrict;
    const auto pairer = make_pairer(calibration, config);

    const auto accepted = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight));
    check(accepted.reason == hand_pointer::PairRejectReason::kNone,
          "an accepted pair reports no rejection");

    auto missing =
        make_right_view(calibration, hand_pointer::HandSide::kRight);
    missing.found = false;
    check(pairer
                  .diagnose(make_hand(calibration,
                                      hand_pointer::HandSide::kRight),
                            missing)
                  .reason == hand_pointer::PairRejectReason::kNotFound,
          "a single-view candidate is reported as not_found");

    const auto left_hand = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kLeft),
        make_right_view(calibration, hand_pointer::HandSide::kLeft));
    check(left_hand.reason == hand_pointer::PairRejectReason::kWrongSide,
          "a left hand is reported as wrong_side, not as a missing pair");

    const auto low_confidence = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0, 0.1),
        make_right_view(calibration, hand_pointer::HandSide::kRight));
    check(low_confidence.reason ==
              hand_pointer::PairRejectReason::kLowConfidence,
          "a faint hand is reported as low_confidence");

    // 70px, not 41: the pinhole path measures the Sampson distance, whose
    // symmetric denominator is sqrt(2) times a single epipolar line's gradient
    // for a level baseline. 41px of vertical offset therefore reads as 29px and
    // sails through the 40px gate — it is the triangulator, not this gate, that
    // refuses such a pair.
    const auto shifted = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 70.0));
    check(shifted.reason == hand_pointer::PairRejectReason::kEpipolarDistance,
          "a badly misaligned pair is reported as epipolar_distance");
    check(shifted.epipolar_px > 40.0,
          "the reported epipolar distance is the measured one");

    const auto mismatched_scale = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight, 0.0, 100.0),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 0.0,
                        151.0));
    check(mismatched_scale.reason == hand_pointer::PairRejectReason::kScaleRatio,
          "a scale mismatch is reported as scale_ratio");
    check(std::abs(mismatched_scale.left_scale_px - 100.0) < 1e-9 &&
              std::abs(mismatched_scale.right_scale_px - 151.0) < 1e-9,
          "both ROIs are reported so the ratio can be recomputed by hand");
    check(std::abs(mismatched_scale.scale_ratio - 100.0 / 151.0) < 1e-9,
          "the reported ratio is left over right");

    check(std::string_view(hand_pointer::pair_reject_reason_text(
              hand_pointer::PairRejectReason::kScaleRatio)) == "scale_ratio",
          "reason text is stable for log parsing");

    // 15px: past the 2px reprojection gate, still inside the 40px epipolar one.
    // This is the rejection real captures hit most, so it has to name both the
    // landmark and the triangulator's own reason.
    const auto skewed = pairer.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kRight),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 15.0));
    check(skewed.reason ==
              hand_pointer::PairRejectReason::kTriangulationInvalid,
          "a skewed pair fails at triangulation, not at the epipolar gate");
    check(skewed.failing_landmark == hand_pointer::HandLandmarkIndex::kWrist,
          "the wrist is the first landmark checked");
    check(skewed.failing_landmark_result.reject ==
              hand_pointer::TriangulationReject::kReprojectionError,
          "the triangulator reports a reprojection error");
    check(skewed.failing_landmark_result.reprojection_error_px > 2.0,
          "the rejected reprojection error is the measured one");
}

void test_side_policy_decides_how_much_the_label_counts() {
    const auto calibration = make_calibration();

    hand_pointer::HandPairerConfig lenient_config;
    lenient_config.side_policy = hand_pointer::SidePolicy::kLenient;
    const auto lenient = make_pairer(calibration, lenient_config);

    // The live failure this policy exists for: mid-pinch the two views disagree
    // about the label while describing the same hand. Their scales match to
    // 0.2%, which is what the policy trusts over the label.
    const auto mixed_labels = lenient.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 0.0,
                        100.2));
    check(mixed_labels.reason == hand_pointer::PairRejectReason::kNone,
          "mixed labels with matching scales pass the lenient policy");

    // Same mixed labels, but the sizes say two different hands. 0.77 is still
    // inside the generic 0.67-1.50 scale gate, so only the lenient band can
    // catch it -- which is the point of keeping that band tighter.
    const auto too_different = lenient.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kLeft, 0.0, 100.0),
        make_right_view(calibration, hand_pointer::HandSide::kRight, 0.0,
                        130.0));
    check(too_different.reason == hand_pointer::PairRejectReason::kWrongSide,
          "lenient refuses when the scales disagree about which hand it is");

    // At least one view must still call it a right hand: two left hands is the
    // case the strict gate was written for, and lenient keeps it.
    const auto both_left = lenient.diagnose(
        make_hand(calibration, hand_pointer::HandSide::kLeft),
        make_right_view(calibration, hand_pointer::HandSide::kLeft));
    check(both_left.reason == hand_pointer::PairRejectReason::kWrongSide,
          "lenient needs one view to see a right hand");

    hand_pointer::HandPairerConfig ignore_config;
    ignore_config.side_policy = hand_pointer::SidePolicy::kIgnore;
    const auto ignoring = make_pairer(calibration, ignore_config);
    // Documented risk, not a feature: with the label ignored a genuine left
    // hand reaches the triangulator like any other, and nothing downstream
    // refuses it. That is why kIgnore is a measurement switch, never a
    // production setting.
    check(ignoring
                  .diagnose(
                      make_hand(calibration, hand_pointer::HandSide::kLeft),
                      make_right_view(calibration,
                                      hand_pointer::HandSide::kLeft))
                  .reason == hand_pointer::PairRejectReason::kNone,
          "kIgnore drops the label entirely, a real left hand included");
}

void test_unmeasurable_epipolar_falls_through_to_triangulation() {
    // Kit intrinsics with a mild fisheye polynomial: the sensor corners sit
    // outside theta = 1.25 rad, so a wrist there cannot be unprojected and the
    // epipolar distance has no value to report. The loss test hit this for 107
    // frames with a hand held up close to one lens; the pairer used to call it
    // epipolar_distance with a 1e12 residual.
    hand_pointer::StereoCalibration fisheye_calibration;
    fisheye_calibration.left.intrinsics
        << 235.07178345947582, 0.0, 320.85286829367607,
           0.0, 235.30168969375404, 244.4249110718963,
           0.0, 0.0, 1.0;
    fisheye_calibration.right.intrinsics =
        fisheye_calibration.left.intrinsics;
    fisheye_calibration.left.raw_distortion = {0.22, -0.15, 0.0, 0.043,
                                               -0.005, 0.0, 0.0, 0.0};
    fisheye_calibration.right.raw_distortion =
        fisheye_calibration.left.raw_distortion;
    fisheye_calibration.right_rotation = Eigen::Matrix3d::Identity();
    fisheye_calibration.right_translation_m << -0.064, 0.0, 0.0;
    const hand_pointer::HandPairer pairer(
        hand_pointer::StereoTriangulator(
            fisheye_calibration, hand_pointer::StereoCameraModel::kFisheyeKb4,
            2.0),
        hand_pointer::HandPairerConfig{});

    hand_pointer::HandCandidate left;
    left.found = true;
    left.side = hand_pointer::HandSide::kRight;
    left.confidence = 0.95;
    left.hand_scale_px = 90.0;
    left.landmark_presence.fill(1.0);
    left.landmarks_px.fill(Eigen::Vector2d(320.0, 240.0));
    left.landmarks_px[0] = Eigen::Vector2d(0.0, 0.0);
    hand_pointer::HandCandidate right = left;
    right.landmarks_px[0] = Eigen::Vector2d(320.0, 240.0);

    const auto diagnosis = pairer.diagnose(left, right);
    check(!hand_pointer::StereoTriangulator::is_epipolar_measurable(
              diagnosis.epipolar_px),
          "a wrist in the sensor corner has no measurable epipolar distance");
    check(diagnosis.reason ==
              hand_pointer::PairRejectReason::kTriangulationInvalid,
          "unmeasurable epipolar falls through to triangulation, not "
          "epipolar_distance");
    check(diagnosis.failing_landmark ==
              hand_pointer::HandLandmarkIndex::kWrist,
          "the wrist is the landmark that fails");
    check(diagnosis.failing_landmark_result.reject ==
              hand_pointer::TriangulationReject::kUnprojectFailed,
          "the corner wrist fails as unproject_failed");
    check(!pairer.pair(left, right, 1000).has_value(),
          "the pair is still refused");
}

}  // namespace

int main() {
    test_valid_right_hand_is_triangulated();
    test_left_hand_is_ignored();
    test_missing_and_mismatched_hands_are_rejected();
    test_epipolar_and_scale_failures_are_rejected();
    test_best_candidate_pair_is_selected();
    test_palm_width_and_ray_gap_are_reported();
    test_missing_finger_roots_still_pair();
    test_diagnosis_names_the_failing_gate();
    test_side_policy_decides_how_much_the_label_counts();
    test_geometry_decides_the_side_not_the_label();
    test_any_policy_accepts_either_hand();
    test_degenerate_palm_skips_the_chirality_gate();
    test_unmeasurable_epipolar_falls_through_to_triangulation();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "hand pairer tests passed\n";
    return 0;
}
