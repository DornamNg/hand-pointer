#include "hand_pointer/camera_calibration.h"

#include <algorithm>

namespace hand_pointer {

Eigen::Vector2d project_pixel(const PinholeCamera& camera,
                              const Eigen::Vector3d& camera_point_m) {
    const Eigen::Vector3d pixel =
        camera.intrinsics * camera_point_m / camera_point_m.z();
    return pixel.head<2>();
}

Eigen::Vector2d distort_pixel(const PinholeCamera& camera,
                              const Eigen::Vector2d& ideal_pixel) {
    const double fx = camera.intrinsics(0, 0);
    const double fy = camera.intrinsics(1, 1);
    const double cx = camera.intrinsics(0, 2);
    const double cy = camera.intrinsics(1, 2);
    const double x = (ideal_pixel.x() - cx) / fx;
    const double y = (ideal_pixel.y() - cy) / fy;
    const double k1 = camera.distortion(0);
    const double k2 = camera.distortion(1);
    const double p1 = camera.distortion(2);
    const double p2 = camera.distortion(3);
    const double k3 = camera.distortion(4);
    const double r2 = x * x + y * y;
    const double radial =
        1.0 + k1 * r2 + k2 * r2 * r2 + k3 * r2 * r2 * r2;
    const double x_distorted =
        x * radial + 2.0 * p1 * x * y + p2 * (r2 + 2.0 * x * x);
    const double y_distorted =
        y * radial + p1 * (r2 + 2.0 * y * y) + 2.0 * p2 * x * y;
    return {fx * x_distorted + cx, fy * y_distorted + cy};
}

Eigen::Vector2d undistort_pixel(const PinholeCamera& camera,
                                const Eigen::Vector2d& distorted_pixel) {
    const double fx = camera.intrinsics(0, 0);
    const double fy = camera.intrinsics(1, 1);
    const double cx = camera.intrinsics(0, 2);
    const double cy = camera.intrinsics(1, 2);
    const double xd = (distorted_pixel.x() - cx) / fx;
    const double yd = (distorted_pixel.y() - cy) / fy;
    const double k1 = camera.distortion(0);
    const double k2 = camera.distortion(1);
    const double p1 = camera.distortion(2);
    const double p2 = camera.distortion(3);
    const double k3 = camera.distortion(4);

    double x = xd;
    double y = yd;
    for (int iteration = 0; iteration < 10; ++iteration) {
        const double r2 = x * x + y * y;
        const double radial =
            1.0 + k1 * r2 + k2 * r2 * r2 + k3 * r2 * r2 * r2;
        if (std::abs(radial) < 1e-12) {
            break;
        }
        const double tangential_x = 2.0 * p1 * x * y +
                                    p2 * (r2 + 2.0 * x * x);
        const double tangential_y = p1 * (r2 + 2.0 * y * y) +
                                    2.0 * p2 * x * y;
        x = (xd - tangential_x) / radial;
        y = (yd - tangential_y) / radial;
    }
    return {fx * x + cx, fy * y + cy};
}

}  // namespace hand_pointer
