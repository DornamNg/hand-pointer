// Decides whether the CV10 locator calibration actually models the sensor:
// reads a recorded stereo frame, finds a printed checkerboard in both eyes,
// solves the planar pose in the left eye and reprojects the board into the
// right eye through each candidate extrinsic. The coefficient mapping and the
// extrinsic convention that survive a 2 px P95 are the ones to ship.
//
// Pure C++ and Eigen: the rig has no OpenCV anywhere, on host or on device.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <Eigen/SVD>

#include "hand_pointer/checkerboard.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"
#include "hand_pointer/dataset_reader.h"
#include "hand_pointer/stereo_unpacker.h"

namespace {

constexpr double kDegrees = 180.0 / 3.14159265358979323846;
constexpr double kPassThresholdPx = 2.0;
// Below this field angle the two coefficient mappings differ by less than the
// sensor noise, so a good-looking number proves nothing.
constexpr double kMinimumFieldDeg = 40.0;
// A hypothesis has to beat its runner-up by this much before it is a decision
// rather than a tie.
constexpr double kMinimumMargin = 3.0;

// Exit codes. 3 exists so that a caller can tell "this view cannot decide"
// from "this view decides against the calibration".
constexpr int kExitPass = 0;
constexpr int kExitFail = 1;
constexpr int kExitUsage = 2;
constexpr int kExitInconclusive = 3;

struct Options {
    std::string dataset;
    std::string calibration = "dataset/calibration/calibration.bin";
    int columns = 9;
    int rows = 6;
    double square_mm = 25.0;
    int frame = -1;
    int scan = 40;
    int exposure_min_us = 500;
    int min_corners = 8;
    std::string dump;
    bool summary = false;
    bool accuracy = false;
};

void usage(const char* program) {
    std::printf(
        "usage: %s --dataset FILE [options]\n"
        "\n"
        "  --dataset FILE      recorded .hvrds session (required)\n"
        "  --calibration FILE  CV10 calibration.bin\n"
        "                      (default dataset/calibration/calibration.bin)\n"
        "  --columns N         inner corners along the board X axis (default 9)\n"
        "  --rows N            inner corners along the board Y axis (default 6)\n"
        "  --square-mm MM      printed square size in millimetres (default 25)\n"
        "  --frame K           use the K-th frame instead of picking one\n"
        "  --scan N            examine at most N bright frames (default 40)\n"
        "  --exposure-min US   skip frames darker than this (default 500)\n"
        "  --min-corners N     give up below this many corners (default 8)\n"
        "  --dump FILE         write per-corner residuals as CSV\n"
        "  --accuracy          triangulate both-eye corners and report 3D\n"
        "                      residuals against the known board geometry\n"
        "  --summary           append a machine-readable key=value block\n"
        "  -h, --help          show this message\n"
        "\n"
        "exit: 0 pass, 1 fail, 2 usage, 3 inconclusive (this view cannot\n"
        "      separate the hypotheses; move the board further off axis)\n",
        program);
}

bool parse_options(int argc, char** argv, Options* options) {
    for (int index = 1; index < argc; ++index) {
        const std::string key = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                std::exit(kExitUsage);
            }
            return argv[++index];
        };
        if (key == "--dataset") {
            options->dataset = value("--dataset");
        } else if (key == "--calibration") {
            options->calibration = value("--calibration");
        } else if (key == "--columns") {
            options->columns = std::atoi(value("--columns").c_str());
        } else if (key == "--rows") {
            options->rows = std::atoi(value("--rows").c_str());
        } else if (key == "--square-mm") {
            options->square_mm = std::atof(value("--square-mm").c_str());
        } else if (key == "--frame") {
            options->frame = std::atoi(value("--frame").c_str());
        } else if (key == "--scan") {
            options->scan = std::atoi(value("--scan").c_str());
        } else if (key == "--exposure-min") {
            options->exposure_min_us = std::atoi(value("--exposure-min").c_str());
        } else if (key == "--min-corners") {
            options->min_corners = std::atoi(value("--min-corners").c_str());
        } else if (key == "--dump") {
            options->dump = value("--dump");
        } else if (key == "--summary") {
            options->summary = true;
        } else if (key == "--accuracy") {
            options->accuracy = true;
        } else if (key == "-h" || key == "--help") {
            usage(argv[0]);
            std::exit(0);
        } else {
            std::fprintf(stderr, "unknown option: %s\n", key.c_str());
            usage(argv[0]);
            return false;
        }
    }
    if (options->dataset.empty()) {
        std::fprintf(stderr, "--dataset is required\n");
        usage(argv[0]);
        return false;
    }
    return true;
}

std::optional<std::vector<std::uint8_t>> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(input),
                                     std::istreambuf_iterator<char>()};
}

hand_pointer::GrayView view_of(const std::uint8_t* pixels,
                               const hand_pointer::StereoImage& image) {
    hand_pointer::GrayView view;
    view.pixels = pixels;
    view.width = image.width;
    view.height = image.height;
    view.stride = image.stride;
    return view;
}

void print_detection(const char* label,
                     const hand_pointer::ChessboardDetection& detection,
                     int expected) {
    std::printf("%-6s corners %d/%d   lattice %dx%d   candidates %d\n", label,
                static_cast<int>(detection.corners.size()), expected,
                detection.lattice_columns, detection.lattice_rows,
                detection.candidate_count);
}

double max_field_angle_deg(const hand_pointer::FisheyeKb4Camera& camera,
                           const hand_pointer::ChessboardDetection& detection) {
    double worst = 0.0;
    for (const auto& corner : detection.corners) {
        Eigen::Vector3d direction;
        if (!camera.unproject(corner.pixel, &direction)) {
            continue;
        }
        worst = std::max(worst,
                         std::atan2(std::hypot(direction.x(), direction.y()),
                                    direction.z()));
    }
    return worst * kDegrees;
}

Eigen::Vector2i board_index(Eigen::Vector2i lattice,
                            hand_pointer::LatticeCorrespondence correspondence,
                            const hand_pointer::CheckerboardSpec& spec) {
    // The two eyes may settle on different lattice conventions; board indices
    // are the only shared frame.
    Eigen::Vector2i index =
        correspondence.orientation == hand_pointer::LatticeOrientation::kColumnAlongI
            ? lattice
            : Eigen::Vector2i(lattice.y(), lattice.x());
    if (correspondence.flip == hand_pointer::LatticeFlip::kFlipColumns ||
        correspondence.flip == hand_pointer::LatticeFlip::kFlipBoth) {
        index.x() = spec.columns - 1 - index.x();
    }
    if (correspondence.flip == hand_pointer::LatticeFlip::kFlipRows ||
        correspondence.flip == hand_pointer::LatticeFlip::kFlipBoth) {
        index.y() = spec.rows - 1 - index.y();
    }
    return index;
}

const char* flip_name(hand_pointer::LatticeFlip flip) {
    switch (flip) {
        case hand_pointer::LatticeFlip::kNone:
            return "none";
        case hand_pointer::LatticeFlip::kFlipColumns:
            return "cols";
        case hand_pointer::LatticeFlip::kFlipRows:
            return "rows";
        case hand_pointer::LatticeFlip::kFlipBoth:
            return "both";
    }
    return "none";
}

const char* mapping_name(hand_pointer::Kb4CoefficientMapping mapping) {
    return mapping == hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw
               ? "shader k0 k1 k3 k4"
               : "ablation k0 k1 k2 k3";
}

const char* handedness_name(hand_pointer::AxisHandedness handedness) {
    return handedness == hand_pointer::AxisHandedness::kAsRecorded
               ? "as-recorded"
               : "flip yz";
}

const char* direction_name(hand_pointer::PoseDirection direction) {
    return direction == hand_pointer::PoseDirection::kLeftToRight ? "left->right"
                                                                 : "right->left";
}

// Tokens rather than the human labels above: the summary block is parsed by
// scripts, and "shader k0 k1 k3 k4" is not something to grep for.
const char* mapping_token(hand_pointer::Kb4CoefficientMapping mapping) {
    return mapping == hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw
               ? "shader_k0k1k3k4"
               : "ablation_k0k1k2k3";
}

const char* handedness_token(hand_pointer::AxisHandedness handedness) {
    return handedness == hand_pointer::AxisHandedness::kAsRecorded ? "as_recorded"
                                                                   : "flip_yz";
}

const char* direction_token(hand_pointer::PoseDirection direction) {
    return direction == hand_pointer::PoseDirection::kLeftToRight
               ? "left_to_right"
               : "right_to_left";
}

struct Extrinsic {
    hand_pointer::AxisHandedness handedness =
        hand_pointer::AxisHandedness::kAsRecorded;
    hand_pointer::PoseDirection direction =
        hand_pointer::PoseDirection::kLeftToRight;
    hand_pointer::ReprojectionError right;
    // Which labelling of the right-eye corners this hypothesis needed. Not a
    // free parameter of the calibration: it only records how the detector
    // happened to number the lattice in this view.
    hand_pointer::LatticeCorrespondence correspondence;
    double baseline_mm = 0.0;
    double rotation_deg = 0.0;
};

struct MappingResult {
    hand_pointer::Kb4CoefficientMapping mapping =
        hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw;
    std::optional<hand_pointer::CheckerboardFit> fit;
    std::vector<Extrinsic> extrinsics;

    bool better_than(const MappingResult& other) const {
        if (!fit.has_value()) {
            return false;
        }
        if (!other.fit.has_value()) {
            return true;
        }
        if (fit->pose.error.count != other.fit->pose.error.count) {
            return fit->pose.error.count > other.fit->pose.error.count;
        }
        const double mine = fit->pose.error.p95_px;
        const double theirs = other.fit->pose.error.p95_px;
        // Within 10 percent the two models are indistinguishable on this view.
        // Fall back to the mapping the shader source actually evidences rather
        // than letting sensor noise pick a winner.
        if (std::abs(mine - theirs) <= 0.10 * std::max(mine, theirs)) {
            return mapping == hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw &&
                   other.mapping !=
                       hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw;
        }
        return mine < theirs;
    }
};

struct AccuracyMetrics {
    int pairs = 0;
    double rms_mm = 0.0;
    double p95_mm = 0.0;
    double max_mm = 0.0;
    double scale = 1.0;
    double scale_pct = 0.0;
    double depth_m = 0.0;
    double ray_gap_rms_mm = 0.0;
};

// Triangulate every board corner seen by both eyes through the calibrated
// stereo rig, then rigidly (plus optional similarity scale) align the
// reconstruction to the known 25 mm board grid. The residual is the absolute
// metric shape error of the rig + calibration at this view (the board is the
// only ground truth; print scaling / flatness limit the measurement).
AccuracyMetrics compute_accuracy(
    const hand_pointer::CheckerboardSpec& spec,
    const hand_pointer::ChessboardDetection& left,
    const hand_pointer::ChessboardDetection& right,
    const hand_pointer::LatticeCorrespondence& left_corr,
    const hand_pointer::LatticeCorrespondence& right_corr,
    const hand_pointer::FisheyeKb4Camera& left_camera,
    const hand_pointer::FisheyeKb4Camera& right_camera,
    const hand_pointer::Kb4StereoRig& rig) {
    AccuracyMetrics metrics;
    std::map<std::pair<int, int>, Eigen::Vector2d> right_by_index;
    for (const auto& corner : right.corners) {
        const Eigen::Vector2i idx =
            board_index(corner.lattice, right_corr, spec);
        if (idx.x() < 0 || idx.y() < 0 || idx.x() >= spec.columns ||
            idx.y() >= spec.rows) {
            continue;
        }
        right_by_index[{idx.x(), idx.y()}] = corner.pixel;
    }

    const Eigen::Matrix3d R = rig.right_rotation;
    const Eigen::Vector3d t = rig.right_translation_m;
    const Eigen::Vector3d right_origin_left = -R.transpose() * t;

    std::vector<Eigen::Vector3d> tri_points;
    std::vector<Eigen::Vector3d> model_points;
    std::vector<double> gaps_mm;

    for (const auto& corner : left.corners) {
        const Eigen::Vector2i idx =
            board_index(corner.lattice, left_corr, spec);
        if (idx.x() < 0 || idx.y() < 0 || idx.x() >= spec.columns ||
            idx.y() >= spec.rows) {
            continue;
        }
        const auto found = right_by_index.find({idx.x(), idx.y()});
        if (found == right_by_index.end()) {
            continue;
        }
        Eigen::Vector3d dl;
        Eigen::Vector3d dr;
        if (!left_camera.unproject(corner.pixel, &dl) ||
            !right_camera.unproject(found->second, &dr)) {
            continue;
        }
        const Eigen::Vector3d u = dl.normalized();
        const Eigen::Vector3d v = (R.transpose() * dr).normalized();
        const Eigen::Vector3d o = right_origin_left;
        const double uv = u.dot(v);
        const double denom = 1.0 - uv * uv;
        if (denom < 1e-8) {
            continue;
        }
        const double u_o = u.dot(o);
        const double v_o = v.dot(o);
        const double s_param = (u_o - uv * v_o) / denom;
        const double q_param = (uv * u_o - v_o) / denom;
        if (s_param <= 0.0 || q_param <= 0.0) {
            continue;
        }
        const Eigen::Vector3d p_left = s_param * u;
        const Eigen::Vector3d p_right = o + q_param * v;
        tri_points.push_back(0.5 * (p_left + p_right));
        gaps_mm.push_back((p_left - p_right).norm() * 1000.0);
        model_points.push_back(spec.board_point(idx.x(), idx.y()));
    }

    metrics.pairs = static_cast<int>(tri_points.size());
    if (metrics.pairs < 3) {
        return metrics;
    }

    Eigen::Vector3d c_tri = Eigen::Vector3d::Zero();
    Eigen::Vector3d c_model = Eigen::Vector3d::Zero();
    for (std::size_t i = 0; i < tri_points.size(); ++i) {
        c_tri += tri_points[i];
        c_model += model_points[i];
    }
    c_tri /= static_cast<double>(metrics.pairs);
    c_model /= static_cast<double>(metrics.pairs);

    // Kabsch: rotation R_fit and similarity scale mapping model -> triangulated.
    Eigen::Matrix3d H = Eigen::Matrix3d::Zero();
    for (std::size_t i = 0; i < tri_points.size(); ++i) {
        H += (model_points[i] - c_model) *
             (tri_points[i] - c_tri).transpose();
    }
    Eigen::JacobiSVD<Eigen::Matrix3d> svd(
        H, Eigen::ComputeFullU | Eigen::ComputeFullV);
    Eigen::Matrix3d U = svd.matrixU();
    Eigen::Matrix3d V = svd.matrixV();
    Eigen::Matrix3d R_fit = V * U.transpose();
    if (R_fit.determinant() < 0.0) {
        V.col(2) *= -1.0;
        R_fit = V * U.transpose();
    }
    double num = 0.0;
    double den = 0.0;
    for (std::size_t i = 0; i < tri_points.size(); ++i) {
        const Eigen::Vector3d p = R_fit * (model_points[i] - c_model);
        const Eigen::Vector3d q = tri_points[i] - c_tri;
        num += p.dot(q);
        den += p.dot(p);
    }
    const double scale = den > 0.0 ? num / den : 1.0;

    std::vector<double> errs;
    errs.reserve(tri_points.size());
    double sum_sq = 0.0;
    double max_err = 0.0;
    double sum_gap_sq = 0.0;
    double depth_sum = 0.0;
    for (std::size_t i = 0; i < tri_points.size(); ++i) {
        const Eigen::Vector3d aligned =
            scale * (R_fit * (model_points[i] - c_model)) + c_tri;
        const double e = (aligned - tri_points[i]).norm() * 1000.0;
        errs.push_back(e);
        sum_sq += e * e;
        max_err = std::max(max_err, e);
        sum_gap_sq += gaps_mm[i] * gaps_mm[i];
        depth_sum += tri_points[i].z();
    }
    std::sort(errs.begin(), errs.end());
    metrics.rms_mm = std::sqrt(sum_sq / errs.size());
    metrics.max_mm = max_err;
    metrics.p95_mm = errs[std::min(errs.size() - 1,
                                  static_cast<std::size_t>(0.95 * (errs.size() - 1)))];
    metrics.scale = scale;
    metrics.scale_pct = (scale - 1.0) * 100.0;
    metrics.depth_m = depth_sum / static_cast<double>(metrics.pairs);
    metrics.ray_gap_rms_mm = std::sqrt(sum_gap_sq / gaps_mm.size());
    return metrics;
}

int dump_corner_csv(const std::string& path,
                    const hand_pointer::CheckerboardSpec& spec,
                    const hand_pointer::ChessboardDetection& left_detection,
                    const hand_pointer::FisheyeKb4Camera& left_camera,
                    const Eigen::Matrix3d& left_rotation,
                    const Eigen::Vector3d& left_translation,
                    const hand_pointer::ChessboardDetection& right_detection,
                    hand_pointer::LatticeCorrespondence left_correspondence,
                    hand_pointer::LatticeCorrespondence right_correspondence,
                    const hand_pointer::FisheyeKb4Camera& right_camera,
                    const Eigen::Matrix3d& right_rotation,
                    const Eigen::Vector3d& right_translation) {
    std::FILE* file = std::fopen(path.c_str(), "w");
    if (file == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return kExitFail;
    }
    std::fprintf(file,
                 "column,row,left_u,left_v,left_px,right_u,right_v,right_px\n");

    for (const auto& corner : left_detection.corners) {
        const Eigen::Vector2i left_index =
            board_index(corner.lattice, left_correspondence, spec);
        const int column = left_index.x();
        const int row = left_index.y();
        if (column < 0 || row < 0 || column >= spec.columns ||
            row >= spec.rows) {
            continue;
        }
        const Eigen::Vector3d point = spec.board_point(column, row);

        Eigen::Vector2d left_pixel;
        const bool left_ok = left_camera.project(
            left_rotation * point + left_translation, &left_pixel);

        double right_error = -1.0;
        Eigen::Vector2d right_pixel(-1.0, -1.0);
        for (const auto& other : right_detection.corners) {
            if (board_index(other.lattice, right_correspondence, spec) !=
                left_index) {
                continue;
            }
            Eigen::Vector2d predicted;
            if (!right_camera.project(right_rotation * point + right_translation,
                                      &predicted)) {
                break;
            }
            right_pixel = other.pixel;
            right_error = (predicted - other.pixel).norm();
            break;
        }

        std::fprintf(file, "%d,%d,%.3f,%.3f,%.4f,%.3f,%.3f,%.4f\n", column, row,
                     corner.pixel.x(), corner.pixel.y(),
                     left_ok ? (left_pixel - corner.pixel).norm() : -1.0,
                     right_pixel.x(), right_pixel.y(), right_error);
    }
    std::fclose(file);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, &options)) {
        return kExitUsage;
    }

    hand_pointer::CheckerboardSpec spec;
    spec.columns = options.columns;
    spec.rows = options.rows;
    spec.square_m = options.square_mm / 1000.0;
    if (!spec.is_valid()) {
        std::fprintf(stderr,
                     "invalid board: need columns >= 2, rows >= 2, square > 0\n");
        return kExitUsage;
    }

    const auto calibration_bytes = read_file(options.calibration);
    if (!calibration_bytes.has_value()) {
        std::fprintf(stderr, "cannot read calibration: %s\n",
                     options.calibration.c_str());
        return kExitFail;
    }
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        calibration_bytes->data(), calibration_bytes->size(), &error);
    if (!calibration.has_value()) {
        std::fprintf(stderr, "bad calibration: %s\n", error.c_str());
        return kExitFail;
    }

    std::ifstream dataset(options.dataset, std::ios::binary);
    if (!dataset) {
        std::fprintf(stderr, "cannot read dataset: %s\n",
                     options.dataset.c_str());
        return kExitFail;
    }

    std::printf("dataset      %s\n", options.dataset.c_str());
    std::printf("calibration  %s\n", options.calibration.c_str());
    std::printf("board        %dx%d inner corners, %.1f mm squares\n",
                spec.columns, spec.rows, options.square_mm);

    hand_pointer::DatasetReader reader(dataset);
    hand_pointer::DatasetFrame frame;
    hand_pointer::StereoImage best_image;
    hand_pointer::ChessboardDetection best_detection;
    int best_frame_index = -1;
    int scanned = 0;
    int index = 0;
    int bright_seen = 0;
    std::int64_t best_timestamp_ns = 0;
    int best_exposure_us = 0;
    int best_a_frame = 0;

    while (reader.next(&frame, &error) ==
           hand_pointer::DatasetReadResult::kFrame) {
        const int current = index++;
        if (options.frame >= 0 && current != options.frame) {
            continue;
        }
        if (frame.exposure_us < options.exposure_min_us) {
            continue;
        }
        if (options.frame < 0 && scanned >= options.scan) {
            break;
        }
        ++scanned;
        ++bright_seen;

        const hand_pointer::RawStereoFrame raw{frame.payload.data(),
                                               frame.payload.size()};
        const auto image = hand_pointer::StereoUnpacker::unpack(raw);
        if (!image.has_value()) {
            continue;
        }
        const auto detection = hand_pointer::detect_checkerboard(
            view_of(image->left.data(), *image),
            hand_pointer::CheckerboardOptions{});
        if (detection.corners.size() > best_detection.corners.size()) {
            best_detection = detection;
            best_image = *image;
            best_frame_index = current;
            best_timestamp_ns = frame.device_timestamp_ns;
            best_exposure_us = frame.exposure_us;
            best_a_frame = frame.a_frame_flag;
        }
        if (options.frame >= 0) {
            break;
        }
    }

    if (bright_seen == 0) {
        std::fprintf(stderr,
                     "no frame with exposure >= %d us in the scanned range\n",
                     options.exposure_min_us);
        return kExitFail;
    }
    if (best_frame_index < 0 ||
        static_cast<int>(best_detection.corners.size()) < options.min_corners) {
        std::fprintf(stderr,
                     "only %d corners found in %d bright frames; the board is "
                     "not visible enough (need %d)\n",
                     static_cast<int>(best_detection.corners.size()), bright_seen,
                     options.min_corners);
        return kExitFail;
    }

    std::printf("\n");
    std::printf("frame        %d   exposure %d us   a_frame %d\n",
                best_frame_index, best_exposure_us, best_a_frame);
    std::printf("             timestamp %.3f s\n",
                static_cast<double>(best_timestamp_ns) / 1e9);
    print_detection("left", best_detection, spec.corner_count());

    const auto right_detection = hand_pointer::detect_checkerboard(
        view_of(best_image.right.data(), best_image),
        hand_pointer::CheckerboardOptions{});
    print_detection("right", right_detection, spec.corner_count());

    // A mismatched board declaration is easy to miss: the detector still finds
    // a clean lattice and the pose still fits a sub-block, so the P95 looks
    // good while the reported corner count is wrong.
    const bool shape_ok =
        (best_detection.lattice_columns == spec.columns &&
         best_detection.lattice_rows == spec.rows) ||
        (best_detection.lattice_columns == spec.rows &&
         best_detection.lattice_rows == spec.columns);
    if (!shape_ok) {
        std::printf(
            "warning: the imaged board is %dx%d corners but the declaration "
            "says %dx%d.\n"
            "         Check --columns/--rows (inner corners, not squares).\n",
            best_detection.lattice_columns, best_detection.lattice_rows,
            spec.columns, spec.rows);
    }

    const hand_pointer::FisheyeKb4Camera probe_camera =
        hand_pointer::make_kb4_camera(
            calibration->left,
            hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    const double field_deg = max_field_angle_deg(probe_camera, best_detection);
    std::printf("             widest corner %.1f deg off axis\n", field_deg);

    const hand_pointer::Kb4CoefficientMapping mappings[2] = {
        hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::Kb4CoefficientMapping::kFirstFourRaw};
    const hand_pointer::AxisHandedness handedness_list[2] = {
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::AxisHandedness::kFlipYZ};
    const hand_pointer::PoseDirection direction_list[2] = {
        hand_pointer::PoseDirection::kLeftToRight,
        hand_pointer::PoseDirection::kRightToLeft};

    std::vector<MappingResult> results;
    for (const auto mapping : mappings) {
        MappingResult result;
        result.mapping = mapping;

        const auto left_camera =
            hand_pointer::make_kb4_camera(calibration->left, mapping);
        const auto right_camera =
            hand_pointer::make_kb4_camera(calibration->right, mapping);

        result.fit =
            hand_pointer::fit_checkerboard(left_camera, spec, best_detection);
        if (!result.fit.has_value()) {
            results.push_back(result);
            continue;
        }

        for (const auto handedness : handedness_list) {
            for (const auto direction : direction_list) {
                Extrinsic extrinsic;
                extrinsic.handedness = handedness;
                extrinsic.direction = direction;

                const auto rig = hand_pointer::make_kb4_stereo_rig(
                    *calibration, mapping, handedness, direction);
                extrinsic.baseline_mm = rig.right_translation_m.norm() * 1000.0;
                extrinsic.rotation_deg =
                    Eigen::AngleAxisd(rig.right_rotation).angle() * kDegrees;

                if (right_detection.empty()) {
                    result.extrinsics.push_back(extrinsic);
                    continue;
                }

                // The pose comes from the left eye, so it is not available to
                // absorb the detector's arbitrary lattice numbering. Resolve
                // that numbering against it instead of trusting a second,
                // independent solve.
                const Eigen::Matrix3d right_rotation =
                    rig.right_rotation * result.fit->pose.rotation;
                const Eigen::Vector3d right_translation =
                    rig.right_rotation * result.fit->pose.translation_m +
                    rig.right_translation_m;
                const auto match = hand_pointer::match_checkerboard_lattice(
                    right_camera, spec, right_detection, right_rotation,
                    right_translation);
                extrinsic.right = match.error;
                extrinsic.correspondence = match.correspondence;
                result.extrinsics.push_back(extrinsic);
            }
        }
        results.push_back(result);
    }

    const MappingResult* chosen_mapping = nullptr;
    for (const auto& result : results) {
        if (!result.fit.has_value()) {
            continue;
        }
        if (chosen_mapping == nullptr || result.better_than(*chosen_mapping)) {
            chosen_mapping = &result;
        }
    }
    if (chosen_mapping == nullptr) {
        std::fprintf(stderr,
                     "the pose did not solve for either coefficient mapping\n");
        return kExitFail;
    }

    std::printf("\n== left eye: intrinsics + distortion ==\n");
    std::printf("%-24s %7s %7s %7s %5s %5s\n", "mapping", "p95", "rms", "max",
                "used", "miss");
    for (const auto& result : results) {
        if (!result.fit.has_value()) {
            std::printf("%-24s %7s\n", mapping_name(result.mapping),
                        "no solve");
            continue;
        }
        const auto& residual = result.fit->pose.error;
        std::printf("%-24s %7.3f %7.3f %7.3f %5d %5d%s\n",
                    mapping_name(result.mapping), residual.p95_px,
                    residual.rms_px, residual.max_px, residual.count,
                    residual.missing,
                    &result == chosen_mapping ? "   <- used" : "");
    }

    std::printf("\n== right eye: extrinsics through the left pose ==\n");
    std::printf("%-24s %-12s %-11s %-5s %7s %7s %5s %9s %9s\n", "mapping",
                "handedness", "direction", "flip", "p95", "rms", "used",
                "baseline", "rotation");
    for (const auto& result : results) {
        for (const auto& extrinsic : result.extrinsics) {
            if (extrinsic.right.count == 0) {
                std::printf("%-24s %-12s %-11s %-5s %7s\n",
                            mapping_name(result.mapping),
                            handedness_name(extrinsic.handedness),
                            direction_name(extrinsic.direction),
                            flip_name(extrinsic.correspondence.flip),
                            "no match");
                continue;
            }
            std::printf("%-24s %-12s %-11s %-5s %7.3f %7.3f %5d %7.1fmm "
                        "%7.2fdeg\n",
                        mapping_name(result.mapping),
                        handedness_name(extrinsic.handedness),
                        direction_name(extrinsic.direction),
                        flip_name(extrinsic.correspondence.flip),
                        extrinsic.right.p95_px, extrinsic.right.rms_px,
                        extrinsic.right.count, extrinsic.baseline_mm,
                        extrinsic.rotation_deg);
        }
    }

    const Extrinsic* chosen_extrinsic = nullptr;
    double runner_up_px = 0.0;
    for (const auto& extrinsic : chosen_mapping->extrinsics) {
        if (extrinsic.right.count == 0) {
            continue;
        }
        if (chosen_extrinsic == nullptr ||
            extrinsic.right.p95_px < chosen_extrinsic->right.p95_px) {
            runner_up_px = chosen_extrinsic == nullptr
                               ? 0.0
                               : chosen_extrinsic->right.p95_px;
            chosen_extrinsic = &extrinsic;
        } else if (extrinsic.right.p95_px > runner_up_px) {
            runner_up_px = extrinsic.right.p95_px;
        }
    }

    const double best_left = chosen_mapping->fit->pose.error.p95_px;

    double other_left = 0.0;
    for (const auto& result : results) {
        if (&result != chosen_mapping && result.fit.has_value()) {
            other_left = result.fit->pose.error.p95_px;
        }
    }
    const double other_left_margin =
        other_left > 0.0 ? other_left / std::max(1e-9, best_left) : -1.0;

    const bool left_pass = best_left < kPassThresholdPx;
    const bool left_separates =
        other_left_margin >= kMinimumMargin && field_deg >= kMinimumFieldDeg;
    const char* distortion_verdict =
        !left_pass ? "FAIL" : (left_separates ? "PASS" : "INCONCLUSIVE");

    double best_right = 0.0;
    double right_margin = -1.0;
    const char* extrinsic_verdict = "SKIPPED";
    if (chosen_extrinsic != nullptr) {
        best_right = chosen_extrinsic->right.p95_px;
        right_margin = runner_up_px > 0.0 && best_right > 0.0
                           ? runner_up_px / best_right
                           : -1.0;
        if (best_right >= kPassThresholdPx) {
            extrinsic_verdict = "FAIL";
        } else if (right_margin >= kMinimumMargin) {
            extrinsic_verdict = "PASS";
        } else {
            extrinsic_verdict = "INCONCLUSIVE";
        }
    }

    std::printf("\n== verdict ==\n");
    std::printf("distortion   %-24s p95 %6.3f px   %s\n",
                mapping_name(chosen_mapping->mapping), best_left,
                distortion_verdict);

    if (other_left > 0.0) {
        std::printf("margin       the other mapping is %5.1fx worse\n",
                    other_left_margin);
    }

    if (chosen_extrinsic == nullptr) {
        std::printf("extrinsics   not evaluated (no right-eye corners)\n");
    } else {
        std::printf("extrinsics   %-12s %-11s p95 %6.3f px   %s\n",
                    handedness_name(chosen_extrinsic->handedness),
                    direction_name(chosen_extrinsic->direction), best_right,
                    extrinsic_verdict);
        if (right_margin > 0.0) {
            std::printf("margin       the next convention is %5.2fx worse\n",
                        right_margin);
        }
    }

    if (other_left > 0.0 && best_left > 0.0 &&
        other_left / best_left < kMinimumMargin) {
        std::printf(
            "\nwarning: the two coefficient mappings are within %.1fx. This "
            "view\n         cannot separate them; re-shoot with the board "
            "pushed out\n         towards 50 deg or more off axis.\n",
            other_left / best_left);
    }
    if (field_deg < kMinimumFieldDeg) {
        std::printf(
            "\nnote: the widest corner is only %.1f deg off axis, so these "
            "numbers\n      mostly measure the sensor rather than the "
            "calibration.\n",
            field_deg);
    }
    if (chosen_extrinsic != nullptr &&
        !hand_pointer::covers_full_board(right_detection, spec)) {
        std::printf(
            "\nwarning: the right eye only sees part of the board, so its "
            "corner\n         numbering cannot be fully resolved against the "
            "left pose. Make\n         sure both eyes see the whole board.\n");
    }

    AccuracyMetrics accuracy;
    bool have_accuracy = false;
    if (options.accuracy && chosen_extrinsic != nullptr) {
        const auto left_camera = hand_pointer::make_kb4_camera(
            calibration->left, chosen_mapping->mapping);
        const auto right_camera = hand_pointer::make_kb4_camera(
            calibration->right, chosen_mapping->mapping);
        const auto rig = hand_pointer::make_kb4_stereo_rig(
            *calibration, chosen_mapping->mapping,
            chosen_extrinsic->handedness, chosen_extrinsic->direction);
        hand_pointer::LatticeCorrespondence left_correspondence;
        left_correspondence.orientation = chosen_mapping->fit->orientation;
        accuracy = compute_accuracy(
            spec, best_detection, right_detection, left_correspondence,
            chosen_extrinsic->correspondence, left_camera, right_camera, rig);
        have_accuracy = accuracy.pairs >= 3;
        if (have_accuracy) {
            std::printf("\n== absolute 3D accuracy (checkerboard grid as metric truth) ==\n");
            std::printf("pairs        %d\n", accuracy.pairs);
            std::printf("depth        %.4f m (mean left-camera Z)\n", accuracy.depth_m);
            std::printf("3D residual  rms %6.3f mm   p95 %6.3f mm   max %6.3f mm\n",
                        accuracy.rms_mm, accuracy.p95_mm, accuracy.max_mm);
            std::printf("scale        %.5f  (%+.3f %% vs declared %.2f mm squares)\n",
                        accuracy.scale, accuracy.scale_pct, options.square_mm);
            std::printf("ray gap rms  %.3f mm\n", accuracy.ray_gap_rms_mm);
        } else {
            std::printf("\n== absolute 3D accuracy: not enough shared corners (%d) ==\n",
                        accuracy.pairs);
        }
    }

    if (!options.dump.empty()) {
        const auto left_camera = hand_pointer::make_kb4_camera(
            calibration->left, chosen_mapping->mapping);
        if (chosen_extrinsic != nullptr) {
            const auto rig = hand_pointer::make_kb4_stereo_rig(
                *calibration, chosen_mapping->mapping,
                chosen_extrinsic->handedness, chosen_extrinsic->direction);
            const auto right_camera = hand_pointer::make_kb4_camera(
                calibration->right, chosen_mapping->mapping);
            hand_pointer::LatticeCorrespondence left_correspondence;
            left_correspondence.orientation = chosen_mapping->fit->orientation;
            const Eigen::Matrix3d right_rotation =
                rig.right_rotation * chosen_mapping->fit->pose.rotation;
            const Eigen::Vector3d right_translation =
                rig.right_rotation * chosen_mapping->fit->pose.translation_m +
                rig.right_translation_m;
            if (dump_corner_csv(options.dump, spec, best_detection, left_camera,
                                chosen_mapping->fit->pose.rotation,
                                chosen_mapping->fit->pose.translation_m,
                                right_detection, left_correspondence,
                                chosen_extrinsic->correspondence, right_camera,
                                right_rotation, right_translation) == 0) {
                std::printf("\nper-corner residuals written to %s\n",
                            options.dump.c_str());
            }
        } else {
            std::printf("\nwarning: no extrinsic was evaluated, so no CSV was "
                        "written\n");
        }
    }

    // One stable block for scripts. Human output above is free to be reworded;
    // these keys are a contract.
    if (options.summary) {
        std::printf("\n== summary ==\n");
        std::printf("dataset=%s\n", options.dataset.c_str());
        std::printf("frame=%d\n", best_frame_index);
        std::printf("exposure_us=%d\n", best_exposure_us);
        std::printf("a_frame=%d\n", best_a_frame);
        std::printf("board_columns=%d\n", spec.columns);
        std::printf("board_rows=%d\n", spec.rows);
        std::printf("board_corners=%d\n", spec.corner_count());
        std::printf("board_square_mm=%.2f\n", options.square_mm);
        std::printf("board_shape_ok=%d\n", shape_ok ? 1 : 0);
        std::printf("lattice_columns=%d\n", best_detection.lattice_columns);
        std::printf("lattice_rows=%d\n", best_detection.lattice_rows);
        std::printf("left_corners=%d\n",
                    static_cast<int>(best_detection.corners.size()));
        std::printf("left_used=%d\n", chosen_mapping->fit->pose.error.count);
        std::printf("left_missing=%d\n", chosen_mapping->fit->pose.error.missing);
        std::printf("right_corners=%d\n",
                    static_cast<int>(right_detection.corners.size()));
        std::printf("field_deg=%.2f\n", field_deg);
        std::printf("distortion_mapping=%s\n",
                    mapping_token(chosen_mapping->mapping));
        std::printf("distortion_p95_px=%.3f\n", best_left);
        std::printf("distortion_other_p95_px=%.3f\n", other_left);
        std::printf("distortion_margin_x=%.2f\n", other_left_margin);
        std::printf("distortion_verdict=%s\n", distortion_verdict);
        if (chosen_extrinsic == nullptr) {
            std::printf("extrinsic_handedness=\n");
            std::printf("extrinsic_direction=\n");
            std::printf("extrinsic_p95_px=-1\n");
            std::printf("extrinsic_margin_x=-1\n");
            std::printf("extrinsic_baseline_mm=0\n");
            std::printf("extrinsic_rotation_deg=0\n");
        } else {
            std::printf("extrinsic_handedness=%s\n",
                        handedness_token(chosen_extrinsic->handedness));
            std::printf("extrinsic_direction=%s\n",
                        direction_token(chosen_extrinsic->direction));
            std::printf("extrinsic_p95_px=%.3f\n", best_right);
            std::printf("extrinsic_margin_x=%.2f\n", right_margin);
            std::printf("extrinsic_baseline_mm=%.1f\n",
                        chosen_extrinsic->baseline_mm);
            std::printf("extrinsic_rotation_deg=%.2f\n",
                        chosen_extrinsic->rotation_deg);
        }
        std::printf("extrinsic_verdict=%s\n", extrinsic_verdict);
        if (options.accuracy) {
            std::printf("accuracy_pairs=%d\n", accuracy.pairs);
            std::printf("accuracy_rms_mm=%.3f\n", accuracy.rms_mm);
            std::printf("accuracy_p95_mm=%.3f\n", accuracy.p95_mm);
            std::printf("accuracy_max_mm=%.3f\n", accuracy.max_mm);
            std::printf("accuracy_scale=%.5f\n", accuracy.scale);
            std::printf("accuracy_scale_pct=%.3f\n", accuracy.scale_pct);
            std::printf("accuracy_depth_m=%.4f\n", accuracy.depth_m);
            std::printf("accuracy_ray_gap_rms_mm=%.3f\n",
                        accuracy.ray_gap_rms_mm);
        }
    }

    if (!left_pass || std::strcmp(extrinsic_verdict, "FAIL") == 0) {
        return kExitFail;
    }
    if (std::strcmp(distortion_verdict, "PASS") != 0 ||
        std::strcmp(extrinsic_verdict, "PASS") != 0) {
        return kExitInconclusive;
    }
    return kExitPass;
}
