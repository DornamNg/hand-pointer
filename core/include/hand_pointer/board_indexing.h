// The half-turn ambiguity of a rectangular corner lattice, and how to settle it
// across several placements.
//
// A board of inner corners turns onto itself under a half turn about its
// centre: corner (i,j) lands on (columns-1-i, rows-1-j), which is another corner
// of the same board. Two indexings therefore describe the same set of 3D points
// and reproject identically, so a pose fitted inside a single eye cannot tell
// them apart. While both eyes pick the same indexing the ambiguity cancels in
// R_right * R_left^T and costs nothing. It stops being harmless the moment one
// eye picks the other: that placement then reports a relative rotation turned by
// half a turn and contradicts every other placement.
//
// The board is the flexible thing, the rig is not, so the indexing that keeps
// all the placements together is the physical one. This header holds that
// reasoning so the tool and its test share one implementation.
//
// The board frame has its origin on corner (0,0), not on the centre, so the half
// turn is not a rotation about the board origin: it maps a point p to
// centre*2 - p, which a pose absorbs as a rotation *and* a shift. Getting the
// shift wrong leaves the rotation clean and the baseline wrong.
//
// The same reasoning covers a mirror of one axis, which is what a detector
// produces when it grows its lattice the other way round: corner (i,j) lands on
// (columns-1-i, j) or (i, rows-1-j). A mirror is not a rigid motion, but the
// board is planar, so on the plane it agrees with a half turn about the in-plane
// axis, and that is a pose the fitter can produce — which is why a mirrored
// indexing still reprojects to a few tenths of a pixel and cannot be spotted
// from one eye's residual. There are exactly four such readings, one per
// symmetry of the rectangle.

#ifndef HAND_POINTER_BOARD_INDEXING_H
#define HAND_POINTER_BOARD_INDEXING_H

#include <array>
#include <vector>

#include <Eigen/Core>

#include "hand_pointer/checkerboard.h"

namespace hand_pointer {

// One way to read a placement: the board pose each eye must have seen, and the
// right-from-left transform that follows.
struct BoardReading {
    Eigen::Matrix3d left_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d left_translation_m = Eigen::Vector3d::Zero();
    Eigen::Matrix3d right_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d right_translation_m = Eigen::Vector3d::Zero();
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
};

// 0 as the fits came out, 1 the indexing was turned half a turn, 2 its columns
// were mirrored, 3 its rows were. A mirror applied to both eyes is invisible in
// a relative pose, so it is the same as 0, and for the same reason the pair (z
// turn on the left, z turn on the right) is one reading rather than two.
constexpr int kBoardReadings = 4;

std::array<BoardReading, kBoardReadings> read_board_placement(
    const Eigen::Matrix3d& left_rotation,
    const Eigen::Vector3d& left_translation_m,
    const Eigen::Matrix3d& right_rotation,
    const Eigen::Vector3d& right_translation_m,
    const CheckerboardSpec& spec);

// How far a set of chosen readings scatters around its own mean. A rigid rig
// puts every placement on one extrinsic, so the smallest scatter names the
// indexing.
struct BoardScatter {
    double rotation_deg = 0.0;
    double translation_mm = 0.0;
};

BoardScatter scatter_board_readings(const std::vector<BoardReading>& chosen);

// One pick per placement, chosen to make the placements agree with each other.
// Every combination is tried, so the result does not depend on the order the
// placements are listed in.
std::vector<int> choose_board_readings(
    const std::vector<std::array<BoardReading, kBoardReadings>>& readings,
    BoardScatter* spread);

// The mean of a set of readings, which is the extrinsic they vote for.
BoardReading mean_board_reading(const std::vector<BoardReading>& chosen);

// The outcome of settling a whole session: which reading each placement took,
// which placements were kept, and how tightly the kept ones agree.
struct BoardResolution {
    std::vector<int> picks;   // per input placement, -1 when rejected
    std::vector<int> kept;    // indices that survived
    BoardScatter spread;
};

// Choosing readings assumes every placement belongs to the same rig. One bad
// capture — a lattice read the wrong way round, a board that drifted out of the
// common field — breaks that assumption, and the smallest-spread combination
// then satisfies it by turning the *good* placements over instead, producing a
// confident nonsense answer. So the consensus is found stepwise instead: settle
// the readings, drop whichever placement disagrees most with the result, and
// repeat while the worst disagreement stays above max_deviation_deg. A rig of
// two placements cannot be cross-checked, so the search never drops below
// min_kept.
BoardResolution resolve_board_readings(
    const std::vector<std::array<BoardReading, kBoardReadings>>& readings,
    double max_deviation_deg = 3.0, int min_kept = 3);

}  // namespace hand_pointer

#endif  // HAND_POINTER_BOARD_INDEXING_H
