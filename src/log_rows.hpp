#pragma once

#include "preen/log_cleanup.hpp"
#include "ui_text.hpp"

#include <utility>

namespace preen::ui {

struct LogRow {
    std::string text;
    bool error;
};

inline std::size_t log_row_count(const LogPlan& plan) {
    return plan.files.size() + static_cast<std::size_t>(plan.clipse_images.has_value());
}

inline LogRow log_row(const LogPlan& plan, std::size_t index) {
    if (index == plan.files.size()) {
        const auto& images = *plan.clipse_images;
        // Modification time and total directory size do not describe this group.
        std::string text(16 + 2 + size_column_width + 2, ' ');
        text += size_column(images.bytes) + "  tmp_files/  ";
        text += trf("log.clipboard_image_count", plan.image_count());
        text += "  " + trf("log.fixed_retention", images.retention_days);
        if (!images.error.empty()) {
            text += "  (" + images.error + ")";
        }
        return {std::move(text), !images.error.empty()};
    }

    const auto& file = plan.files[index];
    std::string text = time_column(file.modified_at) + "  " + size_column(file.bytes) + "  " +
                       size_column(file.reclaimable_bytes) + "  ";
    if (file.rule.retention_days) {
        text += trf("log.fixed_retention", *file.rule.retention_days) + " ";
    }
    text += file.path.native();
    if (!file.error.empty()) {
        text += "  (" + file.error + ")";
    }
    return {std::move(text), !file.error.empty()};
}

}  // namespace preen::ui
