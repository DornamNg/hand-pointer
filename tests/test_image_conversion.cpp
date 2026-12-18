#include <array>
#include <cstdint>
#include <iostream>
#include <string_view>

#include "hand_pointer/image_conversion.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_y8_is_replicated_into_rgb_rows() {
    const std::array<std::uint8_t, 8> source = {
        1, 2, 99, 99,
        3, 4, 99, 99,
    };
    std::array<std::uint8_t, 18> rgb{};
    hand_pointer::y8_to_rgb(source.data(), 2, 2, 4, rgb.data(), 9);

    const std::array<std::uint8_t, 18> expected = {
        1, 1, 1, 2, 2, 2, 0, 0, 0,
        3, 3, 3, 4, 4, 4, 0, 0, 0,
    };
    check(rgb == expected, "Y8 values are replicated to RGB rows");
}

}  // namespace

int main() {
    test_y8_is_replicated_into_rgb_rows();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "image conversion tests passed\n";
    return 0;
}
