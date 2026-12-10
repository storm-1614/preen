#include "preen/disk_sources.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include <unistd.h>

namespace {

namespace fs = std::filesystem;

struct Fixture {
    fs::path root;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-disc-sources-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        root = pattern;
    }

    ~Fixture() {
        std::error_code error;
        fs::remove_all(root, error);
    }
};

std::string escaped_mount(const fs::path& path) {
    std::string field = path.native();
    std::string escaped;
    for (const char character : field) {
        if (character == ' ') {
            escaped += "\\040";
        } else {
            escaped += character;
        }
    }
    return escaped;
}

}  // namespace

int main() {
    using namespace preen;
    setenv("HOME", "/home/fixture", 1);
    setenv("XDG_CACHE_HOME", "/data/cache", 1);
    setenv("XDG_DATA_HOME", "relative-data", 1);
    setenv("PREEN_MOUNTS_FILE", "/nonexistent/preen-mounts", 1);
    const auto sources = discover_disk_sources([](auto, bool interactive) {
        return CommandOutput{interactive ? 1 : 0, "/var/cache/pacman/pkg/\n/data/pkg\n"};
    }, PackageBackend::pacman);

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

    Fixture fixture;
    const auto uid = std::to_string(geteuid());
    const auto home_data = fixture.root / "home-data";
    const auto home_trash = home_data / "Trash";
    fs::create_directories(home_trash / "files");
    fs::create_directories(home_trash / "info");

    const auto owned_volume = fixture.root / "volume with space";
    const auto owned_trash = owned_volume / (".Trash-" + uid);
    fs::create_directories(owned_trash / "files");
    fs::create_directories(owned_trash / "info");

    const auto shared_volume = fixture.root / "shared";
    const auto shared_root = shared_volume / ".Trash";
    const auto shared_trash = shared_root / uid;
    fs::create_directories(shared_trash / "files");
    fs::create_directories(shared_trash / "info");
    fs::permissions(shared_root, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                     fs::perms::others_read | fs::perms::others_exec |
                                     fs::perms::sticky_bit);

    const auto fallback_volume = fixture.root / "fallback";
    fs::create_directories(fallback_volume / ".Trash");
    const auto fallback_trash = fallback_volume / (".Trash-" + uid);
    fs::create_directories(fallback_trash / "files");
    fs::create_directories(fallback_trash / "info");

    const auto empty_volume = fixture.root / "empty";
    fs::create_directories(empty_volume);

    const auto mounts = fixture.root / "mounts";
    {
        std::ofstream out(mounts);
        out << "/dev/sda1 " << escaped_mount(owned_volume) << " ext4 rw 0 0\n";
        out << "/dev/sdb1 " << escaped_mount(shared_volume) << " ext4 rw 0 0\n";
        out << "/dev/sdc1 " << escaped_mount(fallback_volume) << " ext4 rw 0 0\n";
        out << "/dev/sdd1 " << escaped_mount(empty_volume) << " ext4 rw 0 0\n";
        out << "overlay " << escaped_mount(shared_volume) << " overlay rw 0 0\n";
    }

    setenv("XDG_DATA_HOME", home_data.c_str(), 1);
    const auto roots = discover_trash_roots(mounts);
    const auto contains = [&](const fs::path& path) {
        return std::ranges::any_of(roots, [&](const TrashRoot& root) { return root.root == path; });
    };
    if (roots.size() != 4 || !roots.front().home || roots.front().root != home_trash ||
        !contains(owned_trash) || !contains(shared_trash) || !contains(fallback_trash) ||
        contains(empty_volume / (".Trash-" + uid))) {
        std::cerr << "expected the home trash and three volume trash directories\n";
        return 1;
    }
    if (!roots.front().mount.empty() ||
        !std::ranges::any_of(roots, [&](const TrashRoot& root) {
            return root.root == shared_trash && root.mount == shared_volume && !root.home;
        })) {
        std::cerr << "expected volume metadata on per-volume trash roots\n";
        return 1;
    }

    setenv("PREEN_MOUNTS_FILE", mounts.c_str(), 1);
    if (discover_trash_roots().size() != roots.size()) {
        std::cerr << "expected PREEN_MOUNTS_FILE to override the system mount table\n";
        return 1;
    }

    const auto aggregated = discover_disk_sources([](auto, bool interactive) {
        return CommandOutput{interactive ? 1 : 0, ""};
    }, PackageBackend::pacman);
    const auto trash_source = std::ranges::find_if(aggregated, [](const DiskSource& source) {
        return source.category == DiskCategory::trash;
    });
    if (trash_source == aggregated.end() || trash_source->root != home_trash ||
        trash_source->roots.size() != roots.size() ||
        !std::ranges::any_of(trash_source->roots, [&](const fs::path& path) {
            return path == owned_trash;
        })) {
        std::cerr << "expected the overview trash row to aggregate every trash root\n";
        return 1;
    }
}
