#include "hand_pointer/one_euro_filter.h"

#include <algorithm>
#include <cmath>

namespace hand_pointer {
namespace {

double smoothing_factor(double dt_seconds, double cutoff_hz) {
    const double tau = 1.0 / (2.0 * 3.14159265358979323846 * cutoff_hz);
    return 1.0 / (1.0 + tau / dt_seconds);
}

Eigen::Vector3d filter_vector(const Eigen::Vector3d& current,
                              const Eigen::Vector3d& previous,
                              double alpha) {
    return alpha * current + (1.0 - alpha) * previous;
}

}  // namespace

OneEuroFilter3::OneEuroFilter3(OneEuroFilterConfig config)
    : config_(config) {}

Eigen::Vector3d OneEuroFilter3::filter(const Eigen::Vector3d& sample,
                                       std::int64_t timestamp_ns) {
    if (!initialized_) {
        initialized_ = true;
        previous_timestamp_ns_ = timestamp_ns;
        previous_value_ = sample;
        previous_derivative_.setZero();
        return sample;
    }
    if (timestamp_ns <= previous_timestamp_ns_) {
        return previous_value_;
    }

    const double dt_seconds =
        static_cast<double>(timestamp_ns - previous_timestamp_ns_) /
        1'000'000'000.0;
    const Eigen::Vector3d raw_derivative =
        (sample - previous_value_) / dt_seconds;
    const double derivative_alpha =
        smoothing_factor(dt_seconds, config_.derivative_cutoff_hz);
    const Eigen::Vector3d derivative =
        filter_vector(raw_derivative, previous_derivative_, derivative_alpha);

    Eigen::Vector3d filtered;
    for (int axis = 0; axis < 3; ++axis) {
        const double base_cutoff =
            (axis == 2) ? config_.depth_min_cutoff_hz : config_.min_cutoff_hz;
        const double cutoff =
            base_cutoff + config_.beta * std::abs(derivative[axis]);
        const double alpha = smoothing_factor(dt_seconds, cutoff);
        filtered[axis] = alpha * sample[axis] +
                         (1.0 - alpha) * previous_value_[axis];
    }

    previous_timestamp_ns_ = timestamp_ns;
    previous_value_ = filtered;
    previous_derivative_ = derivative;
    return filtered;
}

void OneEuroFilter3::reset() {
    initialized_ = false;
    previous_timestamp_ns_ = 0;
    previous_value_.setZero();
    previous_derivative_.setZero();
}

}  // namespace hand_pointer
