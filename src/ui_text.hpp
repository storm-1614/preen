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

inline constexpr std::size_t size_column_width = 10;

inline std::string size_column(std::uint64_t bytes) {
    auto text = format_bytes(bytes);
    if (text.size() < size_column_width) {
        text.insert(0, size_column_width - text.size(), ' ');
    }
    return text;
}

// Shared columns for the storage overview. The usage cell reserves room for
// the partial-read marker so rows keep the same width whether or not it is
// shown, and the category column starts at the same offset in the header.
inline constexpr std::size_t overview_prefix_width = 2;
inline constexpr std::size_t overview_usage_width = size_column_width + 2;
inline constexpr std::size_t overview_gap_width = 2;
inline constexpr std::size_t overview_text_column =
    overview_prefix_width + overview_usage_width + overview_gap_width;

inline std::string overview_usage_column(std::uint64_t bytes, bool partial) {
    auto text = size_column(bytes);
    text += partial ? " *" : "  ";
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
    case DiskCategory::system_cache:
        return tr("source.system_cache");
    case DiskCategory::system_logs:
        return tr("source.system_logs");
    case DiskCategory::temporary_files:
        return tr("source.temporary_files");
    case DiskCategory::trash:
        return tr("source.trash");
    }
    return {};
}

inline std::string_view source_label(const DiskSource& source) {
    if (source.category == DiskCategory::package_cache && source.package_backend == PackageBackend::apt) {
        return tr("apt.cache_title");
    }
    return source.label.empty() ? source_label(source.category) : std::string_view(source.label);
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
