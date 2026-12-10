#include "preen/apt.hpp"
#include "preen/i18n.hpp"
#include "preen/process.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace preen {
namespace fs = std::filesystem;

bool apt_available() {
    return access("/var/lib/dpkg/status", R_OK) == 0 &&
           access("/usr/bin/apt-get", X_OK) == 0 &&
           access("/usr/bin/apt-mark", X_OK) == 0 &&
           access("/usr/bin/dpkg-query", X_OK) == 0 &&
           access("/usr/bin/dpkg", X_OK) == 0;
}

CommandOutput run_apt_command(std::span<const std::string> arguments, bool interactive) {
    const auto* term = std::getenv("TERM");
    const std::array<std::string, 3> environment{
        "PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C",
        std::string("TERM=") + (term ? term : "dumb")};
    return run_process(arguments, interactive, environment);
}

PackageCachePlan preview_apt_cache(const fs::path& root) {
    PackageCachePlan plan;
    plan.backend = PackageBackend::apt;
    plan.directories.paths = {root};
    std::error_code error;
    for (const auto& directory : {root, root / "partial"}) {
        const auto status = fs::symlink_status(directory, error);
        if (error == std::errc::no_such_file_or_directory) {
            continue;
        }
        if (error || !fs::is_directory(status)) {
            plan.error = trf("apt.cache_unreadable", directory.native());
            return plan;
        }
        fs::directory_iterator it(directory, error);
        if (directory != root && error == std::errc::permission_denied) {
            plan.partial_unreadable = true;
            continue;
        }
        for (; !error && it != fs::directory_iterator{}; it.increment(error)) {
            const auto& path = it->path();
            const auto name = path.filename();
            if (name == "lock" || name == "partial" || name == "auxfiles" || name == "lost+found") {
                continue;
            }
            struct stat info {};
            if (lstat(path.c_str(), &info) != 0) {
                error = std::error_code(errno, std::generic_category());
                break;
            }
            if (!S_ISREG(info.st_mode) && !S_ISLNK(info.st_mode)) {
                continue;
            }
            const auto bytes = S_ISREG(info.st_mode) ? static_cast<std::uint64_t>(info.st_size) : 0;
            plan.candidates.push_back({path, bytes, info.st_dev, info.st_ino,
                                  info.st_ctim.tv_sec, info.st_ctim.tv_nsec, {}});
        }
        if (error) {
            plan.error = trf("apt.cache_unreadable", directory.native());
            return plan;
        }
    }
    std::ranges::sort(plan.candidates, {}, &PackageCacheFile::path);
    return plan;
}

PackageCacheCleanupReport clean_apt_cache(const PackageCachePlan& confirmed, const PackageCommandRunner& run) {
    if (!confirmed.error.empty()) {
        return {PackageCacheCleanupState::failed, {}, 0, confirmed.error};
    }
    if (confirmed.directories.paths.size() != 1) {
        return {PackageCacheCleanupState::failed, {}, 0, tr("apt.cache_path")};
    }
    const auto& root = confirmed.directories.paths.front();
    auto current = preview_apt_cache(root);
    if (!current.error.empty()) {
        return {PackageCacheCleanupState::failed, {}, 0, current.error};
    }
    if (current.candidates != confirmed.candidates || current.partial_unreadable != confirmed.partial_unreadable) {
        return {PackageCacheCleanupState::changed, std::move(current), 0, {}};
    }
    if (current.candidates.empty() && !current.partial_unreadable) {
        return {PackageCacheCleanupState::nothing_to_do, std::move(current), 0, {}};
    }
    if (root != kAptArchives) {
        return {PackageCacheCleanupState::failed, {}, 0, tr("apt.cache_path")};
    }
    // Direct both of APT's download scopes to the archive directory so
    // cleanup never visits the package indexes or binary metadata caches.
    const std::array<std::string, 14> args{
        "/usr/bin/sudo", "--", "/usr/bin/apt-get",
        "-o", "Dir::Cache::archives=/var/cache/apt/archives/",
        "-o", "Dir::Cache::pkgcache=", "-o", "Dir::Cache::srcpkgcache=",
        "-o", "Dir::State::lists=/var/cache/apt/archives/", "-o", "Debug::NoLocking=false", "clean"};
    const auto result = run(args, true);
    auto after = preview_apt_cache(root);
    if (result.status != 0) {
        return {PackageCacheCleanupState::failed, std::move(after), 0, trf("apt.cache_exit", result.status)};
    }
    if (!after.error.empty() || std::ranges::any_of(current.candidates, [&](const auto& file) {
            return std::ranges::binary_search(after.candidates, file.path, {}, &PackageCacheFile::path);
        })) {
        auto error = after.error.empty() ? tr("apt.cache_recheck") : after.error;
        return {PackageCacheCleanupState::failed, std::move(after), 0, std::move(error)};
    }
    return {PackageCacheCleanupState::completed, std::move(after), current.candidates.size(), {}};
}

}  // namespace preen
