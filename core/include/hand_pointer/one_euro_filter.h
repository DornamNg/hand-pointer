#pragma once

#include <cstdint>

#include <Eigen/Core>

namespace hand_pointer {

struct OneEuroFilterConfig {
    /// Minimum cutoff for the image-plane axes (x, y).
    double min_cutoff_hz = 1.0;
    double beta = 0.05;
    double derivative_cutoff_hz = 1.0;
    /// Minimum cutoff for the depth axis (z, along the optical axis).
    ///
    /// Gate 1 found aim jitter is dominated by depth noise: on clip 02 at 52 cm
    /// the 3D aim RMS was 0.431 deg while the x/y-only aim was 0.105 deg.
    /// Smoothing only z (0.15 Hz vs 1.0 Hz for x/y) cuts group A static aim
    /// RMS to 0.140-0.229 deg while costing only 1.18x motion deviation.
    double depth_min_cutoff_hz = 0.15;
};

class OneEuroFilter3 {
public:
    explicit OneEuroFilter3(OneEuroFilterConfig config = {});

    Eigen::Vector3d filter(const Eigen::Vector3d& sample,
                           std::int64_t timestamp_ns);
    void reset();

private:
    OneEuroFilterConfig config_;
    bool initialized_ = false;
    std::int64_t previous_timestamp_ns_ = 0;
    Eigen::Vector3d previous_value_ = Eigen::Vector3d::Zero();
    Eigen::Vector3d previous_derivative_ = Eigen::Vector3d::Zero();
};

}  // namespace hand_pointer
