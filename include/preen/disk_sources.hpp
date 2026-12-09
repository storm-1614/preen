#pragma once

#include "preen/pacman_cleanup.hpp"

namespace preen {

enum class DiskCategory { directory, application_cache, package_cache, system_logs, temporary_files, trash };

struct DiskSource {
    DiskCategory category;
    std::filesystem::path root;
};

[[nodiscard]] std::vector<DiskSource> discover_disk_sources(const PacmanRunner& run = run_pacman_command);

}  // namespace preen
