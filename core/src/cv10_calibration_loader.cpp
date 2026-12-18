#include "hand_pointer/cv10_calibration_loader.h"

#include <Eigen/Geometry>

#include <cmath>
#include <cstring>
#include <vector>

namespace hand_pointer {
namespace {

constexpr std::size_t kMinimumCalibrationBytes = 0x280;
constexpr std::size_t kCameraOffsets[] = {0x40, 0x170};

std::uint32_t read_u32(const std::uint8_t* bytes) {
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
        value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8);
    }
    return value;
}

std::uint64_t read_u64(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
    }
    return value;
}

float read_float(const std::uint8_t* bytes) {
    const auto bits = read_u32(bytes);
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

double read_double(const std::uint8_t* bytes) {
    const auto bits = read_u64(bytes);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool finite_camera(const PinholeCamera& camera,
                   int width,
                   int height) {
    return width == 640 && height == 480 &&
           camera.intrinsics.allFinite() &&
           camera.intrinsics(0, 0) > 0.0 &&
           camera.intrinsics(1, 1) > 0.0;
}

struct ParsedCamera {
    PinholeCamera camera;
    Eigen::Quaterniond tcm_rotation = Eigen::Quaterniond::Identity();
    Eigen::Vector3d tcm_translation_m = Eigen::Vector3d::Zero();
};

ParsedCamera parse_camera(const std::uint8_t* bytes) {
    ParsedCamera parsed;
    std::size_t offset = 1;  // camera id
    const int width = static_cast<int>(read_u32(bytes + offset));
    offset += 4;
    const int height = static_cast<int>(read_u32(bytes + offset));
    offset += 4;
    const float fps = read_float(bytes + offset);
    offset += 4;
    (void)fps;
    ++offset;  // rolling shutter mode
    offset += 8;  // readout time
    offset += 8;  // exposure shift
    offset += 8;  // camera-to-IMU delay

    const double fx = read_double(bytes + offset);
    const double fy = read_double(bytes + offset + 8);
    const double cx = read_double(bytes + offset + 16);
    const double cy = read_double(bytes + offset + 24);
    offset += 32;
    parsed.camera.intrinsics << fx, 0.0, cx,
                               0.0, fy, cy,
                               0.0, 0.0, 1.0;

    ++offset;  // needs undistortion
    parsed.camera.distortion_model = bytes[offset++];
    for (double& coefficient : parsed.camera.raw_distortion) {
        coefficient = read_double(bytes + offset);
        offset += 8;
    }
    // The kit stores the eight OpenCV coefficients in k1, k2, p1, p2,
    // k3..k6 order.
    parsed.camera.distortion << parsed.camera.raw_distortion[0],
        parsed.camera.raw_distortion[1], parsed.camera.raw_distortion[2],
        parsed.camera.raw_distortion[3], parsed.camera.raw_distortion[4];

    offset += 4;  // autofocus code
    offset += 4 * sizeof(float);  // autofocus compensation
    offset += 7 * sizeof(double);  // tracking body to camera

    // The kit stores the quaternion vector-first, (x, y, z, w), which is the
    // order its own XML dump prints; Eigen takes scalar-first. Reading these
    // four doubles as (w, x, y, z) does not fail loudly — it yields a valid,
    // unit-length rotation, 179.26 deg about (−0.38, −0.18, 0.91), and the
    // translation that follows stays correct because the field width does not
    // change. That is how it survived a whole round of "the file is wrong":
    // the board measurements independently said 50.19 deg about (0.02, −0.91,
    // −0.42), which is exactly what these four doubles say when read in the
    // order they were written. The left camera is (0, 0, 0, 1), identity here
    // and a half turn under the wrong order, so that slot agrees too.
    const double qx = read_double(bytes + offset);
    const double qy = read_double(bytes + offset + 8);
    const double qz = read_double(bytes + offset + 16);
    const double qw = read_double(bytes + offset + 24);
    offset += 32;
    parsed.tcm_rotation = Eigen::Quaterniond(qw, qx, qy, qz).normalized();
    parsed.tcm_translation_m << read_double(bytes + offset),
        read_double(bytes + offset + 8),
        read_double(bytes + offset + 16);

    if (!finite_camera(parsed.camera, width, height) ||
        !std::isfinite(parsed.tcm_rotation.w()) ||
        !parsed.tcm_translation_m.allFinite()) {
        parsed.camera.intrinsics.setZero();
    }
    return parsed;
}

}  // namespace

std::optional<StereoCalibration> parse_cv10_locator_calibration(
    const std::uint8_t* bytes,
    std::size_t size,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (bytes == nullptr || size < kMinimumCalibrationBytes) {
        if (error != nullptr) {
            *error = "truncated CV10 locator calibration";
        }
        return std::nullopt;
    }

    auto left = parse_camera(bytes + kCameraOffsets[0]);
    auto right = parse_camera(bytes + kCameraOffsets[1]);
    if (left.camera.intrinsics.isZero() || right.camera.intrinsics.isZero()) {
        if (error != nullptr) {
            *error = "invalid CV10 locator camera calibration";
        }
        return std::nullopt;
    }

    StereoCalibration calibration;
    calibration.left = left.camera;
    calibration.right = right.camera;
    calibration.right_rotation = right.tcm_rotation.toRotationMatrix();
    calibration.right_translation_m = right.tcm_translation_m;
    return calibration;
}

}  // namespace hand_pointer
