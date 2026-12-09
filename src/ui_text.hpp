#pragma once

#include "preen/byte_size.hpp"
#include "preen/cache_cleanup.hpp"
#include "preen/disk_sources.hpp"
#include "preen/i18n.hpp"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

namespace preen::ui {

inline std::string size_column(std::uint64_t bytes) {
    constexpr std::size_t width = 10;
    auto text = format_bytes(bytes);
    if (text.size() < width) {
        text.insert(0, width - text.size(), ' ');
    }
    return text;
}

inline std::string time_column(std::time_t time) {
    std::tm local{};
    if (localtime_r(&time, &local) == nullptr) {
        return {};
    }
    char buffer[32];
    if (std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M", &local) == 0) {
        return {};
    }
    return buffer;
}

inline std::string_view source_label(DiskCategory category) {
    switch (category) {
    case DiskCategory::directory:
        return tr("source.directory");
    case DiskCategory::application_cache:
        return tr("source.application_cache");
    case DiskCategory::package_cache:
        return tr("source.package_cache");
    case DiskCategory::system_logs:
        return tr("source.system_logs");
    case DiskCategory::temporary_files:
        return tr("source.temporary_files");
    case DiskCategory::trash:
        return tr("source.trash");
    }
    return {};
}

inline std::string_view cleanup_outcome_label(CleanupState state) {
    switch (state) {
    case CleanupState::removed:
        return tr("cleanup.removed");
    case CleanupState::skipped:
        return tr("cleanup.skipped");
    case CleanupState::failed:
        return tr("cleanup.failed");
    }
    return {};
}

}  // namespace preen::ui
