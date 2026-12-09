#include "preen/byte_size.hpp"

#include <iostream>
#include <limits>
#include <string_view>

int main() {
    struct Case {
        std::uint64_t bytes;
        std::string_view expected;
    };
    constexpr Case cases[] = {
        {0, "0 B"},
        {999, "999 B"},
        {1000, "1 KB"},
        {1024, "1.02 KB"},
        {1500, "1.5 KB"},
        {999994, "999.99 KB"},
        {999995, "1 MB"},
        {1203040, "1.2 MB"},
        {53876543210, "53.88 GB"},
        {std::numeric_limits<std::uint64_t>::max(), "18.45 EB"},
    };
    for (const auto& example : cases) {
        const auto result = preen::format_bytes(example.bytes);
        if (result != example.expected) {
            std::cerr << example.bytes << ": expected " << example.expected << ", got " << result << '\n';
            return 1;
        }
    }
}
