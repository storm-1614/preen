#include "preen/package_manager.hpp"

#include "preen/apt.hpp"
#include "preen/i18n.hpp"

namespace preen {
namespace {

class PacmanPackageManager final : public PackageManager {
public:
    PackageCommandRunner runner() const override { return run_pacman_command; }

    PackageCacheDirectories cache_directories(const PackageCommandRunner& run) const override {
        return pacman_directories(run);
    }

    PackageCachePlan preview_cache(std::optional<PackageCachePolicy> policy,
                                   const PackageCommandRunner& run) const override {
        if (policy) {
            return preview_pacman({policy->keep, std::move(policy->packages)}, run);
        }
        return preview_pacman(run);
    }

    PackageCacheCleanupReport clean_cache(const PackageCachePlan& confirmed,
                                         const PackageCommandRunner& run) const override {
        if (confirmed.backend != PackageBackend::pacman) {
            return {PackageCacheCleanupState::failed, {}, 0, tr("source.cache_backend_mismatch")};
        }
        return clean_pacman(confirmed, run);
    }

    InstalledSoftwareScan scan_installed(const PackageScanOptions& options,
                                         const PackageCommandRunner& run) const override {
        return scan_installed_software(
            options.database.empty() ? "/var/lib/pacman/local" : options.database,
            options.mountinfo, options.now, run, options.progress, options.stop, options.proc);
    }

    std::vector<std::string> removal_arguments(std::span<const std::string> names,
                                               bool simulate) const override {
        if (simulate) {
            return {};
        }
        std::vector<std::string> args{"/usr/bin/sudo", "--", "/usr/bin/pacman", "-R",
                                      "--noconfirm", "--"};
        args.insert(args.end(), names.begin(), names.end());
        return args;
    }
};

class AptPackageManager final : public PackageManager {
public:
    PackageCommandRunner runner() const override { return run_apt_command; }

    PackageCacheDirectories cache_directories(const PackageCommandRunner&) const override {
        return {{kAptArchives}, {}};
    }

    PackageCachePlan preview_cache(std::optional<PackageCachePolicy> policy,
                                   const PackageCommandRunner&) const override {
        if (policy) {
            PackageCachePlan plan;
            plan.backend = PackageBackend::apt;
            plan.error = tr("apt.cache_policy");
            return plan;
        }
        return preview_apt_cache();
    }

    PackageCacheCleanupReport clean_cache(const PackageCachePlan& confirmed,
                                         const PackageCommandRunner& run) const override {
        if (confirmed.backend != PackageBackend::apt) {
            return {PackageCacheCleanupState::failed, {}, 0, tr("source.cache_backend_mismatch")};
        }
        return clean_apt_cache(confirmed, run);
    }

    InstalledSoftwareScan scan_installed(const PackageScanOptions& options,
                                         const PackageCommandRunner& run) const override {
        return scan_apt_software(options.mountinfo, options.now, run, options.progress, options.stop,
                                  options.proc, options.database.empty() ? "/var/lib/dpkg/info" : options.database);
    }

    std::vector<std::string> removal_arguments(std::span<const std::string> names,
                                               bool simulate) const override {
        auto args = simulate
            ? std::vector<std::string>{"/usr/bin/dpkg", "--no-act", "--log=/dev/null", "--remove", "--"}
            : std::vector<std::string>{"/usr/bin/sudo", "--", "/usr/bin/dpkg", "--remove", "--"};
        args.insert(args.end(), names.begin(), names.end());
        return args;
    }
};

}  // namespace

PackageBackend system_package_backend() {
    return apt_available() ? PackageBackend::apt : PackageBackend::pacman;
}

const PackageManager& package_manager(PackageBackend backend) {
    static const AptPackageManager apt;
    static const PacmanPackageManager pacman;
    if (backend == PackageBackend::apt) {
        return apt;
    }
    return pacman;
}

}  // namespace preen
