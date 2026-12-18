// A rectangular corner lattice cannot tell an indexing from a symmetry of the
// board: the point reflection about its centre, and a mirror of either axis,
// all describe the same set of 3D points and reproject identically. Inside one
// eye that is harmless. Across the two eyes it is not, because a placement where
// only one eye took the other numbering reports a relative rotation that
// contradicts every other placement, and averaging it produces a nonsense
// extrinsic.
//
// The mirror cases are the ones that look impossible: a mirror is not a rigid
// motion, so a mirrored indexing ought to reproject badly. It does not, because
// the board is planar — on the plane a mirror agrees with a half turn about the
// in-plane axis, which is a pose the fitter can produce, and it comes back with
// a residual of a few tenths of a pixel.
//
// These tests build placements from a known extrinsic, hand one of them a
// symmetry the way a fit would, and check that the reading is put back. The
// symmetry is not an identity here: the board frame has its origin on a corner,
// so the pose shifts as well as turns, and an implementation that turns without
// shifting looks fine on the rotation and fails on the baseline.

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

#include <Eigen/Geometry>

#include "hand_pointer/board_indexing.h"
#include "hand_pointer/checkerboard.h"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL %s\n", what);
        ++g_failures;
    }
}

void check_near(double actual, double expected, double tolerance, const char* what) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::printf("FAIL %s: %.6f vs %.6f (tolerance %.6f)\n", what, actual,
                    expected, tolerance);
        ++g_failures;
    }
}

hand_pointer::CheckerboardSpec board_spec() {
    hand_pointer::CheckerboardSpec spec;
    spec.columns = 9;
    spec.rows = 6;
    spec.square_m = 0.025;
    return spec;
}

// Placements a real session produces: the same rig, the board somewhere else.
struct Placement {
    Eigen::Matrix3d left_rotation;
    Eigen::Vector3d left_translation_m;
};

Placement placement_at(double yaw_deg, double pitch_deg, double distance_m) {
    Placement placement;
    placement.left_rotation =
        (Eigen::AngleAxisd(yaw_deg / 180.0 * M_PI, Eigen::Vector3d::UnitY()) *
         Eigen::AngleAxisd(pitch_deg / 180.0 * M_PI, Eigen::Vector3d::UnitX()))
            .toRotationMatrix();
    placement.left_translation_m = Eigen::Vector3d(0.02, -0.01, distance_m);
    return placement;
}

// One symmetry of the rectangle, as a rotation of the board frame plus the point
// it is taken about: the centre for the point reflection, the centre line for a
// mirror.
struct Symmetry {
    Eigen::Matrix3d rotation;
    Eigen::Vector3d about_m;
};

Symmetry half_turn_symmetry(const hand_pointer::CheckerboardSpec& spec) {
    Symmetry symmetry;
    symmetry.rotation =
        (Eigen::Matrix3d() << -1.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 1.0).finished();
    symmetry.about_m = Eigen::Vector3d(0.5 * (spec.columns - 1) * spec.square_m,
                                       0.5 * (spec.rows - 1) * spec.square_m, 0.0);
    return symmetry;
}

Symmetry column_mirror_symmetry(const hand_pointer::CheckerboardSpec& spec) {
    Symmetry symmetry;
    symmetry.rotation =
        (Eigen::Matrix3d() << -1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, -1.0).finished();
    symmetry.about_m =
        Eigen::Vector3d(0.5 * (spec.columns - 1) * spec.square_m, 0.0, 0.0);
    return symmetry;
}

Symmetry row_mirror_symmetry(const hand_pointer::CheckerboardSpec& spec) {
    Symmetry symmetry;
    symmetry.rotation =
        (Eigen::Matrix3d() << 1.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, -1.0).finished();
    symmetry.about_m =
        Eigen::Vector3d(0.0, 0.5 * (spec.rows - 1) * spec.square_m, 0.0);
    return symmetry;
}

// The rig, as the delivered calibration gets it wrong: about 50 deg of outward
// cant and a 118 mm baseline, not 179 deg.
Eigen::Matrix3d rig_rotation() {
    return Eigen::AngleAxisd(50.0 / 180.0 * M_PI,
                             Eigen::Vector3d(0.02, -0.91, -0.42).normalized())
        .toRotationMatrix();
}

Eigen::Vector3d rig_translation_m() {
    return Eigen::Vector3d(-0.1077, 0.0187, -0.0453);
}

// What a fit hands back when it took the relabelled numbering: the true pose
// composed with the symmetry, which moves the board origin off the corner it
// was on.
void relabel(Eigen::Matrix3d* rotation, Eigen::Vector3d* translation_m,
             const Symmetry& symmetry) {
    const Eigen::Matrix3d relabelled = *rotation * symmetry.rotation;
    *translation_m = *translation_m - 2.0 * relabelled * symmetry.about_m;
    *rotation = relabelled;
}

Eigen::Matrix3d right_pose_rotation(const Placement& placement) {
    return rig_rotation() * placement.left_rotation;
}

Eigen::Vector3d right_pose_translation(const Placement& placement) {
    return rig_rotation() * placement.left_translation_m + rig_translation_m();
}

void test_clean_placement_reads_back() {
    const auto spec = board_spec();
    const Placement placement = placement_at(0.0, 0.0, 0.40);

    const auto readings = hand_pointer::read_board_placement(
        placement.left_rotation, placement.left_translation_m,
        right_pose_rotation(placement), right_pose_translation(placement), spec);

    check_near((readings[0].rotation - rig_rotation()).norm(), 0.0, 1e-9,
               "clean placement rotation");
    check_near((readings[0].translation_m - rig_translation_m()).norm() * 1000.0, 0.0,
               1e-6, "clean placement translation mm");
}

// Every symmetry must be undone by its own reading, and by nothing else: an
// implementation that puts all three back with the same formula would pass a
// single case and fail here.
void test_each_symmetry_reads_back() {
    const auto spec = board_spec();
    const Symmetry symmetries[3] = {half_turn_symmetry(spec),
                                    column_mirror_symmetry(spec),
                                    row_mirror_symmetry(spec)};
    static const char* const kName[3] = {"point reflection", "column mirror",
                                         "row mirror"};
    const Placement placements[3] = {placement_at(-32.0, 6.0, 0.42),
                                     placement_at(30.0, -4.0, 0.38),
                                     placement_at(4.0, 18.0, 0.31)};

    for (int which = 0; which < 3; ++which) {
        const Placement& placement = placements[which];
        Eigen::Matrix3d left_rotation = placement.left_rotation;
        Eigen::Vector3d left_translation = placement.left_translation_m;
        Eigen::Matrix3d right_rotation = right_pose_rotation(placement);
        Eigen::Vector3d right_translation = right_pose_translation(placement);
        // The relabelling can be taken on either eye; the relative pose sees the
        // same thing either way, so alternate to cover both spellings.
        if (which % 2 == 0) {
            relabel(&right_rotation, &right_translation, symmetries[which]);
        } else {
            relabel(&left_rotation, &left_translation, symmetries[which]);
        }

        const auto readings = hand_pointer::read_board_placement(
            left_rotation, left_translation, right_rotation, right_translation, spec);

        const double as_fitted_deg =
            Eigen::AngleAxisd(readings[0].rotation).angle() * 180.0 / M_PI;
        check(as_fitted_deg > 20.0, "a relabelled placement cannot pass as fitted");

        std::printf("  %-16s as fitted %6.2f deg,", kName[which], as_fitted_deg);
        for (int reading = 1; reading < hand_pointer::kBoardReadings; ++reading) {
            const double restored_deg =
                Eigen::AngleAxisd(readings[reading].rotation).angle() * 180.0 / M_PI;
            const double restored_mm =
                (readings[reading].translation_m - rig_translation_m()).norm() * 1000.0;
            std::printf(" %d:%6.2f/%.1fmm", reading, restored_deg, restored_mm);
        }
        std::printf("\n");

        // Reading 1 is the point reflection, 2 the column mirror, 3 the row one.
        const int expected = which + 1;
        check_near((readings[expected].rotation - rig_rotation()).norm(), 0.0, 1e-9,
                   "relabelled rotation restored");
        check_near(
            (readings[expected].translation_m - rig_translation_m()).norm() * 1000.0,
            0.0, 1e-6, "relabelled translation restored");
        for (int reading = 1; reading < hand_pointer::kBoardReadings; ++reading) {
            if (reading == expected) {
                continue;
            }
            check((readings[reading].rotation - rig_rotation()).norm() > 0.05,
                  "the other readings must not also restore it");
        }
    }
}

void test_choose_ignores_one_mirrored_placement() {
    const auto spec = board_spec();
    const std::array<Placement, 4> placements = {
        placement_at(0.0, 0.0, 0.40), placement_at(-38.0, 0.0, 0.40),
        placement_at(30.0, 5.0, 0.41), placement_at(34.0, 0.0, 0.39)};

    const Symmetry symmetries[3] = {half_turn_symmetry(spec),
                                    column_mirror_symmetry(spec),
                                    row_mirror_symmetry(spec)};
    // Rotate through the symmetries so the test is not tuned to whichever one
    // the real captures happened to hit first.
    for (int which = 0; which < 3; ++which) {
        std::vector<
            std::array<hand_pointer::BoardReading, hand_pointer::kBoardReadings>>
            readings;
        for (std::size_t index = 0; index < placements.size(); ++index) {
            Eigen::Matrix3d right_rotation = right_pose_rotation(placements[index]);
            Eigen::Vector3d right_translation = right_pose_translation(placements[index]);
            if (index == 3) {
                relabel(&right_rotation, &right_translation, symmetries[which]);
            }
            readings.push_back(hand_pointer::read_board_placement(
                placements[index].left_rotation, placements[index].left_translation_m,
                right_rotation, right_translation, spec));
        }

        hand_pointer::BoardScatter spread;
        const std::vector<int> picks =
            hand_pointer::choose_board_readings(readings, &spread);

        check(picks.size() == 4, "one pick per placement");
        for (std::size_t index = 0; index < 3; ++index) {
            check(picks[index] == 0, "an honest placement keeps its own reading");
        }
        check(picks[3] == which + 1, "the relabelled placement is restored");
        check_near(spread.rotation_deg, 0.0, 1e-3, "spread after restoring the label");
        check_near(spread.translation_mm, 0.0, 1e-3,
                   "translation spread after restoring");
    }
}

void test_choose_does_not_depend_on_order() {
    const auto spec = board_spec();
    std::array<Placement, 3> placements = {placement_at(0.0, 0.0, 0.40),
                                           placement_at(-40.0, 0.0, 0.40),
                                           placement_at(26.0, 3.0, 0.42)};

    std::vector<std::array<hand_pointer::BoardReading, hand_pointer::kBoardReadings>>
        forward;
    for (std::size_t index = 0; index < placements.size(); ++index) {
        Eigen::Matrix3d right_rotation = right_pose_rotation(placements[index]);
        Eigen::Vector3d right_translation = right_pose_translation(placements[index]);
        if (index == 1) {
            relabel(&right_rotation, &right_translation, column_mirror_symmetry(spec));
        }
        forward.push_back(hand_pointer::read_board_placement(
            placements[index].left_rotation, placements[index].left_translation_m,
            right_rotation, right_translation, spec));
    }
    std::vector<std::array<hand_pointer::BoardReading, hand_pointer::kBoardReadings>>
        backward(forward.rbegin(), forward.rend());

    hand_pointer::BoardScatter forward_spread;
    hand_pointer::BoardScatter backward_spread;
    const std::vector<int> forward_picks =
        hand_pointer::choose_board_readings(forward, &forward_spread);
    const std::vector<int> backward_picks =
        hand_pointer::choose_board_readings(backward, &backward_spread);

    // The restored pose of a placement must not depend on where it sat in the
    // list, which is the whole point of comparing all combinations at once.
    for (std::size_t index = 0; index < forward.size(); ++index) {
        const auto& from_forward =
            forward[index][static_cast<std::size_t>(forward_picks[index])];
        const auto& from_backward =
            backward[forward.size() - 1 - index]
                    [static_cast<std::size_t>(backward_picks[forward.size() - 1 - index])];
        check_near((from_forward.rotation - from_backward.rotation).norm(), 0.0, 1e-9,
                   "rotation independent of listing order");
        check_near((from_forward.translation_m - from_backward.translation_m).norm(),
                   0.0, 1e-9, "translation independent of listing order");
    }
    check_near(forward_spread.rotation_deg, backward_spread.rotation_deg, 1e-9,
               "spread independent of listing order");
}

void test_resolve_drops_a_placement_that_never_joins() {
    const auto spec = board_spec();
    const std::array<Placement, 5> placements = {
        placement_at(0.0, 0.0, 0.40), placement_at(-38.0, 0.0, 0.40),
        placement_at(30.0, 4.0, 0.41), placement_at(34.0, 0.0, 0.39),
        // A capture whose fit went wrong in a way no reading of the board can
        // undo — a lattice numbered along a diagonal does this.
        placement_at(6.0, -26.0, 0.40)};

    std::vector<std::array<hand_pointer::BoardReading, hand_pointer::kBoardReadings>>
        readings;
    for (std::size_t index = 0; index < placements.size(); ++index) {
        Eigen::Matrix3d right_rotation = right_pose_rotation(placements[index]);
        Eigen::Vector3d right_translation = right_pose_translation(placements[index]);
        if (index == 4) {
            right_rotation = right_rotation *
                             Eigen::AngleAxisd(0.6, Eigen::Vector3d::UnitX())
                                 .toRotationMatrix();
            right_translation += Eigen::Vector3d(0.03, -0.02, 0.01);
        }
        readings.push_back(hand_pointer::read_board_placement(
            placements[index].left_rotation, placements[index].left_translation_m,
            right_rotation, right_translation, spec));
    }

    const hand_pointer::BoardResolution resolution =
        hand_pointer::resolve_board_readings(readings);

    check(resolution.kept.size() == 4, "the bad placement is dropped");
    check(resolution.picks[4] < 0, "the dropped placement gets no reading");
    for (std::size_t index = 0; index < 4; ++index) {
        check(resolution.kept[index] == static_cast<int>(index),
              "the honest placements are kept");
        const hand_pointer::BoardReading& reading =
            readings[index][static_cast<std::size_t>(resolution.picks[index])];
        check_near((reading.rotation - rig_rotation()).norm(), 0.0, 1e-9,
                   "kept rotation is the truth");
    }
    check_near(resolution.spread.rotation_deg, 0.0, 1e-3,
               "spread over the kept placements");
}

}  // namespace

int main() {
    test_clean_placement_reads_back();
    test_each_symmetry_reads_back();
    test_choose_ignores_one_mirrored_placement();
    test_choose_does_not_depend_on_order();
    test_resolve_drops_a_placement_that_never_joins();

    if (g_failures == 0) {
        std::printf("board indexing: all checks passed\n");
        return 0;
    }
    std::printf("board indexing: %d check(s) failed\n", g_failures);
    return 1;
}
