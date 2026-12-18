#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include "hand_pointer/cv10_fisheye_kb4.h"

namespace hand_pointer {

// A non-owning 8-bit grayscale view. The CV10 planes are already Y8, so the
// detector works on raw sensor bytes and never converts to colour.
struct GrayView {
    const std::uint8_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;

    bool is_valid() const {
        return pixels != nullptr && width > 8 && height > 8 &&
               stride >= width;
    }
};

// Inner-corner grid of a checkerboard: `columns` corners along the board +X
// edge, `rows` along +Y. Board points are (column * square, row * square, 0) in
// metres, i.e. the board frame has +Z pointing out of the printed side.
//
// Note that only the spacing matters for the reprojection error: an unknown
// offset between the detected lattice and the printed board is a translation
// inside the board plane, which the pose solve absorbs. square_m only affects
// the metric scale of the returned pose, not the fit.
struct CheckerboardSpec {
    int columns = 9;
    int rows = 6;
    double square_m = 0.025;

    bool is_valid() const {
        return columns >= 2 && rows >= 2 && square_m > 0.0;
    }
    int corner_count() const { return columns * rows; }
    Eigen::Vector3d board_point(int column, int row) const {
        return Eigen::Vector3d(column * square_m, row * square_m, 0.0);
    }
};

struct DetectedCorner {
    Eigen::Vector2d pixel = Eigen::Vector2d::Zero();
    Eigen::Vector2i lattice = Eigen::Vector2i::Zero();
    double strength = 0.0;
};

struct CheckerboardOptions {
    double smoothing_sigma_px = 2.0;
    // A saddle candidate must beat this fraction of the strongest response in
    // the view. Perspective foreshortening makes distant corners much weaker,
    // so this has to stay low.
    double relative_threshold = 0.03;
    double absolute_threshold = 0.5;
    int suppression_radius_px = 3;
    int refinement_window_px = 4;
    int refinement_iterations = 5;
    int border_margin_px = 6;
};

struct ChessboardDetection {
    // Corners ordered by lattice, with lattice indices normalised so the
    // minimum along each axis is zero.
    std::vector<DetectedCorner> corners;
    int lattice_columns = 0;
    int lattice_rows = 0;
    int candidate_count = 0;

    bool empty() const { return corners.empty(); }
};

// Detects saddle points (X junctions), refines them to subpixel accuracy and
// groups them onto a square lattice. No checkerboard size is needed: the
// lattice grows until the corners run out, so a partially visible board works.
ChessboardDetection detect_checkerboard(const GrayView& view,
                                        const CheckerboardOptions& options);

// The lattice frame is only determined up to a transpose. A transposed
// assignment is still a valid rigid board, so both have to be measured.
enum class LatticeOrientation {
    kColumnAlongI = 0,
    kColumnAlongJ = 1,
};

// The detector normalises lattice indices to start at zero and grows in
// whichever direction the corners turned up, so which physical corner becomes
// (0, 0) is arbitrary too. A reversed assignment describes the same detected
// corners as the original; only the labelling of them changes. A fitted pose
// absorbs that silently, which is fine when the pose is the answer, but it is
// fatal when the pose comes from somewhere else and the corners are only being
// compared: the residuals then carry the indexing difference and an entirely
// correct extrinsic looks 50 px wrong.
enum class LatticeFlip {
    kNone = 0,
    kFlipColumns,
    kFlipRows,
    kFlipBoth,
};

struct LatticeCorrespondence {
    LatticeOrientation orientation = LatticeOrientation::kColumnAlongI;
    LatticeFlip flip = LatticeFlip::kNone;
};

// True when the detection spans the whole declared board. Only then is the
// labelling ambiguous by exactly a symmetry of the board; a partial view has no
// fixed relationship between lattice index and board coordinate at all.
bool covers_full_board(const ChessboardDetection& detection,
                       const CheckerboardSpec& spec);

struct ReprojectionError {
    int count = 0;
    int missing = 0;
    int outside_fov = 0;
    double rms_px = 0.0;
    double p95_px = 0.0;
    double max_px = 0.0;
    std::vector<double> residuals_px;
};

// Projects the declared board through `camera` using the supplied pose and
// compares against the measured corners. This is the metric that decides
// whether a coefficient mapping or an extrinsic guess is right.
ReprojectionError measure_checkerboard_reprojection(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    const LatticeCorrespondence& correspondence,
    const Eigen::Matrix3d& board_to_camera_rotation,
    const Eigen::Vector3d& board_to_camera_translation_m);

ReprojectionError measure_checkerboard_reprojection(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    LatticeOrientation orientation,
    const Eigen::Matrix3d& board_to_camera_rotation,
    const Eigen::Vector3d& board_to_camera_translation_m);

struct LatticeMatch {
    LatticeCorrespondence correspondence;
    ReprojectionError error;
    // Number of assignments tried. 8 means the board was fully visible and the
    // labelling is genuinely ambiguous; 2 means only the transpose was free and
    // a partial view may still hide an offset.
    int hypotheses = 0;
};

// Picks the labelling of the detected corners that agrees with a pose measured
// in another view. The extrinsic hypothesis under test stays fixed; only the
// arbitrary detector convention is resolved. Ties go to the first assignment
// tried, so a symmetrically printed board cannot flip the answer on noise.
LatticeMatch match_checkerboard_lattice(const FisheyeKb4Camera& camera,
                                        const CheckerboardSpec& spec,
                                        const ChessboardDetection& detection,
                                        const Eigen::Matrix3d& rotation,
                                        const Eigen::Vector3d& translation);

struct CheckerboardPose {
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
    ReprojectionError error;
};

// Planar pose from one fisheye view: DLT on the unprojected bearing vectors,
// then Gauss-Newton on the full fisheye model with outlier rejection.
std::optional<CheckerboardPose> solve_checkerboard_pose(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    LatticeOrientation orientation);

struct CheckerboardFit {
    CheckerboardPose pose;
    LatticeOrientation orientation = LatticeOrientation::kColumnAlongI;
    // Second best score, so a caller can tell a decision from a coin flip.
    double runner_up_p95_px = 0.0;
};

// Solves both lattice orientations and keeps the better fit. A transposed
// assignment is a mirrored board, which is not a rigid motion, so the wrong one
// reprojects badly on any board that is not square.
std::optional<CheckerboardFit> fit_checkerboard(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection);

}  // namespace hand_pointer
