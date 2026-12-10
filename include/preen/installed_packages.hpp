#pragma once

#include "preen/pacman_cleanup.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace preen {

inline constexpr unsigned kDefaultUnusedDays = 180;
inline constexpr unsigned kMaximumUnusedDays = 3650;

// One entry from the local package database. `last_used_at` is the most
// recent access time seen on a regular file owned by an explicitly installed
// package. It is usage evidence, not an audit trail: backup and indexing tools
// that read files can also update access times.
struct InstalledPackage {
    std::string name;
    std::string version;
    std::uint64_t installed_bytes = 0;
    std::int64_t installed_at = 0;
    std::int64_t last_used_at = 0;
    bool access_time_evidence = false;
    bool explicitly_installed = false;
    bool running = false;
    std::vector<std::string> required_by;
    bool protected_package = false;

    bool operator==(const InstalledPackage&) const = default;
};

struct InstalledSoftwareScan {
    std::vector<InstalledPackage> packages;
    // Fatal database errors. Nonempty means no package list is trustworthy.
    std::string error;
    // Individual malformed package records that were skipped.
    std::vector<std::string> issues;
    bool access_time_tracking = false;
    std::int64_t scanned_at = 0;
    PackageBackend backend = PackageBackend::pacman;
};

enum class PackageDisuseState {
    unused,
    recently_used,
    running,
    no_evidence,
    required_by_others,
    protected_package,
};

[[nodiscard]] std::string_view package_disuse_state_key(PackageDisuseState state);

struct PackageDisuse {
    InstalledPackage package;
    PackageDisuseState state = PackageDisuseState::no_evidence;

    bool operator==(const PackageDisuse&) const = default;
};

// Reads the local Pacman database and asks Pacman for the authoritative
// explicit-install set. Only explicitly installed packages have their access
// times inspected; dependencies are reported but never offered for removal.
// Packages whose executable is currently running are blocked. A zero `now`
// uses the current time. The mountinfo and proc paths are test seams;
// production callers keep the defaults.
[[nodiscard]] InstalledSoftwareScan scan_installed_software(
    const std::filesystem::path& database = "/var/lib/pacman/local",
    const std::filesystem::path& mountinfo = "/proc/self/mountinfo",
    std::int64_t now = 0, const PacmanRunner& run = run_pacman_command,
    const std::function<void(std::size_t)>& progress = {}, std::stop_token stop = {},
    const std::filesystem::path& proc = "/proc");

// Explicit packages only. The result is ordered with removable disuse
// candidates first, then by access time and name. A package that is required
// by another installed package, protected, currently running, or lacking
// access-time evidence is never classified as unused.
[[nodiscard]] std::vector<PackageDisuse> classify_installed_software(
    const InstalledSoftwareScan& scan, unsigned unused_days = kDefaultUnusedDays);

struct PackageRemovalPlan {
    unsigned unused_days = kDefaultUnusedDays;
    std::int64_t scanned_at = 0;
    PackageBackend backend = PackageBackend::pacman;
    std::vector<InstalledPackage> packages;
    std::uint64_t estimated_bytes = 0;
    std::string error;

    bool operator==(const PackageRemovalPlan&) const = default;
};

// Revalidates package names against the scan. Only explicit, unprotected,
// unrequired packages classified as unused can enter a plan.
[[nodiscard]] PackageRemovalPlan preview_package_removal(
    const InstalledSoftwareScan& scan, std::span<const std::string> names,
    unsigned unused_days = kDefaultUnusedDays);

enum class PackageRemovalState { changed, nothing_to_do, completed, failed };

struct PackageRemovalReport {
    PackageRemovalState state = PackageRemovalState::failed;
    PackageRemovalPlan refreshed;
    std::size_t removed = 0;
    std::string error;
};

// Re-reads the package database and access times before doing anything. A
// changed package set, version, dependency state, or usage evidence returns
// `changed` without running a privileged command. Removal uses the fixed
// command `sudo -- /usr/bin/pacman -R --noconfirm -- <names>`; it never uses
// recursive dependency removal and leaves Pacman's backup handling in place.
[[nodiscard]] PackageRemovalReport remove_packages(
    const PackageRemovalPlan& confirmed, const PackageCommandRunner& run = {},
    const std::filesystem::path& database = "/var/lib/pacman/local",
    const std::filesystem::path& mountinfo = "/proc/self/mountinfo",
    std::int64_t now = 0, const std::filesystem::path& proc = "/proc",
    const std::filesystem::path& apt_info = "/var/lib/dpkg/info");

// Fixed critical packages that this feature refuses to remove. Keeping the
// list small avoids pretending to know every desktop setup while still
// preventing obvious self-destruction.
[[nodiscard]] bool protected_installed_package(std::string_view name);

}  // namespace preen
