// Measures the right-to-left extrinsic of the CV10 stereo pair from checkerboard
// captures, because the delivered calibration does not describe the stream.
//
// Each sample contributes one relative pose: the board is seen by both eyes, so
// R = R_right * R_left^T and t = t_right - R * t_left follow directly, with no
// assumption about the delivered Tcm. A single placement is not enough: the
// per-eye pose carries roughly a degree of error, so the samples are averaged
// and then each one is predicted from the others (leave-one-out). The
// out-of-sample error, not the average, is what decides whether the number is
// usable.
//
// Pure C++ and Eigen, like the rest of the rig.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include <Eigen/Geometry>

#include "hand_pointer/board_indexing.h"
#include "hand_pointer/checkerboard.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"
#include "hand_pointer/dataset_reader.h"
#include "hand_pointer/stereo_unpacker.h"

namespace {

constexpr double kDegrees = 180.0 / 3.14159265358979323846;
// The pipeline needs the right eye to agree with the left to 2 px. A joint
// extrinsic that leaves more than this on held-out samples cannot get there.
constexpr double kReprojectionLimitPx = 1.5;
constexpr double kRotationLimitDeg = 0.5;
constexpr int kMinimumSamples = 2;
// Three placements are enough to see whether the answer is stable; fewer cannot
// separate a real extrinsic from two coincidences.
constexpr int kComfortableSamples = 3;

constexpr int kExitPass = 0;
constexpr int kExitFail = 1;
constexpr int kExitUsage = 2;
constexpr int kExitInconclusive = 3;

struct Options {
    std::string calibration = "dataset/calibration/calibration.bin";
    int columns = 9;
    int rows = 6;
    double square_mm = 25.0;
    int scan = 60;
    int exposure_min_us = 500;
    std::vector<std::string> samples;
    std::string out;
    bool summary = false;
    // Prints what each eye's pose would be under both lattice orientations. The
    // per-eye choice is normally hidden inside fit_checkerboard, and when a
    // placement refuses to join the others this is the only way to see whether
    // the board was read the wrong way round or the capture is simply bad.
    bool diagnose = false;
};

void usage(const char* program) {
    std::printf(
        "usage: %s --sample FILE[:FRAME] [--sample ...] [options]\n"
        "       %s --samples-dir DIR [options]\n"
        "\n"
        "  --sample FILE[:FRAME]  one checkerboard capture, optionally naming the\n"
        "                         frame; repeat for each placement\n"
        "  --samples-dir DIR      take every *.hvrds in DIR as a sample\n"
        "  --calibration FILE     calibration.bin, only for the comparison\n"
        "  --board CxR            inner corners, default 9x6\n"
        "  --square-mm MM         square size, default 25\n"
        "  --scan N               bright frames examined per sample (default 60)\n"
        "  --out FILE             write the measured extrinsic as text\n"
        "  --summary              machine readable key=value block\n"
        "  --diagnose             show both lattice orientations per eye\n"
        "  -h, --help             show this message\n"
        "\n"
        "exit: 0 pass, 1 fail, 2 usage, 3 not enough samples to decide\n",
        program, program);
}

bool parse_board(const std::string& text, int* columns, int* rows) {
    const auto cross = text.find('x');
    if (cross == std::string::npos) {
        return false;
    }
    *columns = std::atoi(text.substr(0, cross).c_str());
    *rows = std::atoi(text.substr(cross + 1).c_str());
    return *columns > 1 && *rows > 1;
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
        if (key == "--sample") {
            options->samples.push_back(value("--sample"));
        } else if (key == "--samples-dir") {
            const std::string directory = value("--samples-dir");
            std::string listing = "ls -1 '" + directory + "'/*.hvrds 2>/dev/null";
            if (FILE* pipe = popen(listing.c_str(), "r")) {
                char line[1024];
                while (std::fgets(line, sizeof(line), pipe) != nullptr) {
                    std::string path(line);
                    while (!path.empty() && (path.back() == '\n' ||
                                             path.back() == '\r')) {
                        path.pop_back();
                    }
                    if (!path.empty()) {
                        options->samples.push_back(path);
                    }
                }
                pclose(pipe);
            }
        } else if (key == "--calibration") {
            options->calibration = value("--calibration");
        } else if (key == "--board") {
            if (!parse_board(value("--board"), &options->columns, &options->rows)) {
                std::fprintf(stderr, "--board wants CxR, for example 9x6\n");
                return false;
            }
        } else if (key == "--square-mm") {
            options->square_mm = std::atof(value("--square-mm").c_str());
        } else if (key == "--scan") {
            options->scan = std::atoi(value("--scan").c_str());
        } else if (key == "--out") {
            options->out = value("--out");
        } else if (key == "--summary") {
            options->summary = true;
        } else if (key == "--diagnose") {
            options->diagnose = true;
        } else if (key == "-h" || key == "--help") {
            usage(argv[0]);
            std::exit(kExitPass);
        } else {
            std::fprintf(stderr, "unknown option: %s\n", key.c_str());
            return false;
        }
    }
    return true;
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

struct Sample {
    std::string path;
    int frame = -1;
    hand_pointer::ChessboardDetection left_detection;
    hand_pointer::ChessboardDetection right_detection;
    hand_pointer::CheckerboardFit left_fit;
    hand_pointer::CheckerboardFit right_fit;
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
    // The board poses after the mirrored indexing was settled, and which reading
    // of the placement that took: 0 as fitted, 1 right eye mirrored, 2 left.
    Eigen::Matrix3d left_pose_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d left_pose_translation_m = Eigen::Vector3d::Zero();
    Eigen::Matrix3d right_pose_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d right_pose_translation_m = Eigen::Vector3d::Zero();
    int reading = 0;
    bool ok = false;
};

std::string basename(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Picks the bright frame in which both eyes see the most corners. The board has
// to be complete in both images: a partial view has no fixed relationship
// between lattice index and board coordinate, which would bend the pose.
bool measure_sample(const std::string& spec_text,
                    const hand_pointer::FisheyeKb4Camera& left_camera,
                    const hand_pointer::FisheyeKb4Camera& right_camera,
                    const hand_pointer::CheckerboardSpec& spec,
                    const Options& options,
                    Sample* sample) {
    std::string path = spec_text;
    int wanted_frame = -1;
    const auto colon = spec_text.find_last_of(':');
    if (colon != std::string::npos && colon + 1 < spec_text.size() &&
        std::isdigit(static_cast<unsigned char>(spec_text[colon + 1]))) {
        path = spec_text.substr(0, colon);
        wanted_frame = std::atoi(spec_text.c_str() + colon + 1);
    }

    std::ifstream dataset(path, std::ios::binary);
    if (!dataset) {
        std::fprintf(stderr, "%s: cannot read\n", path.c_str());
        return false;
    }
    hand_pointer::DatasetReader reader(dataset);
    hand_pointer::DatasetFrame frame;
    std::string error;

    std::size_t best_corners = 0;
    bool have_best = false;
    hand_pointer::StereoImage best_image;
    int best_frame = -1;
    hand_pointer::ChessboardDetection left_best;
    hand_pointer::ChessboardDetection right_best;

    int index = 0;
    int scanned = 0;
    while (reader.next(&frame, &error) ==
           hand_pointer::DatasetReadResult::kFrame) {
        const int current = index++;
        if (wanted_frame >= 0 && current != wanted_frame) {
            continue;
        }
        if (frame.exposure_us < options.exposure_min_us) {
            continue;
        }
        if (wanted_frame < 0 && scanned >= options.scan) {
            break;
        }
        ++scanned;
        const auto image = hand_pointer::StereoUnpacker::unpack(
            {frame.payload.data(), frame.payload.size()});
        if (!image.has_value()) {
            continue;
        }
        const auto left = hand_pointer::detect_checkerboard(
            view_of(image->left.data(), *image),
            hand_pointer::CheckerboardOptions{});
        const auto right = hand_pointer::detect_checkerboard(
            view_of(image->right.data(), *image),
            hand_pointer::CheckerboardOptions{});
        const std::size_t total = left.corners.size() + right.corners.size();
        if (!have_best || total > best_corners) {
            best_corners = total;
            have_best = true;
            best_image = *image;
            best_frame = current;
            left_best = left;
            right_best = right;
        }
        // Detection on a real frame costs about a second, so stop as soon as
        // both eyes have the whole board: more frames would not add anything.
        const std::size_t full = static_cast<std::size_t>(spec.corner_count());
        if (left_best.corners.size() == full && right_best.corners.size() == full) {
            break;
        }
    }

    if (!have_best) {
        std::fprintf(stderr, "%s: no bright frame\n", path.c_str());
        return false;
    }
    if (!hand_pointer::covers_full_board(left_best, spec) ||
        !hand_pointer::covers_full_board(right_best, spec)) {
        std::fprintf(stderr,
                     "%s: the board is not complete in both eyes (%zu / %zu of "
                     "%d corners); an extrinsic needs the whole board in both\n",
                     path.c_str(), left_best.corners.size(),
                     right_best.corners.size(), spec.corner_count());
        return false;
    }
    const auto left_fit =
        hand_pointer::fit_checkerboard(left_camera, spec, left_best);
    const auto right_fit =
        hand_pointer::fit_checkerboard(right_camera, spec, right_best);
    if (!left_fit.has_value() || !right_fit.has_value()) {
        std::fprintf(stderr, "%s: no pose in %s eye\n", path.c_str(),
                     left_fit.has_value() ? "right" : "left");
        return false;
    }

    sample->path = path;
    sample->frame = best_frame;
    sample->left_detection = left_best;
    sample->right_detection = right_best;
    sample->left_fit = *left_fit;
    sample->right_fit = *right_fit;
    sample->rotation = right_fit->pose.rotation * left_fit->pose.rotation.transpose();
    sample->translation_m =
        right_fit->pose.translation_m -
        sample->rotation * left_fit->pose.translation_m;
    sample->ok = true;
    return true;
}

// Small spreads make a sign-aligned quaternion average exact enough and it
// avoids dragging in a solver.
Eigen::Matrix3d average_rotation(const std::vector<Eigen::Matrix3d>& rotations) {
    std::vector<Eigen::Quaterniond> quaternions;
    quaternions.reserve(rotations.size());
    for (const auto& rotation : rotations) {
        quaternions.emplace_back(rotation);
    }
    const Eigen::Quaterniond reference = quaternions.front();
    Eigen::Quaterniond sum(0.0, 0.0, 0.0, 0.0);
    for (const auto& quaternion : quaternions) {
        const double dot = reference.dot(quaternion);
        sum.coeffs() += (dot < 0.0 ? -1.0 : 1.0) * quaternion.coeffs();
    }
    sum.normalize();
    return sum.toRotationMatrix();
}

Eigen::Vector3d average_translation(const std::vector<Eigen::Vector3d>& values) {
    Eigen::Vector3d sum = Eigen::Vector3d::Zero();
    for (const auto& value : values) {
        sum += value;
    }
    return sum / static_cast<double>(values.size());
}

struct Estimate {
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
};

Estimate estimate_from(const std::vector<Sample>& samples,
                       const std::vector<int>& indices) {
    std::vector<Eigen::Matrix3d> rotations;
    std::vector<Eigen::Vector3d> translations;
    for (const int index : indices) {
        rotations.push_back(samples[index].rotation);
        translations.push_back(samples[index].translation_m);
    }
    Estimate estimate;
    estimate.rotation = average_rotation(rotations);
    estimate.translation_m = average_translation(translations);
    return estimate;
}

double rotation_between_deg(const Eigen::Matrix3d& a, const Eigen::Matrix3d& b) {
    return Eigen::AngleAxisd(a.transpose() * b).angle() * kDegrees;
}

// Reprojection of the joint extrinsic on one sample: the number that has to come
// in under the 2 px budget for the right eye to be usable at all.
hand_pointer::ReprojectionError reproject(const Sample& sample,
                                          const Estimate& estimate,
                                          const hand_pointer::FisheyeKb4Camera& camera,
                                          const hand_pointer::CheckerboardSpec& spec) {
    const Eigen::Matrix3d rotation =
        estimate.rotation * sample.left_pose_rotation;
    const Eigen::Vector3d translation =
        estimate.rotation * sample.left_pose_translation_m +
        estimate.translation_m;
    const auto match = hand_pointer::match_checkerboard_lattice(
        camera, spec, sample.right_detection, rotation, translation);
    return match.error;
}

void write_extrinsic(const std::string& path, const Estimate& estimate,
                     int sample_count, double out_of_sample_deg,
                     double out_of_sample_mm) {
    std::ofstream out(path);
    if (!out) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return;
    }
    out << "# hand-pointer measured stereo extrinsic, right camera from left\n";
    out << "# samples " << sample_count << "  leave-one-out rotation "
        << out_of_sample_deg << " deg  translation " << out_of_sample_mm << " mm\n";
    out << "# rows: R (3x3, row major), then t (metres)\n";
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            out << estimate.rotation(row, column) << " ";
        }
        out << "\n";
    }
    out << estimate.translation_m.x() << " " << estimate.translation_m.y() << " "
        << estimate.translation_m.z() << "\n";
}

}  // namespace

// Both readings of the lattice, both eyes, one placement at a time. fit_checkerboard
// keeps the better of the two by reprojection error, which rests on the wrong
// reading reprojecting badly — not true when a close board projects nearly
// square. Printing all four combinations shows whether the placements disagree
// because the board was read transposed in one eye or because the capture is bad.
void print_diagnose(const std::vector<Sample>& samples,
                    const hand_pointer::FisheyeKb4Camera& left_camera,
                    const hand_pointer::FisheyeKb4Camera& right_camera,
                    const hand_pointer::CheckerboardSpec& spec) {
    static const char* const kEyeName[2] = {"left", "right"};
    static const char* const kOrientName[2] = {"cols along i", "cols along j"};
    const hand_pointer::FisheyeKb4Camera* cameras[2] = {&left_camera, &right_camera};

    for (const auto& sample : samples) {
        const hand_pointer::ChessboardDetection* detections[2] = {
            &sample.left_detection, &sample.right_detection};
        std::optional<hand_pointer::CheckerboardPose> poses[2][2];
        std::printf("\n%s  frame %d\n", basename(sample.path).c_str(), sample.frame);
        // Where the lattice actually lands in the image: the counts alone do not
        // say which image axis the detector called i, and everything below
        // depends on that.
        for (int eye = 0; eye < 2; ++eye) {
            const auto& detection = *detections[eye];
            std::printf("  %-6s lattice %dx%d", kEyeName[eye],
                        detection.lattice_columns, detection.lattice_rows);
            for (const Eigen::Vector2i& wanted :
                 {Eigen::Vector2i(0, 0), Eigen::Vector2i(1, 0), Eigen::Vector2i(0, 1)}) {
                for (const auto& corner : detection.corners) {
                    if (corner.lattice == wanted) {
                        std::printf("  (%d,%d)@%.0f,%.0f", wanted.x(), wanted.y(),
                                    corner.pixel.x(), corner.pixel.y());
                    }
                }
            }
            std::printf("\n");
        }
        std::printf("  %-6s %-13s %5s %7s %9s %10s\n", "eye", "reading", "corners",
                    "p95 px", "depth mm", "|t| mm");
        for (int eye = 0; eye < 2; ++eye) {
            for (int orientation = 0; orientation < 2; ++orientation) {
                poses[eye][orientation] =
                    hand_pointer::solve_checkerboard_pose(
                        *cameras[eye], spec, *detections[eye],
                        static_cast<hand_pointer::LatticeOrientation>(orientation));
                if (!poses[eye][orientation].has_value()) {
                    std::printf("  %-6s %-13s %5s %7s %9s %10s\n", kEyeName[eye],
                                kOrientName[orientation], "-", "-", "-", "-");
                    continue;
                }
                const auto& pose = *poses[eye][orientation];
                std::printf("  %-6s %-13s %5d %7.3f %9.1f %10.1f\n", kEyeName[eye],
                            kOrientName[orientation], pose.error.count,
                            pose.error.p95_px, pose.translation_m.z() * 1000.0,
                            pose.translation_m.norm() * 1000.0);
            }
        }
        std::printf("  %-6s %-13s %19s %10s\n", "pair", "readings", "rot deg",
                    "|t| mm");
        for (int left_orientation = 0; left_orientation < 2; ++left_orientation) {
            for (int right_orientation = 0; right_orientation < 2;
                 ++right_orientation) {
                if (!poses[0][left_orientation].has_value() ||
                    !poses[1][right_orientation].has_value()) {
                    continue;
                }
                const Eigen::Matrix3d rotation =
                    poses[1][right_orientation]->rotation *
                    poses[0][left_orientation]->rotation.transpose();
                const Eigen::Vector3d translation =
                    poses[1][right_orientation]->translation_m -
                    rotation * poses[0][left_orientation]->translation_m;
                const Eigen::AngleAxisd angle_axis(rotation);
                std::printf("  L %s / R %s  %7.2f %10.1f\n",
                            left_orientation == 0 ? "i" : "j",
                            right_orientation == 0 ? "i" : "j",
                            angle_axis.angle() * kDegrees,
                            translation.norm() * 1000.0);
            }
        }
    }
}

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, &options)) {
        return kExitUsage;
    }
    if (options.samples.empty()) {
        std::fprintf(stderr, "no samples; see --help\n");
        return kExitUsage;
    }

    hand_pointer::CheckerboardSpec spec;
    spec.columns = options.columns;
    spec.rows = options.rows;
    spec.square_m = options.square_mm / 1000.0;
    if (!spec.is_valid()) {
        std::fprintf(stderr, "board declaration is not usable\n");
        return kExitUsage;
    }

    std::vector<std::uint8_t> calibration_bytes;
    {
        std::ifstream in(options.calibration, std::ios::binary);
        calibration_bytes.assign(std::istreambuf_iterator<char>(in),
                                 std::istreambuf_iterator<char>());
    }
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        calibration_bytes.data(), calibration_bytes.size(), &error);
    if (!calibration.has_value()) {
        std::fprintf(stderr, "cannot parse %s: %s\n", options.calibration.c_str(),
                     error.c_str());
        return kExitFail;
    }

    // The coefficient mapping only moves the distortion, not the geometry, and
    // the two candidates differ by 0.37 px in the centre. Either is fine here;
    // the extrinsic is what this tool is about.
    const auto left_camera = hand_pointer::make_kb4_camera(
        calibration->left, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);
    const auto right_camera = hand_pointer::make_kb4_camera(
        calibration->right, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw);

    std::printf("board        %dx%d inner corners, %.1f mm squares\n", spec.columns,
                spec.rows, options.square_mm);
    std::printf("samples      %zu\n\n", options.samples.size());

    std::vector<Sample> samples;
    for (const auto& text : options.samples) {
        Sample sample;
        if (measure_sample(text, left_camera, right_camera, spec, options, &sample)) {
            samples.push_back(sample);
        }
    }
    if (samples.empty()) {
        std::fprintf(stderr, "no usable sample\n");
        return kExitFail;
    }

    if (options.diagnose) {
        print_diagnose(samples, left_camera, right_camera, spec);
        return kExitPass;
    }

    // Settle the mirrored-indexing ambiguity before anything is averaged, so
    // every number below speaks about the same physical rig.
    std::vector<std::array<hand_pointer::BoardReading, hand_pointer::kBoardReadings>>
        readings;
    readings.reserve(samples.size());
    for (const auto& sample : samples) {
        readings.push_back(hand_pointer::read_board_placement(
            sample.left_fit.pose.rotation, sample.left_fit.pose.translation_m,
            sample.right_fit.pose.rotation, sample.right_fit.pose.translation_m, spec));
    }
    const hand_pointer::BoardResolution resolution =
        hand_pointer::resolve_board_readings(readings);

    // Keep only the placements that agree with the rest. A capture that cannot
    // be reconciled is reported, never averaged in: one bad placement dragged a
    // confident 50 deg estimate to 177 deg once, which is exactly the failure
    // this step exists to prevent.
    std::vector<std::string> rejected;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        if (resolution.picks[index] < 0) {
            rejected.push_back(basename(samples[index].path));
        }
    }
    std::vector<Sample> kept;
    kept.reserve(resolution.kept.size());
    int mirrored_count = 0;
    static const char* const kPickName[hand_pointer::kBoardReadings] = {
        "as is", "z turn", "col mirror", "row mirror"};
    std::printf("%-26s %4s %6s %6s %6s %7s %8s %8s %8s\n", "sample", "frame",
                "Lpx", "Rpx", "corners", "|t| mm", "rot deg", "axis", "read as");
    for (const int index : resolution.kept) {
        const int pick = resolution.picks[static_cast<std::size_t>(index)];
        const hand_pointer::BoardReading& reading =
            readings[static_cast<std::size_t>(index)][static_cast<std::size_t>(pick)];
        Sample sample = samples[static_cast<std::size_t>(index)];
        sample.rotation = reading.rotation;
        sample.translation_m = reading.translation_m;
        sample.left_pose_rotation = reading.left_rotation;
        sample.left_pose_translation_m = reading.left_translation_m;
        sample.right_pose_rotation = reading.right_rotation;
        sample.right_pose_translation_m = reading.right_translation_m;
        sample.reading = pick;

        const Eigen::AngleAxisd rotation(sample.rotation);
        std::printf("%-26s %4d %6.3f %6.3f %6d %7.1f %8.2f %6.2f %5.2f %5.2f %8s\n",
                    basename(sample.path).c_str(), sample.frame,
                    sample.left_fit.pose.error.p95_px,
                    sample.right_fit.pose.error.p95_px, spec.corner_count(),
                    sample.translation_m.norm() * 1000.0,
                    rotation.angle() * kDegrees, rotation.axis().x(),
                    rotation.axis().y(), rotation.axis().z(), kPickName[pick]);
        mirrored_count += pick == 0 ? 0 : 1;
        kept.push_back(sample);
    }
    for (const auto& name : rejected) {
        std::printf("%-26s %4s %6s %6s %6s %7s %8s %8s %8s\n", name.c_str(), "-", "-",
                    "-", "-", "-", "-", "-", "rejected");
    }
    samples.swap(kept);

    if (!rejected.empty()) {
        std::printf("\nnote: %zu placement%s left out. This one does not join the\n"
                    "      others under any reading of the board, so it is not a\n"
                    "      different mounting: it is a capture to redo.\n",
                    rejected.size(), rejected.size() == 1 ? "" : "s");
    }
    if (mirrored_count > 0) {
        std::printf("\nnote: %d of %zu kept placement%s only join the others with one\n"
                    "      eye's lattice turned half a turn. A board cannot tell\n"
                    "      those two indexings apart, so that fit is not evidence\n"
                    "      of a differently mounted eye; the others are.\n",
                    mirrored_count, samples.size(),
                    samples.size() == 1 ? "" : "s");
    }
    std::printf("\nspread       %.3f deg / %.2f mm over the %zu kept readings\n",
                resolution.spread.rotation_deg, resolution.spread.translation_mm,
                samples.size());

    std::vector<int> all;
    for (int index = 0; index < static_cast<int>(samples.size()); ++index) {
        all.push_back(index);
    }
    const Estimate joint = estimate_from(samples, all);

    std::printf("\n== joint estimate from %zu sample%s ==\n", samples.size(),
                samples.size() == 1 ? "" : "s");
    const Eigen::AngleAxisd joint_rotation(joint.rotation);
    std::printf("rotation     %.2f deg about (%.4f %.4f %.4f)\n",
                joint_rotation.angle() * kDegrees, joint_rotation.axis().x(),
                joint_rotation.axis().y(), joint_rotation.axis().z());
    std::printf("translation  (%.2f %.2f %.2f) mm   baseline %.2f mm\n",
                joint.translation_m.x() * 1000.0,
                joint.translation_m.y() * 1000.0,
                joint.translation_m.z() * 1000.0,
                joint.translation_m.norm() * 1000.0);

    std::printf("\n%-26s %9s %9s %8s\n", "sample", "rot off", "trans off",
                "reproj px");
    double worst_off_deg = 0.0;
    double worst_reprojection_px = 0.0;
    for (const auto& sample : samples) {
        const double off_deg = rotation_between_deg(joint.rotation, sample.rotation);
        const Eigen::Vector3d predicted =
            joint.rotation * sample.left_pose_translation_m +
            joint.translation_m;
        const double off_mm = (sample.right_pose_translation_m - predicted).norm() *
                              1000.0;
        const auto error = reproject(sample, joint, right_camera, spec);
        worst_off_deg = std::max(worst_off_deg, off_deg);
        worst_reprojection_px = std::max(worst_reprojection_px, error.p95_px);
        std::printf("%-26s %9.3f %9.2f %8.3f\n", basename(sample.path).c_str(),
                    off_deg, off_mm, error.p95_px);
    }

    // Leave-one-out is the number that matters: an extrinsic is only as good as
    // its prediction of a placement it has never seen.
    double worst_holdout_deg = 0.0;
    double worst_holdout_mm = 0.0;
    if (samples.size() >= static_cast<std::size_t>(kMinimumSamples)) {
        std::printf("\nleave-one-out: fit on the others, predict this one\n");
        std::printf("%-26s %9s %9s\n", "held out", "rot deg", "trans mm");
        for (int index = 0; index < static_cast<int>(samples.size()); ++index) {
            std::vector<int> others;
            for (int other = 0; other < static_cast<int>(samples.size()); ++other) {
                if (other != index) {
                    others.push_back(other);
                }
            }
            const Estimate reduced = estimate_from(samples, others);
            const Eigen::Matrix3d predicted_rotation =
                reduced.rotation * samples[index].left_pose_rotation;
            const Eigen::Vector3d predicted_translation =
                reduced.rotation * samples[index].left_pose_translation_m +
                reduced.translation_m;
            // Compare against this placement's own reading, not the raw fit: a
            // mirrored fit would otherwise be marked wrong for the very
            // ambiguity that was just resolved.
            const double deg = rotation_between_deg(
                predicted_rotation, samples[index].right_pose_rotation);
            const double mm =
                (predicted_translation - samples[index].right_pose_translation_m)
                    .norm() *
                1000.0;
            worst_holdout_deg = std::max(worst_holdout_deg, deg);
            worst_holdout_mm = std::max(worst_holdout_mm, mm);
            std::printf("%-26s %9.3f %9.2f\n",
                        basename(samples[index].path).c_str(), deg, mm);
        }
    } else {
        std::printf("\nnote: %d sample%s is not enough to hold one out; the "
                    "estimate is not yet testable.\n",
                    static_cast<int>(samples.size()),
                    samples.size() == 1 ? "" : "s");
    }

    const double delivered_deg =
        rotation_between_deg(calibration->right_rotation, joint.rotation);
    const double delivered_mm =
        (calibration->right_translation_m - joint.translation_m).norm() * 1000.0;
    std::printf("\ncalibration.bin says %.2f deg about (%.4f %.4f %.4f), "
                "baseline %.2f mm\n",
                Eigen::AngleAxisd(calibration->right_rotation).angle() * kDegrees,
                Eigen::AngleAxisd(calibration->right_rotation).axis().x(),
                Eigen::AngleAxisd(calibration->right_rotation).axis().y(),
                Eigen::AngleAxisd(calibration->right_rotation).axis().z(),
                calibration->right_translation_m.norm() * 1000.0);
    std::printf("it differs from the measurement by %.2f deg / %.2f mm\n",
                delivered_deg, delivered_mm);

    if (!options.out.empty()) {
        write_extrinsic(options.out, joint, static_cast<int>(samples.size()),
                        worst_holdout_deg, worst_holdout_mm);
        std::printf("\nwritten to %s\n", options.out.c_str());
    }

    if (options.summary) {
        std::printf("\n== summary ==\n");
        std::printf("samples=%zu\n", samples.size());
        std::printf("rotation_deg=%.4f\n", joint_rotation.angle() * kDegrees);
        std::printf("rotation_axis_x=%.6f\n", joint_rotation.axis().x());
        std::printf("rotation_axis_y=%.6f\n", joint_rotation.axis().y());
        std::printf("rotation_axis_z=%.6f\n", joint_rotation.axis().z());
        std::printf("baseline_mm=%.3f\n", joint.translation_m.norm() * 1000.0);
        std::printf("spread_deg=%.4f\n", worst_off_deg);
        std::printf("spread_mm=%.4f\n", resolution.spread.translation_mm);
        std::printf("mirrored_samples=%d\n", mirrored_count);
        std::printf("rejected_samples=%zu\n", rejected.size());
        std::printf("reprojection_p95_px=%.4f\n", worst_reprojection_px);
        std::printf("holdout_deg=%.4f\n", worst_holdout_deg);
        std::printf("holdout_mm=%.4f\n", worst_holdout_mm);
        std::printf("calibration_delta_deg=%.4f\n", delivered_deg);
        std::printf("calibration_delta_mm=%.4f\n", delivered_mm);
    }

    if (samples.size() < static_cast<std::size_t>(kComfortableSamples)) {
        std::printf("\nverdict      NOT YET TESTABLE  (needs %d placements, has %zu)\n",
                    kComfortableSamples, samples.size());
        return kExitInconclusive;
    }
    const bool pass = worst_reprojection_px < kReprojectionLimitPx &&
                      worst_holdout_deg < kRotationLimitDeg;
    std::printf("\nverdict      %s  (reprojection %.3f px, hold-out %.3f deg)\n",
                pass ? "PASS" : "FAIL", worst_reprojection_px,
                worst_holdout_deg);
    return pass ? kExitPass : kExitFail;
}
