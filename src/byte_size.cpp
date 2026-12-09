#include "preen/byte_size.hpp"

#include <array>
#include <string_view>

namespace preen {

std::string format_bytes(std::uint64_t bytes) {
    constexpr std::array<std::string_view, 7> units{" B", " KB", " MB", " GB", " TB", " PB", " EB"};
    if (bytes < 1000) {
        return std::to_string(bytes) + " B";
    }

    std::size_t unit = 1;
    std::uint64_t divisor = 1000;
    while (unit + 1 < units.size() && bytes / divisor >= 1000) {
        ++unit;
        divisor *= 1000;
    }

    // Round to hundredths without multiplying the full byte count.
    const auto rounding_step = divisor / 100;
    auto hundredths = (bytes / divisor) * 100 + (bytes % divisor + rounding_step / 2) / rounding_step;
    if (hundredths == 100000 && unit + 1 < units.size()) {
        hundredths = 100;
        ++unit;
    }

    auto text = std::to_string(hundredths / 100);
    const auto fraction = hundredths % 100;
    if (fraction != 0) {
        text += '.';
        text += static_cast<char>('0' + fraction / 10);
        if (fraction % 10 != 0) {
            text += static_cast<char>('0' + fraction % 10);
        }
    }
    text += units[unit];
    return text;
}

}  // namespace preen
