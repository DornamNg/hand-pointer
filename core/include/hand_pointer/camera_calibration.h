#pragma once

#include <array>

#include <Eigen/Core>

namespace hand_pointer {

struct PinholeCamera {
    Eigen::Matrix3d intrinsics = Eigen::Matrix3d::Identity();
    Eigen::Matrix<double, 5, 1> distortion =
        Eigen::Matrix<double, 5, 1>::Zero();
    std::array<double, 8> raw_distortion{};
    int distortion_model = 0;
};

struct StereoCalibration {
    PinholeCamera left;
    PinholeCamera right;
    Eigen::Matrix3d right_rotation = Eigen::Matrix3d::Identity();
    Eigen::Vector3d right_translation_m = Eigen::Vector3d::Zero();
};

Eigen::Vector2d project_pixel(const PinholeCamera& camera,
                              const Eigen::Vector3d& camera_point_m);

Eigen::Vector2d distort_pixel(const PinholeCamera& camera,
                              const Eigen::Vector2d& ideal_pixel);

Eigen::Vector2d undistort_pixel(const PinholeCamera& camera,
                                const Eigen::Vector2d& distorted_pixel);

}  // namespace hand_pointer
