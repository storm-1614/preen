#include "preen/disk_sources.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>

int main() {
    using namespace preen;
    setenv("HOME", "/home/fixture", 1);
    setenv("XDG_CACHE_HOME", "/data/cache", 1);
    setenv("XDG_DATA_HOME", "relative-data", 1);
    const auto sources = discover_disk_sources([](auto, bool interactive) {
        return CommandOutput{interactive ? 1 : 0, "/var/cache/pacman/pkg/\n/data/pkg\n"};
    });

    const auto includes = [&](DiskCategory category, const std::filesystem::path& path) {
        return std::ranges::any_of(sources, [&](const DiskSource& source) {
            return source.category == category && source.root == path;
        });
    };
    if (!includes(DiskCategory::application_cache, "/data/cache") ||
        !includes(DiskCategory::package_cache, "/var/cache/pacman/pkg") ||
        !includes(DiskCategory::package_cache, "/data/pkg") ||
        !includes(DiskCategory::system_logs, "/var/log") ||
        !includes(DiskCategory::temporary_files, "/var/tmp") ||
        !includes(DiskCategory::trash, "/home/fixture/.local/share/Trash")) {
        std::cerr << "expected standard analysis roots and XDG path handling\n";
        return 1;
    }
}
