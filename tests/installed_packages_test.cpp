#include "preen/installed_packages.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using namespace preen;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

constexpr std::int64_t kNow = 1'700'000'000;
constexpr std::int64_t kDay = 24 * 60 * 60;

struct Fixture {
    fs::path root;
    fs::path database;
    fs::path tracked;
    fs::path noatime;
    fs::path mountinfo;
    fs::path old_file;
    fs::path recent_file;
    fs::path required_file;
    fs::path protected_file;
    fs::path no_evidence_file;
    fs::path legacy_file;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-installed-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        root = pattern;
        database = root / "db";
        tracked = root / "tracked";
        noatime = root / "noatime";
        mountinfo = root / "mountinfo";
        fs::create_directories(database);
        fs::create_directories(tracked);
        fs::create_directories(noatime);

        old_file = tracked / "old-app";
        recent_file = tracked / "recent-app";
        required_file = tracked / "required-app";
        protected_file = tracked / "systemd";
        no_evidence_file = noatime / "no-evidence-app";
        legacy_file = tracked / "meta-app";
        for (const auto& file : {old_file, recent_file, required_file, protected_file,
                                 no_evidence_file, legacy_file}) {
            std::ofstream(file) << "package file";
        }
        set_atime(old_file, kNow - 400 * kDay);
        set_atime(recent_file, kNow - 2 * kDay);
        set_atime(required_file, kNow - 400 * kDay);
        set_atime(protected_file, kNow - 400 * kDay);
        set_atime(no_evidence_file, kNow - 400 * kDay);
        set_atime(legacy_file, kNow - 400 * kDay);

        write_mounts();
        write_package("old-app-1.0-1", "old-app", "1.0-1", kNow - 800 * kDay, 4096,
                      {old_file.native()}, {});
        write_package("recent-app-1.0-1", "recent-app", "1.0-1", kNow - 30 * kDay, 2048,
                      {recent_file.native()}, {});
        write_package("required-app-1.0-1", "required-app", "1.0-1", kNow - 800 * kDay, 8192,
                      {required_file.native()}, {"consumer"});
        write_package("systemd-1.0-1", "systemd", "1.0-1", kNow - 800 * kDay, 16384,
                      {protected_file.native()}, {});
        write_package("no-evidence-app-1.0-1", "no-evidence-app", "1.0-1", kNow - 800 * kDay,
                      1024, {no_evidence_file.native()}, {});
        write_package("dep-lib-1.0-1", "dep-lib", "1.0-1", kNow - 800 * kDay, 512, {}, {},
                      "0");
        write_legacy_package("meta-app-1.0-1", "meta-app", "1.0-1", kNow - 800 * kDay,
                             {legacy_file.native()});
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    static void set_atime(const fs::path& file, std::int64_t atime) {
        struct timespec times[2]{};
        times[0].tv_sec = atime;
        times[0].tv_nsec = 0;
        times[1].tv_sec = atime;
        times[1].tv_nsec = 0;
        require(utimensat(AT_FDCWD, file.c_str(), times, 0) == 0, "utimensat failed");
    }

    void write_mounts() const {
        std::ofstream out(mountinfo);
        out << "1 0 0:1 / / rw,relatime shared:1 - ext4 /dev/root rw,relatime\n";
        out << "2 1 0:2 / " << tracked.native() << " rw,relatime shared:2 - ext4 /dev/root rw,relatime\n";
        out << "3 1 0:3 / " << noatime.native() << " rw,noatime shared:3 - ext4 /dev/root rw,noatime\n";
    }

    void write_package(const std::string& directory, const std::string& name,
                       const std::string& version, std::int64_t installed_at,
                       std::uint64_t size, const std::vector<std::string>& files,
                       const std::vector<std::string>& required_by,
                       std::string_view reason = "1") const {
        const auto package = database / directory;
        fs::create_directories(package);
        std::ofstream out(package / "desc");
        out << "%NAME%\n" << name << "\n\n";
        out << "%VERSION%\n" << version << "\n\n";
        out << "%INSTALLDATE%\n" << installed_at << "\n\n";
        out << "%SIZE%\n" << size << "\n\n";
        out << "%REASON%\n" << reason << "\n\n";
        out << "%REQUIREDBY%\n";
        for (const auto& entry : required_by) {
            out << entry << '\n';
        }
        out << '\n';

        std::ofstream list(package / "files");
        list << "%FILES%\n";
        for (const auto& file : files) {
            list << file << '\n';
        }
        list << '\n';
    }

    static CommandOutput explicit_query(std::span<const std::string> arguments, bool interactive) {
        require(!interactive && arguments.size() == 2 && arguments[0] == "/usr/bin/pacman" &&
                    arguments[1] == "-Qeq",
                "scan must ask Pacman for the authoritative explicit package list");
        return {0, "old-app\nrecent-app\nrequired-app\nsystemd\nno-evidence-app\nmeta-app\n"};
    }

    void write_legacy_package(const std::string& directory, const std::string& name,
                              const std::string& version, std::int64_t installed_at,
                              const std::vector<std::string>& files) const {
        const auto package = database / directory;
        fs::create_directories(package);
        std::ofstream out(package / "desc");
        out << "%NAME%\n" << name << "\n\n";
        out << "%VERSION%\n" << version << "\n\n";
        out << "%INSTALLDATE%\n" << installed_at << "\n\n";
        out << "%REQUIREDBY%\n\n";

        std::ofstream list(package / "files");
        list << "%FILES%\n";
        for (const auto& file : files) {
            list << file << '\n';
        }
        list << '\n';
    }

    InstalledSoftwareScan scan() const {
        return scan_installed_software(database, mountinfo, kNow, explicit_query);
    }

    InstalledSoftwareScan scan_with_proc(const fs::path& proc) const {
        return scan_installed_software(database, mountinfo, kNow, explicit_query, {}, {}, proc);
    }
};

const PackageDisuse& find_row(const std::vector<PackageDisuse>& rows, std::string_view name) {
    const auto found = std::ranges::find_if(rows, [&](const auto& row) {
        return row.package.name == name;
    });
    require(found != rows.end(), "package row missing");
    return *found;
}

void test_scan_and_classification() {
    Fixture fixture;
    const auto scan = fixture.scan();
    require(scan.error.empty() && scan.issues.empty(), "fixture database should scan cleanly");
    require(scan.access_time_tracking, "relatime mount should provide access times");
    require(scan.packages.size() == 7, "all seven fixture packages should be read");

    const auto old = std::ranges::find(scan.packages, "old-app", &InstalledPackage::name);
    require(old != scan.packages.end() && old->explicitly_installed &&
                old->access_time_evidence && old->last_used_at == kNow - 400 * kDay &&
                !old->running,
            "old package should carry its file access time and not be running");
    const auto no_evidence =
        std::ranges::find(scan.packages, "no-evidence-app", &InstalledPackage::name);
    require(no_evidence != scan.packages.end() && !no_evidence->access_time_evidence,
            "noatime mount must not produce usage evidence");
    const auto dependency = std::ranges::find(scan.packages, "dep-lib", &InstalledPackage::name);
    require(dependency != scan.packages.end() && !dependency->explicitly_installed,
            "dependency install reason must be preserved");
    const auto legacy = std::ranges::find(scan.packages, "meta-app", &InstalledPackage::name);
    require(legacy != scan.packages.end() && legacy->explicitly_installed &&
                legacy->installed_bytes == 0,
            "legacy metadata without SIZE or REASON must remain visible");

    const auto rows = classify_installed_software(scan, 180);
    require(rows.size() == 6, "classification covers explicit packages only");
    require(find_row(rows, "old-app").state == PackageDisuseState::unused,
            "old package should be unused");
    require(find_row(rows, "recent-app").state == PackageDisuseState::recently_used,
            "recently read package should not be unused");
    require(find_row(rows, "required-app").state == PackageDisuseState::required_by_others,
            "required package must be blocked");
    require(find_row(rows, "systemd").state == PackageDisuseState::protected_package,
            "critical package must be protected");
    require(find_row(rows, "no-evidence-app").state == PackageDisuseState::no_evidence,
            "missing access-time evidence must be reported");
    require(rows.front().state == PackageDisuseState::unused,
            "unused candidates should sort first");
    require(protected_installed_package("archlinux-keyring") &&
                protected_installed_package("pacman-mirrorlist") &&
                protected_installed_package("linux-firmware-amd") &&
                !protected_installed_package("old-app"),
            "keyrings, mirrorlists, and firmware must stay protected");
}

void test_preview_rejects_unsafe_targets() {
    Fixture fixture;
    const auto scan = fixture.scan();
    const auto plan = preview_package_removal(scan, std::array<std::string, 1>{"old-app"}, 180);
    require(plan.error.empty() && plan.packages.size() == 1 &&
                plan.estimated_bytes == 4096 && plan.scanned_at == kNow,
            "eligible package should produce an exact plan");

    require(!preview_package_removal(scan, std::array<std::string, 1>{"required-app"}, 180)
                 .error.empty(),
            "required packages must not enter a plan");
    require(!preview_package_removal(scan, std::array<std::string, 1>{"systemd"}, 180)
                 .error.empty(),
            "protected packages must not enter a plan");
    require(!preview_package_removal(scan, std::array<std::string, 1>{"dep-lib"}, 180)
                 .error.empty(),
            "dependency-only packages must not enter a plan");
    require(!preview_package_removal(scan, std::array<std::string, 1>{"missing"}, 180)
                 .error.empty(),
            "unknown packages must not enter a plan");
    require(!preview_package_removal(scan, std::array<std::string, 2>{"old-app", "old-app"}, 180)
                 .error.empty(),
            "duplicate names must be rejected");
    require(!preview_package_removal(scan, std::array<std::string, 1>{"--force"}, 180)
                 .error.empty(),
            "invalid package names must be rejected");
    require(!preview_package_removal(scan, {}, 180).error.empty(),
            "empty selections must be rejected");
}

struct FakePacman {
    fs::path database;
    int status = 0;
    bool remove_on_success = true;
    int calls = 0;
    int queries = 0;
    std::vector<std::string> arguments;

    CommandOutput operator()(std::span<const std::string> args, bool interactive) {
        if (args.size() == 2 && args[0] == "/usr/bin/pacman" && args[1] == "-Qeq") {
            require(!interactive, "explicit package query must not use the terminal");
            ++queries;
            return {0, "old-app\nrecent-app\nrequired-app\nsystemd\nno-evidence-app\nmeta-app\n"};
        }
        arguments.assign(args.begin(), args.end());
        ++calls;
        if (!interactive) {
            return {1, "unexpected noninteractive call"};
        }
        if (status == 0 && remove_on_success) {
            const auto separator = std::ranges::find(arguments, "--");
            require(separator != arguments.end(), "missing argument separator");
            for (auto it = separator + 1; it != arguments.end(); ++it) {
                for (const auto& entry : fs::directory_iterator(database)) {
                    if (entry.path().filename().native().starts_with(*it + "-")) {
                        std::error_code ignored;
                        fs::remove_all(entry.path(), ignored);
                    }
                }
            }
        }
        return {status, status == 0 ? "" : "mock authentication denied"};
    }
};

void test_removal_command_and_verification() {
    Fixture fixture;
    const auto scan = fixture.scan();
    const auto plan = preview_package_removal(scan, std::array<std::string, 1>{"old-app"}, 180);
    FakePacman fake{fixture.database};
    const auto report = remove_packages(plan, [&](auto args, bool interactive) {
        return fake(args, interactive);
    }, fixture.database, fixture.mountinfo, kNow);

    require(report.state == PackageRemovalState::completed && report.removed == 1,
            "successful removal should be verified against the package database");
    require(fake.calls == 1, "removal should execute exactly once");
    const std::vector<std::string> expected{"/usr/bin/sudo", "--", "/usr/bin/pacman", "-R",
                                            "--noconfirm", "--", "old-app"};
    require(fake.arguments == expected,
            "removal must use the fixed sudo pacman -R command for the selected package");
    require(std::ranges::find(fake.arguments, "-Rns") == fake.arguments.end() &&
                std::ranges::find(fake.arguments, "-Rn") == fake.arguments.end(),
            "removal must never recurse into dependencies");
}

void test_changed_evidence_blocks_execution() {
    Fixture fixture;
    const auto scan = fixture.scan();
    const auto plan = preview_package_removal(scan, std::array<std::string, 1>{"old-app"}, 180);
    Fixture::set_atime(fixture.old_file, kNow - kDay);
    FakePacman fake{fixture.database};
    const auto report = remove_packages(plan, [&](auto args, bool interactive) {
        return fake(args, interactive);
    }, fixture.database, fixture.mountinfo, kNow);
    require(report.state == PackageRemovalState::changed && fake.calls == 0,
            "new usage evidence must force another confirmation");
    require(fs::exists(fixture.database / "old-app-1.0-1"),
            "changed evidence must not remove anything");
}

void test_authorization_failure_and_unverified_removal() {
    Fixture fixture;
    const auto scan = fixture.scan();
    const auto plan = preview_package_removal(scan, std::array<std::string, 1>{"old-app"}, 180);

    FakePacman denied{fixture.database};
    denied.status = 1;
    const auto failed = remove_packages(plan, [&](auto args, bool interactive) {
        return denied(args, interactive);
    }, fixture.database, fixture.mountinfo, kNow);
    require(failed.state == PackageRemovalState::failed && failed.removed == 0 &&
                fs::exists(fixture.database / "old-app-1.0-1"),
            "denied authorization must be reported and remove nothing");

    FakePacman liar{fixture.database};
    liar.remove_on_success = false;
    const auto unverified = remove_packages(plan, [&](auto args, bool interactive) {
        return liar(args, interactive);
    }, fixture.database, fixture.mountinfo, kNow);
    require(unverified.state == PackageRemovalState::failed &&
                unverified.removed == 0,
            "a zero exit without package removal must not be reported as success");

    const auto empty = remove_packages(PackageRemovalPlan{}, [](auto, bool) -> CommandOutput {
        throw std::runtime_error("empty plan reached the runner");
    }, fixture.database, fixture.mountinfo, kNow);
    require(empty.state == PackageRemovalState::nothing_to_do,
            "empty plans must not run a privileged command");
}

void test_running_package_is_blocked() {
    Fixture fixture;
    const auto proc = fixture.root / "proc";
    fs::create_directories(proc / "123");
    fs::create_symlink(fixture.old_file, proc / "123" / "exe");
    const auto scan = fixture.scan_with_proc(proc);
    const auto old = std::ranges::find(scan.packages, "old-app", &InstalledPackage::name);
    require(old != scan.packages.end() && old->running,
            "a package whose executable is running must be marked as running");
    const auto rows = classify_installed_software(scan, 180);
    require(find_row(rows, "old-app").state == PackageDisuseState::running,
            "running packages must not be classified as unused");
    require(!preview_package_removal(scan, std::array<std::string, 1>{"old-app"}, 180)
                 .error.empty(),
            "running packages must not enter a removal plan");
}

void test_noatime_system_has_no_candidates() {
    Fixture fixture;
    std::ofstream(fixture.mountinfo) << "1 0 0:1 / / rw,noatime shared:1 - ext4 /dev/root rw,noatime\n";
    const auto scan = fixture.scan();
    require(!scan.access_time_tracking, "noatime must disable usage evidence");
    const auto rows = classify_installed_software(scan, 90);
    require(std::ranges::none_of(rows, [](const auto& row) {
                return row.state == PackageDisuseState::unused;
            }),
            "noatime systems must never produce unused candidates");
}

}  // namespace

int main() {
    try {
        test_scan_and_classification();
        test_preview_rejects_unsafe_targets();
        test_removal_command_and_verification();
        test_changed_evidence_blocks_execution();
        test_running_package_is_blocked();
        test_authorization_failure_and_unverified_removal();
        test_noatime_system_has_no_candidates();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
