#include "hand_pointer/board_indexing.h"

#include <algorithm>
#include <cmath>

#include <Eigen/Geometry>

namespace hand_pointer {
namespace {

const Eigen::Matrix3d kBoardHalfTurn =
    (Eigen::Matrix3d() << -1.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 1.0).finished();
// A column mirror, (i,j) -> (columns-1-i, j), is a reflection on the plane and a
// half turn about the in-plane y axis in space; a row mirror is the same about
// the x axis. Only the in-plane versions are rotations, so those are what a pose
// can carry.
const Eigen::Matrix3d kColumnMirror =
    (Eigen::Matrix3d() << -1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, -1.0).finished();
const Eigen::Matrix3d kRowMirror =
    (Eigen::Matrix3d() << 1.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, -1.0).finished();

BoardReading relate(const Eigen::Matrix3d& left_rotation,
                    const Eigen::Vector3d& left_translation_m,
                    const Eigen::Matrix3d& right_rotation,
                    const Eigen::Vector3d& right_translation_m) {
    BoardReading reading;
    reading.left_rotation = left_rotation;
    reading.left_translation_m = left_translation_m;
    reading.right_rotation = right_rotation;
    reading.right_translation_m = right_translation_m;
    reading.rotation = right_rotation * left_rotation.transpose();
    reading.translation_m = right_translation_m - reading.rotation * left_translation_m;
    return reading;
}

double rotation_between_deg(const Eigen::Matrix3d& a, const Eigen::Matrix3d& b) {
    return Eigen::AngleAxisd(a.transpose() * b).angle() * 180.0 / M_PI;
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
        sum.coeffs() += (reference.dot(quaternion) < 0.0 ? -1.0 : 1.0) *
                        quaternion.coeffs();
    }
    sum.normalize();
    return sum.toRotationMatrix();
}

}  // namespace

std::array<BoardReading, kBoardReadings> read_board_placement(
    const Eigen::Matrix3d& left_rotation,
    const Eigen::Vector3d& left_translation_m,
    const Eigen::Matrix3d& right_rotation,
    const Eigen::Vector3d& right_translation_m,
    const CheckerboardSpec& spec) {
    const Eigen::Vector3d centre(0.5 * (spec.columns - 1) * spec.square_m,
                                 0.5 * (spec.rows - 1) * spec.square_m, 0.0);

    std::array<BoardReading, kBoardReadings> readings;
    readings[0] = relate(left_rotation, left_translation_m, right_rotation,
                         right_translation_m);
    // A relabelled pose of a board whose origin sits on a corner is at
    // t + 2*R*(shift to the point the relabelling is about): undoing that on
    // either eye is what these readings say. The shift is the board centre for
    // the half turn, and the centre line's offset for a mirror.
    const Eigen::Vector3d column_shift(centre.x(), 0.0, 0.0);
    const Eigen::Vector3d row_shift(0.0, centre.y(), 0.0);
    readings[1] = relate(left_rotation, left_translation_m,
                         right_rotation * kBoardHalfTurn,
                         right_translation_m + 2.0 * right_rotation * centre);
    readings[2] = relate(left_rotation, left_translation_m,
                         right_rotation * kColumnMirror,
                         right_translation_m + 2.0 * right_rotation * column_shift);
    readings[3] = relate(left_rotation, left_translation_m,
                         right_rotation * kRowMirror,
                         right_translation_m + 2.0 * right_rotation * row_shift);
    return readings;
}

BoardScatter scatter_board_readings(const std::vector<BoardReading>& chosen) {
    BoardScatter scatter;
    if (chosen.empty()) {
        return scatter;
    }
    std::vector<Eigen::Matrix3d> rotations;
    std::vector<Eigen::Vector3d> translations;
    rotations.reserve(chosen.size());
    translations.reserve(chosen.size());
    for (const auto& reading : chosen) {
        rotations.push_back(reading.rotation);
        translations.push_back(reading.translation_m);
    }
    const Eigen::Matrix3d mean_rotation = average_rotation(rotations);
    Eigen::Vector3d mean_translation = Eigen::Vector3d::Zero();
    for (const auto& translation : translations) {
        mean_translation += translation;
    }
    mean_translation /= static_cast<double>(translations.size());

    for (const auto& rotation : rotations) {
        scatter.rotation_deg =
            std::max(scatter.rotation_deg, rotation_between_deg(mean_rotation, rotation));
    }
    for (const auto& translation : translations) {
        scatter.translation_mm =
            std::max(scatter.translation_mm,
                     (translation - mean_translation).norm() * 1000.0);
    }
    return scatter;
}

std::vector<int> choose_board_readings(
    const std::vector<std::array<BoardReading, kBoardReadings>>& readings,
    BoardScatter* spread) {
    std::vector<int> picks(readings.size(), 0);
    if (readings.empty() || readings.size() > 8) {
        if (spread != nullptr) {
            *spread = BoardScatter{};
        }
        return picks;
    }

    unsigned combinations = 1u;
    for (std::size_t index = 0; index < readings.size(); ++index) {
        combinations *= static_cast<unsigned>(kBoardReadings);
    }

    unsigned best_mask = 0u;
    BoardScatter best;
    for (unsigned mask = 0u; mask < combinations; ++mask) {
        // One base-3 digit per placement. Taking the same digit everywhere is
        // the mistake this loop invites, so the divisor walks with the index.
        std::vector<BoardReading> chosen;
        chosen.reserve(readings.size());
        int divisor = 1;
        for (std::size_t index = 0; index < readings.size(); ++index) {
            const int pick =
                static_cast<int>((mask / static_cast<unsigned>(divisor)) % kBoardReadings);
            divisor *= kBoardReadings;
            chosen.push_back(readings[index][static_cast<std::size_t>(pick)]);
        }
        const BoardScatter candidate = scatter_board_readings(chosen);
        const bool better =
            mask == 0u || candidate.rotation_deg < best.rotation_deg - 1e-6 ||
            (std::abs(candidate.rotation_deg - best.rotation_deg) <= 1e-6 &&
             candidate.translation_mm < best.translation_mm);
        if (better) {
            best = candidate;
            best_mask = mask;
        }
    }

    int divisor = 1;
    for (std::size_t index = 0; index < readings.size(); ++index) {
        picks[index] =
            static_cast<int>((best_mask / static_cast<unsigned>(divisor)) % kBoardReadings);
        divisor *= kBoardReadings;
    }
    if (spread != nullptr) {
        *spread = best;
    }
    return picks;
}

BoardReading mean_board_reading(const std::vector<BoardReading>& chosen) {
    BoardReading mean;
    if (chosen.empty()) {
        return mean;
    }
    std::vector<Eigen::Matrix3d> rotations;
    rotations.reserve(chosen.size());
    Eigen::Vector3d translation_sum = Eigen::Vector3d::Zero();
    for (const auto& reading : chosen) {
        rotations.push_back(reading.rotation);
        translation_sum += reading.translation_m;
    }
    mean.rotation = average_rotation(rotations);
    mean.translation_m = translation_sum / static_cast<double>(chosen.size());
    return mean;
}

BoardResolution resolve_board_readings(
    const std::vector<std::array<BoardReading, kBoardReadings>>& readings,
    double max_deviation_deg, int min_kept) {
    BoardResolution resolution;
    resolution.picks.assign(readings.size(), -1);
    for (std::size_t index = 0; index < readings.size(); ++index) {
        resolution.kept.push_back(static_cast<int>(index));
    }
    const int floor_kept = std::max(2, min_kept);
    while (true) {
        std::vector<std::array<BoardReading, kBoardReadings>> subset;
        subset.reserve(resolution.kept.size());
        for (const int index : resolution.kept) {
            subset.push_back(readings[static_cast<std::size_t>(index)]);
        }
        BoardScatter spread;
        const std::vector<int> picks = choose_board_readings(subset, &spread);
        resolution.spread = spread;

        std::vector<BoardReading> chosen;
        chosen.reserve(subset.size());
        for (std::size_t index = 0; index < subset.size(); ++index) {
            chosen.push_back(subset[index][static_cast<std::size_t>(picks[index])]);
        }
        const BoardReading mean = mean_board_reading(chosen);

        double worst_deg = 0.0;
        std::size_t worst = 0;
        for (std::size_t index = 0; index < chosen.size(); ++index) {
            const double deg = rotation_between_deg(mean.rotation, chosen[index].rotation);
            if (deg > worst_deg) {
                worst_deg = deg;
                worst = index;
            }
        }

        if (worst_deg <= max_deviation_deg ||
            static_cast<int>(resolution.kept.size()) <= floor_kept) {
            resolution.picks.assign(readings.size(), -1);
            for (std::size_t index = 0; index < resolution.kept.size(); ++index) {
                resolution.picks[static_cast<std::size_t>(resolution.kept[index])] =
                    picks[index];
            }
            return resolution;
        }
        resolution.kept.erase(resolution.kept.begin() +
                              static_cast<std::ptrdiff_t>(worst));
    }
}

}  // namespace hand_pointer
