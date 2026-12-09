#pragma once

#include "preen/trash.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace preen::ui {

inline std::string folded(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return result;
}

inline std::vector<std::size_t> filtered(const TrashPlan& plan, std::string_view query) {
    const auto needle = folded(query);
    std::vector<std::size_t> result;
    for (std::size_t i = 0; i < plan.items().size(); ++i) {
        const auto& item = plan.items()[i];
        if (needle.empty() || folded(item.name.native()).find(needle) != std::string::npos ||
            folded(item.original.native()).find(needle) != std::string::npos) {
            result.push_back(i);
        }
    }
    return result;
}

}  // namespace preen::ui
