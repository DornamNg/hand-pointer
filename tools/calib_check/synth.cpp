// Renders a printed checkerboard through the real calibration into a synthetic
// stereo .hvrds, so the whole acceptance chain (detect -> lattice -> planar pose
// -> reproject through the extrinsic) can be exercised on a laptop.
//
// This is not a substitute for shooting a board: it uses the same forward model
// the checker inverts, so it proves the plumbing and the plumbing only. It will
// never tell you that the vendor calibration is wrong. What it does give you is
// a reproducible PASS of known shape, which is what you want before driving to
// a phone to find out that a script argument was misspelled.
//
// Both eyes are rendered from one board pose through the extrinsic the real tool
// is supposed to recover (shader coefficients, F-conjugated Tcm, left to right).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hand_pointer/checkerboard.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/cv10_fisheye_kb4.h"
#include "hand_pointer/dataset_reader.h"
#include "hand_pointer/stereo_frame.h"

#include "dataset_writer.h"

namespace {

constexpr double kDegrees = 180.0 / 3.14159265358979323846;
constexpr std::uint8_t kBackground = 70;
constexpr std::uint8_t kDark = 28;
constexpr std::uint8_t kWhite = 216;
// The real kit reports ~21 ms for a 15 Hz bright frame and ~121 us for the
// interleaved IR frames. Reproducing the split keeps the checker's frame
// skipping honest instead of making every frame look usable.
constexpr std::uint16_t kBrightExposureUs = 21175;
constexpr std::uint16_t kIrExposureUs = 121;
constexpr int kBrightEvery = 3;

struct Options {
    std::string output;
    std::string calibration = "dataset/calibration/calibration.bin";
    int columns = 9;
    int rows = 6;
    double square_mm = 25.0;
    double theta_deg = 0.0;
    double distance_m = 0.32;
    double tilt_deg = 0.0;
    double roll_deg = 0.0;
    int frames = 6;
    int supersample = 2;
    double noise = 2.0;
};

void usage(const char* program) {
    std::printf(
        "usage: %s --out FILE [options]\n"
        "\n"
        "  --out FILE          where to write the .hvrds (required)\n"
        "  --calibration FILE  CV10 calibration.bin\n"
        "                      (default dataset/calibration/calibration.bin)\n"
        "  --columns N         inner corners along board X (default 9)\n"
        "  --rows N            inner corners along board Y (default 6)\n"
        "  --square-mm MM      printed square size (default 25)\n"
        "  --theta-deg DEG     board centre off the optical axis (default 0)\n"
        "  --distance-m M      board distance along its own axis (default 0.32)\n"
        "  --tilt-deg DEG      yaw of the printed face (default 0)\n"
        "  --roll-deg DEG      in-plane rotation (default 0)\n"
        "  --frames N          frames to write, every 3rd bright (default 6)\n"
        "  --supersample N     1..4 samples per axis (default 2)\n"
        "  --noise N           uniform noise amplitude in levels (default 2)\n"
        "  -h, --help          show this message\n",
        program);
}

bool parse_options(int argc, char** argv, Options* options) {
    for (int index = 1; index < argc; ++index) {
        const std::string key = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                std::exit(2);
            }
            return argv[++index];
        };
        if (key == "--out") {
            options->output = value("--out");
        } else if (key == "--calibration") {
            options->calibration = value("--calibration");
        } else if (key == "--columns") {
            options->columns = std::atoi(value("--columns").c_str());
        } else if (key == "--rows") {
            options->rows = std::atoi(value("--rows").c_str());
        } else if (key == "--square-mm") {
            options->square_mm = std::atof(value("--square-mm").c_str());
        } else if (key == "--theta-deg") {
            options->theta_deg = std::atof(value("--theta-deg").c_str());
        } else if (key == "--distance-m") {
            options->distance_m = std::atof(value("--distance-m").c_str());
        } else if (key == "--tilt-deg") {
            options->tilt_deg = std::atof(value("--tilt-deg").c_str());
        } else if (key == "--roll-deg") {
            options->roll_deg = std::atof(value("--roll-deg").c_str());
        } else if (key == "--frames") {
            options->frames = std::atoi(value("--frames").c_str());
        } else if (key == "--supersample") {
            options->supersample = std::atoi(value("--supersample").c_str());
        } else if (key == "--noise") {
            options->noise = std::atof(value("--noise").c_str());
        } else if (key == "-h" || key == "--help") {
            usage(argv[0]);
            std::exit(0);
        } else {
            std::fprintf(stderr, "unknown option: %s\n", key.c_str());
            usage(argv[0]);
            return false;
        }
    }
    if (options->output.empty()) {
        std::fprintf(stderr, "--out is required\n");
        usage(argv[0]);
        return false;
    }
    if (options->supersample < 1 || options->supersample > 4) {
        std::fprintf(stderr, "--supersample must be 1..4\n");
        return false;
    }
    return true;
}

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(input),
                                     std::istreambuf_iterator<char>()};
}

struct BoardPose {
    Eigen::Matrix3d rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d translation_m = Eigen::Vector3d::Zero();
};

// The board sits theta_deg off the axis with one edge pointing radially
// outwards, so it spans roughly theta +/- 14 deg. That is the regime where the
// coefficient mappings can actually be told apart.
BoardPose make_pose(double theta_deg,
                    double distance_m,
                    double tilt_deg,
                    double roll_deg) {
    const double theta = theta_deg / kDegrees;
    const Eigen::Vector3d axis(std::sin(theta), 0.0, std::cos(theta));
    const Eigen::Vector3d radial(std::cos(theta), 0.0, -std::sin(theta));

    Eigen::Matrix3d rotation;
    rotation.col(2) = -axis;   // printed face points back at the camera
    rotation.col(0) = radial;  // board +X runs away from the axis
    rotation.col(1) = rotation.col(2).cross(rotation.col(0)).normalized();
    rotation = rotation *
               Eigen::AngleAxisd(roll_deg / kDegrees, Eigen::Vector3d::UnitZ())
                   .toRotationMatrix() *
               Eigen::AngleAxisd(tilt_deg / kDegrees, Eigen::Vector3d::UnitY())
                   .toRotationMatrix();

    BoardPose pose;
    pose.rotation = rotation;
    pose.translation_m = distance_m * axis;
    return pose;
}

void render_eye(const hand_pointer::FisheyeKb4Camera& camera,
                const hand_pointer::CheckerboardSpec& spec,
                const BoardPose& board,
                int supersample,
                double noise,
                std::uint32_t* rng,
                std::uint8_t* out) {
    const double square = spec.square_m;
    const int squares_x = spec.columns + 1;
    const int squares_y = spec.rows + 1;
    const Eigen::Vector3d normal = board.rotation.col(2);

    for (int y = 0; y < hand_pointer::kCameraHeight; ++y) {
        for (int x = 0; x < hand_pointer::kCameraWidth; ++x) {
            double total = 0.0;
            int samples = 0;
            for (int sy = 0; sy < supersample; ++sy) {
                for (int sx = 0; sx < supersample; ++sx) {
                    const double u =
                        x - 0.5 + (static_cast<double>(sx) + 0.5) / supersample;
                    const double v =
                        y - 0.5 + (static_cast<double>(sy) + 0.5) / supersample;
                    ++samples;

                    Eigen::Vector3d direction;
                    if (!camera.unproject(Eigen::Vector2d(u, v), &direction)) {
                        total += kBackground;
                        continue;
                    }
                    const double denominator = normal.dot(direction);
                    if (std::abs(denominator) < 1e-12) {
                        total += kBackground;
                        continue;
                    }
                    const double distance = normal.dot(board.translation_m) /
                                            denominator;
                    if (!(distance > 0.0)) {
                        total += kBackground;
                        continue;
                    }
                    const Eigen::Vector3d point =
                        board.rotation.transpose() *
                        (distance * direction - board.translation_m);

                    // +1 so board point (0,0) is an interior lattice crossing.
                    const double gx = point.x() / square + 1.0;
                    const double gy = point.y() / square + 1.0;
                    if (gx < 0.0 || gy < 0.0 ||
                        gx > static_cast<double>(squares_x) ||
                        gy > static_cast<double>(squares_y)) {
                        total += kBackground;
                        continue;
                    }
                    const int column = static_cast<int>(std::floor(gx));
                    const int row = static_cast<int>(std::floor(gy));
                    total += ((column + row) % 2 == 0) ? kDark : kWhite;
                }
            }
            double value = total / static_cast<double>(samples);
            *rng = *rng * 1664525u + 1013904223u;
            const double jitter =
                (static_cast<double>(*rng % 1000u) / 1000.0 - 0.5) * 2.0 * noise;
            value += jitter;
            out[static_cast<std::size_t>(y) * hand_pointer::kCameraStride +
                static_cast<std::size_t>(x)] = static_cast<std::uint8_t>(
                std::clamp(std::lround(value), 0L, 255L));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, &options)) {
        return 2;
    }

    hand_pointer::CheckerboardSpec spec;
    spec.columns = options.columns;
    spec.rows = options.rows;
    spec.square_m = options.square_mm / 1000.0;
    if (!spec.is_valid()) {
        std::fprintf(stderr, "invalid board: need columns >= 2, rows >= 2, "
                             "square > 0\n");
        return 2;
    }
    if (options.frames < 1) {
        std::fprintf(stderr, "--frames must be >= 1\n");
        return 2;
    }

    const std::vector<std::uint8_t> bytes = read_file(options.calibration);
    if (bytes.empty()) {
        std::fprintf(stderr, "cannot read calibration: %s\n",
                     options.calibration.c_str());
        return 1;
    }
    std::string error;
    const auto calibration =
        hand_pointer::parse_cv10_locator_calibration(bytes.data(), bytes.size(),
                                                    &error);
    if (!calibration.has_value()) {
        std::fprintf(stderr, "bad calibration: %s\n", error.c_str());
        return 1;
    }

    // The convention the checker is expected to confirm. Rendering through it
    // is what makes a synthetic PASS mean "the tool reconstructs the rig it was
    // given", which is precisely the property worth regression-testing.
    // As-recorded, because the stored quaternion is now read in the order it
    // was written; the F conjugation this used to apply existed only to paper
    // over reading it in the wrong order.
    const auto rig = hand_pointer::make_kb4_stereo_rig(
        *calibration, hand_pointer::Kb4CoefficientMapping::kSkipThirdRaw,
        hand_pointer::AxisHandedness::kAsRecorded,
        hand_pointer::PoseDirection::kLeftToRight);

    const BoardPose left_pose =
        make_pose(options.theta_deg, options.distance_m, options.tilt_deg,
                  options.roll_deg);
    BoardPose right_pose;
    right_pose.rotation = rig.right_rotation * left_pose.rotation;
    right_pose.translation_m =
        rig.right_rotation * left_pose.translation_m + rig.right_translation_m;

    std::vector<std::uint8_t> left(hand_pointer::kImagePlaneBytes);
    std::vector<std::uint8_t> right(hand_pointer::kImagePlaneBytes);
    std::uint32_t rng = 0x12345678u;
    render_eye(rig.left, spec, left_pose, options.supersample, options.noise,
               &rng, left.data());
    render_eye(rig.right, spec, right_pose, options.supersample, options.noise,
               &rng, right.data());

    std::printf("calibration  %s\n", options.calibration.c_str());
    std::printf("board        %dx%d inner corners, %.1f mm squares\n",
                spec.columns, spec.rows, options.square_mm);
    std::printf("pose         theta %.1f deg  distance %.3f m  tilt %.1f  "
                "roll %.1f\n",
                options.theta_deg, options.distance_m, options.tilt_deg,
                options.roll_deg);
    std::printf("baseline     %.1f mm, %.2f deg\n",
                rig.right_translation_m.norm() * 1000.0,
                Eigen::AngleAxisd(rig.right_rotation).angle() * kDegrees);

    std::ofstream output(options.output, std::ios::binary);
    if (!output) {
        std::fprintf(stderr, "cannot write %s\n", options.output.c_str());
        return 1;
    }

    hand_pointer::DatasetWriter writer(output);
    hand_pointer::DatasetFrame frame;
    const std::int64_t frame_ns = 1000000000LL / 45;  // 45 fps, the delivered rate
    for (int index = 0; index < options.frames; ++index) {
        const bool bright = index % kBrightEvery == 0;
        std::fill(frame.payload.begin(), frame.payload.end(), 0);
        for (int row = 0; row < hand_pointer::kCameraHeight; ++row) {
            auto* destination = frame.payload.data() +
                                static_cast<std::size_t>(row) *
                                    hand_pointer::kMetadataWidth;
            std::memcpy(destination,
                        left.data() + static_cast<std::size_t>(row) *
                                          hand_pointer::kCameraStride,
                        hand_pointer::kCameraWidth);
            std::memcpy(destination + hand_pointer::kCameraWidth,
                        right.data() + static_cast<std::size_t>(row) *
                                           hand_pointer::kCameraStride,
                        hand_pointer::kCameraWidth);
        }
        // The trailer is dead in the file format; the header carries the values
        // the checker reads, so leave it zeroed rather than fake a timestamp.

        frame.frame_number = static_cast<std::uint64_t>(index);
        frame.device_timestamp_ns = static_cast<std::int64_t>(index) * frame_ns;
        frame.uvc_timestamp_ns = frame.device_timestamp_ns;
        frame.exposure_us = bright ? kBrightExposureUs : kIrExposureUs;
        frame.a_frame_flag = bright ? 0 : 1;

        if (!writer.write(frame, &error)) {
            std::fprintf(stderr, "write failed: %s\n", error.c_str());
            return 1;
        }
    }
    output.close();

    std::printf("wrote        %s  (%d frames, %d bright)\n",
                options.output.c_str(), options.frames,
                (options.frames + kBrightEvery - 1) / kBrightEvery);
    return 0;
}
