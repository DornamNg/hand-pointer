#include "hand_pointer/pointer_mapper.h"

namespace hand_pointer {

PointerMapper::PointerMapper(PointerMapperConfig config) : config_(config) {}

PointerSample PointerMapper::map(const HandObservation& observation,
                                 std::int64_t now_ns,
                                 const PinchEvent& pinch) const {
    PointerSample sample;
    sample.timestamp_ns = observation.timestamp_ns;
    sample.select_pressed = pinch.pressed;
    sample.select_released = pinch.released;

    if (!observation.found || observation.timestamp_ns <= 0 ||
        now_ns < observation.timestamp_ns ||
        now_ns - observation.timestamp_ns > config_.max_sample_age_ns) {
        return sample;
    }

    const Eigen::Vector3d forward_vector =
        observation.index_tip.position_m -
        observation.wrist.position_m;
    if (forward_vector.norm() < config_.minimum_hand_length_m) {
        return sample;
    }

    sample.tracked = true;
    sample.aim_origin_m = observation.wrist.position_m;
    sample.aim_forward = forward_vector.normalized();
    return sample;
}

}  // namespace hand_pointer
