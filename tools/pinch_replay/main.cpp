// Replays a recorded per-frame gap track through PinchStateMachine.
//
// The Python pipeline is the reference implementation for pinch detection, and
// the C++ state machine is a second implementation of the same rules. Two
// implementations of one rule set drift silently, so this tool exists to make
// the comparison mechanical:
//
//   python3 -m tools.hand_tracking CAPTURE.hvrds --gaps-out /tmp/hand7.gaps
//   hand-pointer-pinch-replay /tmp/hand7.gaps
//   grep -o '"reason": "pressed[^"]*", "i": [0-9]*' ...   # or read the trace
//
// The file is one frame per line: `frame gap_mm ray_gap_mm extension`, with
// `nan` for "not measured". Printed output is the press and release frames, in
// the same numbering the trace uses, so the two can be diffed directly.

#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <Eigen/Core>

#include "hand_pointer/pinch_state_machine.h"

namespace {

constexpr double kSyntheticPalmWidthM = 0.08;

double parse(const std::string& token) {
    return token == "nan" ? std::nan("") : std::stod(token);
}

// The state machine reads three numbers off an observation: the 3D gap, the
// index ray mismatch, and the index reach divided by the palm width. Rebuild an
// observation that carries exactly those.
hand_pointer::HandObservation observation(double gap_mm,
                                          double ray_gap_mm,
                                          double extension) {
    hand_pointer::HandObservation value;
    if (!std::isfinite(gap_mm)) {
        return value;  // no stereo pair: `found` stays false
    }
    const double reach_m = extension * kSyntheticPalmWidthM;
    value.found = true;
    value.wrist.position_m = Eigen::Vector3d(0.0, 0.0, 0.30);
    value.index_tip.position_m = Eigen::Vector3d(0.0, 0.0, 0.30 - reach_m);
    value.thumb_tip.position_m =
        value.index_tip.position_m + Eigen::Vector3d(gap_mm * 1e-3, 0.0, 0.0);
    value.quality.palm_measured = true;
    value.quality.palm_width_m = kSyntheticPalmWidthM;
    value.quality.rays_measured = std::isfinite(ray_gap_mm);
    value.quality.index_ray_gap_m =
        value.quality.rays_measured ? ray_gap_mm * 1e-3 : 0.0;
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: hand-pointer-pinch-replay <gaps.txt>\n";
        return 2;
    }
    std::ifstream input(argv[1]);
    if (!input) {
        std::cerr << "cannot open " << argv[1] << '\n';
        return 1;
    }

    hand_pointer::PinchStateMachine pinch;
    std::vector<int> presses;
    std::vector<int> releases;
    std::string line;
    int frames = 0;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        int frame = 0;
        std::string gap_token;
        std::string ray_token;
        std::string extension_token;
        if (!(fields >> frame >> gap_token >> ray_token >> extension_token)) {
            continue;
        }
        ++frames;
        const auto event = pinch.update(observation(
            parse(gap_token), parse(ray_token), parse(extension_token)));
        if (event.pressed) {
            presses.push_back(frame);
        }
        if (event.released) {
            releases.push_back(frame);
        }
    }

    std::cout << "frames=" << frames << '\n' << "presses";
    for (const int frame : presses) {
        std::cout << ' ' << frame;
    }
    std::cout << '\n' << "releases";
    for (const int frame : releases) {
        std::cout << ' ' << frame;
    }
    std::cout << '\n';
    return 0;
}
