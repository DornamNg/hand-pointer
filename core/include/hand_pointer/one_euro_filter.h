#pragma once

#include <cstdint>

#include <Eigen/Core>

namespace hand_pointer {

struct OneEuroFilterConfig {
    double min_cutoff_hz = 1.0;
    double beta = 0.05;
    double derivative_cutoff_hz = 1.0;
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
