#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "hand_pointer/hand_backend.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

class FakeDetector final : public hand_pointer::SingleViewHandDetector {
public:
    explicit FakeDetector(const std::uint8_t* expected_first_byte,
                          int candidate_count)
        : expected_first_byte_(expected_first_byte),
          candidate_count_(candidate_count) {}

    bool detect(const std::uint8_t* y8,
                int width,
                int height,
                int stride,
                std::int64_t timestamp_ns,
                std::vector<hand_pointer::HandCandidate>* candidates,
                std::string* error) override {
        ++calls;
        saw_expected_image = y8 != nullptr &&
                             y8[0] == *expected_first_byte_;
        saw_dimensions = width == 640 && height == 480 && stride == 640;
        seen_timestamp = timestamp_ns;
        candidates->resize(candidate_count_);
        for (int index = 0; index < candidate_count_; ++index) {
            (*candidates)[index].found = true;
            (*candidates)[index].side = hand_pointer::HandSide::kRight;
            (*candidates)[index].confidence = 0.8;
        }
        if (error != nullptr) {
            error->clear();
        }
        return true;
    }

    int calls = 0;
    bool saw_expected_image = false;
    bool saw_dimensions = false;
    std::int64_t seen_timestamp = 0;

private:
    const std::uint8_t* expected_first_byte_;
    int candidate_count_;
};

void test_two_independent_instances_receive_their_own_view() {
    hand_pointer::StereoImage image;
    image.left.fill(0x31);
    image.right.fill(0x82);
    image.device_timestamp_ns = 123456789;

    const std::uint8_t left_marker = 0x31;
    const std::uint8_t right_marker = 0x82;
    auto left = std::make_unique<FakeDetector>(&left_marker, 2);
    auto right = std::make_unique<FakeDetector>(&right_marker, 1);
    auto* left_observer = left.get();
    auto* right_observer = right.get();

    hand_pointer::StereoHandBackend backend(std::move(left),
                                            std::move(right));
    std::vector<hand_pointer::HandCandidate> left_candidates;
    std::vector<hand_pointer::HandCandidate> right_candidates;
    std::string error;
    check(backend.process(image, &left_candidates, &right_candidates, &error),
          "stereo backend processes a valid frame");
    check(left_observer->calls == 1,
          "left instance is called exactly once");
    check(right_observer->calls == 1,
          "right instance is called exactly once");
    check(left_observer->saw_expected_image,
          "left instance receives the left image");
    check(right_observer->saw_expected_image,
          "right instance receives the right image");
    check(left_observer->saw_dimensions && right_observer->saw_dimensions,
          "both instances receive 640x480 stride 640");
    check(left_observer->seen_timestamp == image.device_timestamp_ns &&
              right_observer->seen_timestamp == image.device_timestamp_ns,
          "both instances receive the same timestamp");
    check(left_candidates.size() == 2 && right_candidates.size() == 1,
          "candidate outputs remain isolated by view");
}

}  // namespace

int main() {
    test_two_independent_instances_receive_their_own_view();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "hand backend contract tests passed\n";
    return 0;
}
