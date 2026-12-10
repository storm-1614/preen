#include "preen/apt.hpp"
#include "preen/disk_sources.hpp"
#include "preen/package_manager.hpp"

#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <fstream>
#include <stdexcept>

#include <unistd.h>

namespace fs = std::filesystem;
using namespace preen;

int main() {
    char path[] = "/tmp/preen-apt-XXXXXX";
    if (!mkdtemp(path)) {
        return 1;
    }
    const fs::path root(path);
    struct Cleanup {
        fs::path root;
        ~Cleanup() { std::error_code error; fs::remove_all(root, error); }
    } cleanup{root};
    const auto archives = root / "archives";
    fs::create_directories(archives / "partial");
    std::ofstream(archives / "lock") << "lock";
    std::ofstream(archives / "hello_1_all.deb") << "archive";
    fs::create_symlink(archives / "lock", archives / "link.deb");
    const auto plan = preview_apt_cache(archives);
    if (!plan.error.empty() || plan.candidates.size() != 2 || plan.estimated_bytes() != 7) {
        throw std::runtime_error("APT cache preview must skip the lock and never follow links");
    }
    std::ofstream(archives / "new_1_all.deb") << "new";
    bool invoked = false;
    const auto report = clean_apt_cache(plan, [&](auto, bool) {
        invoked = true;
        return CommandOutput{0, {}};
    });
    if (invoked || report.state != PacmanCleanupState::changed) {
        throw std::runtime_error("changed APT cache must require confirmation");
    }

    const auto run = [](std::span<const std::string> args, bool interactive) -> CommandOutput {
        if (interactive) {
            throw std::runtime_error("APT scan must be read-only");
        }
        if (args[0] == "/usr/bin/apt-mark") {
            return {0, "hello\ncore\nlibrary:arm64\n"};
        }
        if (args[0] == "/usr/bin/dpkg") {
            return {0, "amd64\n"};
        }
        if (args[0] == "/usr/bin/dpkg-query" && args[1] == "-W") {
            return {0, "hello\tamd64\tii \t1\t12\tno\tno\toptional\tlibrary:any (>= 1)\t\t\t\n"
                       "core\tall\tii \t1\t2\tyes\tno\trequired\t\t\t\t\n"
                       "library\tarm64\tii \t1\t3\tno\tno\toptional\t\t\t\t\n"
                       "gone\tall\trc \t1\t3\tno\tno\toptional\t\t\t\t\n"};
        }
        return {1, {}};
    };
    const auto scan = scan_apt_software("/proc/self/mountinfo", 0, run, {}, {}, "/proc", root);
    const auto rows = classify_installed_software(scan);
    if (!scan.error.empty() || rows.size() != 3 ||
        rows[0].package.name != "hello:amd64" || rows[0].package.installed_bytes != 12288 ||
        rows[1].state != PackageDisuseState::required_by_others ||
        rows[2].state != PackageDisuseState::protected_package) {
        throw std::runtime_error("APT manual, multiarch, essential and dependency metadata");
    }

    const auto evidence = root / "hello";
    const auto list = root / "hello.list";
    const auto mountinfo = root / "mountinfo";
    std::ofstream(evidence) << "app";
    std::ofstream(list) << evidence.native() << '\n';
    std::ofstream(mountinfo) << "1 0 0:1 / / rw,relatime - ext4 /dev/test rw\n";
    constexpr std::int64_t now = 1'700'000'000;
    const timespec times[]{{now - 200 * 86400, 0}, {now - 200 * 86400, 0}};
    for (const auto& file : {evidence, list}) {
        if (utimensat(AT_FDCWD, file.c_str(), times, 0) != 0) {
            throw std::runtime_error("could not set fixture timestamps");
        }
    }

    const auto initial = scan_apt_software(mountinfo, now, run, {}, {}, root, root);
    const std::string names[]{"hello:amd64"};
    const auto removal = preview_package_removal(initial, names);
    if (!removal.error.empty() || removal.packages.size() != 1) {
        throw std::runtime_error("expected removable APT package");
    }

    bool removed = false;
    bool simulated = false;
    bool fail_simulation = true;
    const auto removal_runner = [&](std::span<const std::string> args, bool interactive) -> CommandOutput {
        const std::vector<std::string> actual(args.begin(), args.end());
        if (interactive) {
            const std::vector<std::string> expected{"/usr/bin/sudo", "--", "/usr/bin/dpkg",
                                                    "--remove", "--", names[0]};
            if (actual != expected || !simulated || fail_simulation) {
                throw std::runtime_error("APT privileged removal must use only the confirmed names");
            }
            removed = true;
            return {0, {}};
        }
        if (args[0] == "/usr/bin/dpkg" && args[1] == "--no-act") {
            const std::vector<std::string> expected{"/usr/bin/dpkg", "--no-act", "--log=/dev/null",
                                                    "--remove", "--", names[0]};
            if (actual != expected) {
                throw std::runtime_error("unexpected native removal simulation arguments");
            }
            simulated = true;
            return {fail_simulation ? 1 : 0, {}};
        }
        auto result = run(args, false);
        if (removed && args[0] == "/usr/bin/dpkg-query") {
            result.output.replace(result.output.find("ii "), 3, "rc ");
        }
        return result;
    };
    const auto denied = remove_packages(removal, removal_runner, {}, mountinfo, now, root, root);
    if (!simulated || removed || denied.state != PackageRemovalState::failed) {
        throw std::runtime_error("failed simulation must prevent privileged removal");
    }
    fail_simulation = false;
    simulated = false;
    const auto applied = remove_packages(removal, removal_runner, {}, mountinfo, now, root, root);
    if (!removed || applied.state != PackageRemovalState::completed || applied.removed != 1) {
        throw std::runtime_error("APT removal must verify the post-command package status");
    }

    const auto& manager = package_manager(PackageBackend::apt);
    const auto wrong_backend = package_manager(PackageBackend::pacman).clean_cache(plan, run);
    if (wrong_backend.state != PackageCacheCleanupState::failed) {
        throw std::runtime_error("a cache preview cannot cross package backends");
    }
    const auto sources = discover_disk_sources(run, PackageBackend::apt);
    if (!std::ranges::any_of(sources, [](const auto& source) {
            return source.category == DiskCategory::package_cache && source.root == kAptArchives &&
                   source.package_backend == PackageBackend::apt;
        })) {
        throw std::runtime_error("APT package cache is missing from the shared overview sources");
    }

    if (apt_available()) {
        const auto native = manager.scan_installed({}, manager.runner());
        if (!native.error.empty() || native.packages.empty()) {
            throw std::runtime_error("native APT metadata scan failed: " + native.error);
        }
    }
}
