#pragma once

#include <cstdint>

#include "hand_pointer/hand_observation.h"
#include "hand_pointer/pinch_state_machine.h"

namespace hand_pointer {

struct PointerSample {
    bool tracked = false;
    Eigen::Vector3d aim_origin_m = Eigen::Vector3d::Zero();
    Eigen::Vector3d aim_forward = Eigen::Vector3d(0.0, 0.0, -1.0);
    bool select_pressed = false;
    bool select_released = false;
    std::int64_t timestamp_ns = 0;
};

struct PointerMapperConfig {
    std::int64_t max_sample_age_ns = 100'000'000;
    double minimum_hand_length_m = 0.005;
};

class PointerMapper {
public:
    explicit PointerMapper(PointerMapperConfig config = {});

    PointerSample map(const HandObservation& observation,
                      std::int64_t now_ns,
                      const PinchEvent& pinch) const;

private:
    PointerMapperConfig config_;
};

}  // namespace hand_pointer
