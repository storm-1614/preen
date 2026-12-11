#include "preen/apt.hpp"
#include "preen/i18n.hpp"
#include "preen/package_manager.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <vector>

namespace preen {
namespace {

namespace fs = std::filesystem;

constexpr std::int64_t kSecondsPerDay = 24 * 60 * 60;

const std::array<std::string_view, 23> kProtectedPackages{
    "amd-ucode",  "base",       "base-devel", "bash",        "coreutils",
    "dbus",       "filesystem", "glibc",      "grub",        "intel-ucode",
    "linux",      "linux-firmware", "linux-hardened", "linux-lts", "linux-zen",
    "networkmanager", "openssh", "pacman",   "pacman-contrib", "preen",
    "refind",     "sudo",       "systemd",
};

std::string first_line(std::string_view text) {
    return std::string(text.substr(0, text.find('\n')));
}

std::string command_failure(const CommandOutput& result, bool apt) {
    auto text = trf(apt ? "apt.dpkg_exit" : "installed.command_exit", result.status);
    const auto detail = first_line(result.output);
    if (!detail.empty()) {
        text += " · " + detail;
    }
    return text;
}

std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right) {
    return right > std::numeric_limits<std::uint64_t>::max() - left
               ? std::numeric_limits<std::uint64_t>::max()
               : left + right;
}

std::optional<std::uint64_t> parse_uint64(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

std::optional<std::int64_t> parse_int64(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

using DescFields = std::map<std::string, std::vector<std::string>, std::less<>>;

std::optional<DescFields> read_fields(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    DescFields fields;
    std::string current;
    std::string line;
    std::size_t bytes = 0;
    while (std::getline(input, line)) {
        bytes += line.size() + 1;
        if (bytes > 64U * 1024U * 1024U) {
            return std::nullopt;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.size() >= 2 && line.front() == '%' && line.back() == '%') {
            current = line.substr(1, line.size() - 2);
            fields[current];
        } else if (line.empty()) {
            current.clear();
        } else if (!current.empty()) {
            fields[current].push_back(line);
        }
    }
    return fields;
}

std::string_view first_field(const DescFields& fields, std::string_view name) {
    const auto entry = fields.find(name);
    if (entry == fields.end() || entry->second.empty()) {
        return {};
    }
    return entry->second.front();
}

std::string unescape_mount_field(std::string_view field) {
    std::string decoded;
    decoded.reserve(field.size());
    for (std::size_t index = 0; index < field.size(); ++index) {
        if (field[index] == '\\' && index + 3 < field.size() && field[index + 1] >= '0' &&
            field[index + 1] <= '3' && field[index + 2] >= '0' && field[index + 2] <= '7' &&
            field[index + 3] >= '0' && field[index + 3] <= '7') {
            const int value = (field[index + 1] - '0') * 64 + (field[index + 2] - '0') * 8 +
                              (field[index + 3] - '0');
            if (value == 0) {
                return {};
            }
            decoded.push_back(static_cast<char>(value));
            index += 3;
        } else {
            decoded.push_back(field[index]);
        }
    }
    return decoded;
}

struct MountEntry {
    fs::path point;
    bool noatime = false;
};

// Mount options decide whether access times carry any usable signal. When the
// table cannot be read the feature fails closed: every package is reported as
// lacking evidence instead of being called unused.
class MountTable {
public:
    static MountTable read(const fs::path& path) {
        MountTable table;
        std::ifstream input(path);
        if (!input) {
            return table;
        }
        std::string line;
        while (std::getline(input, line)) {
            std::istringstream fields(line);
            std::vector<std::string> tokens;
            std::string token;
            while (fields >> token) {
                tokens.push_back(std::move(token));
            }
            if (tokens.size() < 7) {
                continue;
            }
            const auto separator = std::ranges::find(tokens, "-");
            if (separator == tokens.end() || separator - tokens.begin() < 6 ||
                separator + 3 >= tokens.end()) {
                continue;
            }
            auto point = unescape_mount_field(tokens[4]);
            if (point.empty() || point.front() != '/') {
                continue;
            }
            const bool noatime = tokens[5].find("noatime") != std::string::npos ||
                                 (separator + 3)->find("noatime") != std::string::npos;
            table.entries_.push_back({fs::path(std::move(point)).lexically_normal(), noatime});
        }
        table.valid_ = !table.entries_.empty();
        return table;
    }

    [[nodiscard]] bool tracks_access(const fs::path& path) const {
        if (!valid_) {
            return false;
        }
        const MountEntry* best = nullptr;
        for (const auto& entry : entries_) {
            const auto& point = entry.point;
            const bool matches = path == point ||
                                 (point != "/" && path.native().starts_with(point.native() + "/")) ||
                                 (point == "/" && path.native().starts_with('/'));
            if (matches && (best == nullptr || point.native().size() > best->point.native().size())) {
                best = &entry;
            }
        }
        return best != nullptr && !best->noatime;
    }

private:
    std::vector<MountEntry> entries_;
    bool valid_ = false;
};

struct UsageTimes {
    bool evidence = false;
    std::int64_t last_used = 0;
};

bool usage_evidence_path(std::string_view entry) {
    if (!entry.empty() && entry.front() == '/') {
        entry.remove_prefix(1);
    }
    constexpr std::array<std::string_view, 6> executable_roots{
        "usr/bin/", "usr/sbin/", "usr/libexec/", "opt/", "bin/", "sbin/",
    };
    if (std::ranges::any_of(executable_roots,
                            [&](std::string_view root) { return entry.starts_with(root); })) {
        return true;
    }
    if (entry.starts_with("etc/")) {
        return true;
    }
    if (entry.starts_with("usr/lib/") || entry.starts_with("usr/lib64/")) {
        const auto slash = entry.find('/', entry.find('/') + 1);
        const auto rest = entry.substr(slash == std::string_view::npos ? entry.size() : slash + 1);
        return slash == std::string_view::npos || rest.find('/') == std::string_view::npos ||
               rest.ends_with(".so") || rest.find(".so.") != std::string_view::npos;
    }
    return false;
}

UsageTimes package_usage(const std::vector<std::string>& files, std::int64_t installed_at,
                         std::int64_t now, const MountTable& mounts) {
    UsageTimes usage;
    bool saw_regular = false;
    for (const auto& entry : files) {
        if (entry.empty() || entry.find('\0') != std::string::npos) {
            continue;
        }
        fs::path file(entry);
        if (!file.is_absolute()) {
            file = fs::path("/") / file;
        }
        file = file.lexically_normal();
        if (!file.is_absolute()) {
            continue;
        }
        bool escapes = false;
        for (const auto& part : file) {
            if (part == "..") {
                escapes = true;
                break;
            }
        }
        if (escapes || !mounts.tracks_access(file)) {
            continue;
        }
        struct stat info {};
        if (lstat(file.c_str(), &info) == -1 || !S_ISREG(info.st_mode)) {
            continue;
        }
        saw_regular = true;
        if (info.st_atim.tv_sec > 0) {
            usage.last_used = std::max(usage.last_used, static_cast<std::int64_t>(info.st_atim.tv_sec));
        }
    }
    if (!saw_regular) {
        return usage;
    }
    usage.evidence = true;
    usage.last_used = std::max(usage.last_used, installed_at);
    if (now > 0) {
        usage.last_used = std::min(usage.last_used, now);
    }
    return usage;
}

std::set<fs::path> running_executables(const fs::path& proc) {
    std::set<fs::path> executables;
    std::error_code error;
    if (!fs::is_directory(proc, error)) {
        return executables;
    }
    fs::directory_iterator iterator(proc, error);
    const fs::directory_iterator end;
    while (!error && iterator != end) {
        const auto name = iterator->path().filename().native();
        if (!name.empty() && std::ranges::all_of(name, [](char ch) { return ch >= '0' && ch <= '9'; })) {
            std::error_code link_error;
            auto target = fs::read_symlink(iterator->path() / "exe", link_error);
            if (!link_error && target.is_absolute()) {
                auto native = target.native();
                constexpr std::string_view deleted = " (deleted)";
                if (native.ends_with(deleted)) {
                    native.resize(native.size() - deleted.size());
                }
                executables.insert(fs::path(std::move(native)).lexically_normal());
            }
        }
        iterator.increment(error);
    }
    return executables;
}

void inspect_usage(InstalledPackage& package, const std::vector<std::string>& files,
                   std::int64_t now, const MountTable& mounts,
                   const std::set<fs::path>& running) {
    std::vector<std::string> evidence_files;
    evidence_files.reserve(std::min<std::size_t>(files.size(), 4096));
    for (const auto& entry : files) {
        if (usage_evidence_path(entry)) {
            evidence_files.push_back(entry);
        }
    }
    // Data-only packages are usually small. Reading every file is safe
    // for them; for large icon, documentation, or header trees, missing
    // access-time evidence is reported instead of guessing disuse.
    if (evidence_files.empty() && files.size() <= 256) {
        evidence_files = files;
    }
    const auto usage = package_usage(evidence_files, package.installed_at, now, mounts);
    package.access_time_evidence = usage.evidence;
    package.last_used_at = usage.last_used;
    for (const auto& entry : files) {
        fs::path file(entry);
        if (!file.is_absolute()) {
            file = fs::path("/") / file;
        }
        if (running.contains(file.lexically_normal())) {
            package.running = true;
            break;
        }
    }
}

bool valid_apt_name(std::string_view name, bool allow_arch) {
    constexpr std::string_view alnum = "abcdefghijklmnopqrstuvwxyz0123456789";
    constexpr std::string_view package_chars = "abcdefghijklmnopqrstuvwxyz0123456789+.-";
    const auto colon = name.find(':');
    const auto base = name.substr(0, colon);
    if (base.empty() || alnum.find(base.front()) == alnum.npos ||
        base.find_first_not_of(package_chars) != base.npos) {
        return false;
    }
    if (colon == name.npos) {
        return true;
    }
    const auto arch = name.substr(colon + 1);
    constexpr std::string_view arch_chars = "abcdefghijklmnopqrstuvwxyz0123456789-";
    return allow_arch && !arch.empty() && alnum.find(arch.front()) != alnum.npos &&
           arch.find_first_not_of(arch_chars) == arch.npos;
}

bool protected_apt_package(std::string_view name) {
    return protected_installed_package(name) || name == "apt" || name == "dpkg" ||
           name == "libc6" || name == "init" || name == "initramfs-tools" ||
           name.starts_with("linux-") || name.starts_with("grub-") ||
           name.starts_with("shim-") || name.starts_with("systemd-") ||
           name.starts_with("initramfs-tools-") || name.ends_with("-keyring");
}

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> result;
    auto tab = line.find('\t');
    while (tab != line.npos) {
        result.push_back(line.substr(0, tab));
        line.remove_prefix(tab + 1);
        tab = line.find('\t');
    }
    result.push_back(line);
    return result;
}

// Treat all alternatives and architectures as possible providers. dpkg
// validates actual dependency relationships before and during removal.
std::vector<std::string> relation_names(std::string_view field) {
    std::vector<std::string> result;
    while (!field.empty()) {
        const auto leading = field.find_first_not_of(" ");
        if (leading == field.npos) {
            break;
        }
        field.remove_prefix(leading);
        const auto name = field.substr(0, field.find_first_of(" :(|,"));
        if (valid_apt_name(name, false)) {
            result.emplace_back(name);
        }
        const auto separator = field.find_first_of(",|");
        if (separator == field.npos) {
            break;
        }
        field.remove_prefix(separator + 1);
    }
    return result;
}

std::optional<InstalledPackage> read_package(
    const fs::path& directory, std::int64_t now, const MountTable& mounts,
    const std::set<fs::path>& running,
    const std::optional<std::set<std::string, std::less<>>>& explicit_packages,
    std::string& issue) {
    const auto fields = read_fields(directory / "desc");
    if (!fields) {
        issue = trf("installed.bad_metadata", directory.native());
        return std::nullopt;
    }
    const auto name = std::string(first_field(*fields, "NAME"));
    const auto version = std::string(first_field(*fields, "VERSION"));
    const auto installed_at = parse_int64(first_field(*fields, "INSTALLDATE"));
    if (!valid_package_name(name) || version.empty() || !installed_at || *installed_at <= 0) {
        issue = trf("installed.bad_metadata", directory.native());
        return std::nullopt;
    }

    InstalledPackage package;
    package.name = name;
    package.version = version;
    package.installed_at = *installed_at;
    // Some locally installed or meta packages omit SIZE. Zero keeps the
    // package visible without inventing a reclaimable-space figure.
    package.installed_bytes = parse_uint64(first_field(*fields, "SIZE")).value_or(0);
    // Pacman's -Qeq answer is authoritative because some local database
    // entries predate REASON. Without it, fall back to the local field and
    // never guess that a missing reason means explicit.
    const bool explicit_install =
        explicit_packages ? explicit_packages->contains(name)
                          : first_field(*fields, "REASON") == "1";
    package.explicitly_installed = explicit_install;
    if (const auto required = fields->find("REQUIREDBY"); required != fields->end()) {
        package.required_by = required->second;
    }

    if (explicit_install) {
        std::vector<std::string> files;
        // Pacman stores the file list in `files`, not `desc`. Entries for
        // symbolic links use the form `path -> target`; the link's own access
        // time is not what applications update, so inspect the path only.
        if (const auto file_fields = read_fields(directory / "files")) {
            if (const auto entry = file_fields->find("FILES"); entry != file_fields->end()) {
                for (const auto& line : entry->second) {
                    const auto separator = line.find(" -> ");
                    files.push_back(separator == std::string::npos
                                        ? line
                                        : line.substr(0, separator));
                }
            }
        }
        inspect_usage(package, files, now, mounts, running);
    }
    return package;
}

int state_rank(PackageDisuseState state) {
    switch (state) {
    case PackageDisuseState::unused:
        return 0;
    case PackageDisuseState::no_evidence:
        return 1;
    case PackageDisuseState::recently_used:
        return 2;
    case PackageDisuseState::running:
        return 3;
    case PackageDisuseState::required_by_others:
        return 4;
    case PackageDisuseState::protected_package:
        return 5;
    }
    return 5;
}

std::string state_reason(PackageDisuseState state) {
    return std::string(tr(package_disuse_state_key(state)));
}

std::vector<std::string> package_names(const PackageRemovalPlan& plan) {
    std::vector<std::string> names;
    names.reserve(plan.packages.size());
    for (const auto& package : plan.packages) {
        names.push_back(package.name);
    }
    return names;
}

}  // namespace

bool protected_installed_package(std::string_view name) {
    if (std::ranges::find(kProtectedPackages, name) != kProtectedPackages.end()) {
        return true;
    }
    // Pacman reads keyrings and mirrorlists during package verification and
    // updates. Access times can be months old without meaning they are unused.
    return name.ends_with("-keyring") || name.ends_with("-mirrorlist") ||
           name.starts_with("linux-firmware");
}

std::string_view package_disuse_state_key(PackageDisuseState state) {
    switch (state) {
    case PackageDisuseState::unused:
        return "installed.state.unused";
    case PackageDisuseState::recently_used:
        return "installed.state.recently_used";
    case PackageDisuseState::running:
        return "installed.state.running";
    case PackageDisuseState::no_evidence:
        return "installed.state.no_evidence";
    case PackageDisuseState::required_by_others:
        return "installed.state.required";
    case PackageDisuseState::protected_package:
        return "installed.state.protected";
    }
    return "installed.state.no_evidence";
}

InstalledSoftwareScan scan_installed_software(const fs::path& database,
                                              const fs::path& mountinfo, std::int64_t now,
                                              const PacmanRunner& run,
                                              const std::function<void(std::size_t)>& progress,
                                              std::stop_token stop, const fs::path& proc) {
    InstalledSoftwareScan scan;
    scan.scanned_at = now > 0 ? now : static_cast<std::int64_t>(std::time(nullptr));
    const auto mounts = MountTable::read(mountinfo);
    // Binaries and shared libraries live under /usr. If that mount disables
    // access times, the screen must not pretend that silence means disuse.
    scan.access_time_tracking = mounts.tracks_access("/usr");

    std::optional<std::set<std::string, std::less<>>> explicit_packages;
    {
        const std::array<std::string, 2> arguments{"/usr/bin/pacman", "-Qeq"};
        const auto result = run(arguments, false);
        if (result.status == 0) {
            std::set<std::string, std::less<>> names;
            std::istringstream lines(result.output);
            std::string line;
            bool valid = true;
            while (std::getline(lines, line)) {
                if (line.empty()) {
                    continue;
                }
                if (!valid_package_name(line)) {
                    valid = false;
                    break;
                }
                names.insert(std::move(line));
            }
            if (valid) {
                explicit_packages = std::move(names);
            }
        }
    }

    const auto running = running_executables(proc);
    std::error_code error;
    if (!fs::is_directory(database, error)) {
        scan.error = trf("installed.database_missing", database.native());
        return scan;
    }
    fs::directory_iterator iterator(database, error);
    if (error) {
        scan.error = trf("installed.database_unreadable", database.native(), error.message());
        return scan;
    }
    const fs::directory_iterator end;
    std::size_t inspected = 0;
    while (iterator != end) {
        if (stop.stop_requested()) {
            return scan;
        }
        const auto& entry = *iterator;
        std::error_code status_error;
        if (entry.is_directory(status_error) && !status_error &&
            entry.path().filename() != "ALPM_DB_VERSION") {
            std::string issue;
            if (auto package = read_package(entry.path(), scan.scanned_at, mounts, running,
                                            explicit_packages, issue)) {
                scan.packages.push_back(std::move(*package));
            } else if (!issue.empty()) {
                scan.issues.push_back(std::move(issue));
            }
            ++inspected;
            if (progress) {
                progress(inspected);
            }
        }
        iterator.increment(error);
        if (error) {
            scan.error = trf("installed.database_unreadable", database.native(), error.message());
            return scan;
        }
    }
    std::ranges::sort(scan.packages, {}, &InstalledPackage::name);
    return scan;
}

InstalledSoftwareScan scan_apt_software(const fs::path& mountinfo, std::int64_t now,
                                         const PacmanRunner& run,
                                         const std::function<void(std::size_t)>& progress,
                                         std::stop_token stop, const fs::path& proc,
                                         const fs::path& info) {
    InstalledSoftwareScan scan;
    scan.backend = PackageBackend::apt;
    scan.scanned_at = now > 0 ? now : static_cast<std::int64_t>(std::time(nullptr));
    const auto mounts = MountTable::read(mountinfo);
    scan.access_time_tracking = mounts.tracks_access("/usr");

    const std::array<std::string, 2> manual_args{"/usr/bin/apt-mark", "showmanual"};
    const std::array<std::string, 2> arch_args{"/usr/bin/dpkg", "--print-architecture"};
    const std::array<std::string, 3> query_args{
        "/usr/bin/dpkg-query", "-W",
        "-f=${Package}\\t${Architecture}\\t${db:Status-Abbrev}\\t${Version}\\t"
        "${Installed-Size}\\t${Essential}\\t${Protected}\\t${Priority}\\t"
        "${Depends}\\t${Pre-Depends}\\t${Provides}\\t${Multi-Arch}\\n"};
    const auto manual = run(manual_args, false);
    const auto architecture = run(arch_args, false);
    const auto metadata = run(query_args, false);
    const auto native = first_line(architecture.output);
    if (manual.status != 0 || architecture.status != 0 || metadata.status != 0 ||
        !valid_apt_name(native, false)) {
        scan.error = tr("apt.database_unreadable");
        return scan;
    }

    std::set<std::string, std::less<>> explicit_names;
    std::istringstream manual_lines(manual.output);
    std::string line;
    while (std::getline(manual_lines, line)) {
        if (!valid_apt_name(line, true)) {
            scan.error = tr("apt.database_unreadable");
            return scan;
        }
        explicit_names.insert(line);
    }

    const auto running = running_executables(proc);
    std::map<std::string, std::vector<std::string>, std::less<>> required_by;
    std::vector<std::vector<std::string>> aliases;
    std::istringstream records(metadata.output);
    while (std::getline(records, line)) {
        if (stop.stop_requested()) {
            return scan;
        }
        const auto fields = split_tabs(line);
        if (fields.size() != 12 || !valid_apt_name(fields[0], false) || fields[2].size() != 3) {
            scan.error = tr("apt.database_unreadable");
            return scan;
        }
        const auto status = fields[2];
        if (status[1] == 'n' || status[1] == 'c') {
            continue;
        }
        const auto name = fields[0];
        const auto arch = fields[1];
        if (!valid_apt_name(arch, false) || fields[3].empty()) {
            scan.error = tr("apt.database_unreadable");
            return scan;
        }
        InstalledPackage package;
        package.name = std::string(name) + ":" + std::string(arch);
        package.version = fields[3];
        const auto kib = parse_uint64(fields[4]).value_or(0);
        package.installed_bytes = std::min(kib, std::numeric_limits<std::uint64_t>::max() / 1024) * 1024;
        package.explicitly_installed = explicit_names.contains(package.name) ||
            ((arch == native || arch == "all") && explicit_names.contains(name));
        package.protected_package = fields[5] == "yes" || fields[6] == "yes" ||
            fields[7] == "required" || fields[7] == "important" ||
            status[0] == 'h' || status.substr(1) != "i " || protected_apt_package(name);

        for (const auto field : {fields[8], fields[9]}) {
            for (const auto& dependency : relation_names(field)) {
                required_by[dependency].push_back(package.name);
            }
        }
        auto provided = relation_names(fields[10]);
        provided.emplace_back(name);
        aliases.push_back(std::move(provided));

        if (package.explicitly_installed) {
            const auto file_name = fields[11] == "same" || (arch != native && arch != "all")
                                       ? package.name : std::string(name);
            const auto list_path = info / (file_name + ".list");
            struct stat stat_buffer {};
            if (lstat(list_path.c_str(), &stat_buffer) == 0 && S_ISREG(stat_buffer.st_mode)) {
                std::ifstream list(list_path);
                std::vector<std::string> files;
                std::string file;
                while (std::getline(list, file)) {
                    if (stop.stop_requested()) {
                        return scan;
                    }
                    files.push_back(std::move(file));
                }
                if (list.eof() && !list.bad()) {
                    package.installed_at = stat_buffer.st_mtim.tv_sec;
                    inspect_usage(package, files, scan.scanned_at, mounts, running);
                }
            }
        }

        scan.packages.push_back(std::move(package));
        if (progress) {
            progress(scan.packages.size());
        }
    }

    for (std::size_t index = 0; index < scan.packages.size(); ++index) {
        auto& package = scan.packages[index];
        for (const auto& alias : aliases[index]) {
            if (const auto found = required_by.find(alias); found != required_by.end()) {
                for (const auto& dependent : found->second) {
                    if (dependent != package.name) {
                        package.required_by.push_back(dependent);
                    }
                }
            }
        }
        std::ranges::sort(package.required_by);
        const auto duplicates = std::ranges::unique(package.required_by);
        package.required_by.erase(duplicates.begin(), duplicates.end());
    }
    std::ranges::sort(scan.packages, {}, &InstalledPackage::name);
    return scan;
}

std::vector<PackageDisuse> classify_installed_software(const InstalledSoftwareScan& scan,
                                                       unsigned unused_days) {
    std::vector<PackageDisuse> result;
    const auto days = std::min(unused_days, kMaximumUnusedDays);
    const auto cutoff = scan.scanned_at - static_cast<std::int64_t>(days) * kSecondsPerDay;
    for (const auto& package : scan.packages) {
        if (!package.explicitly_installed) {
            continue;
        }
        PackageDisuseState state = PackageDisuseState::unused;
        if (package.protected_package || protected_installed_package(package.name)) {
            state = PackageDisuseState::protected_package;
        } else if (package.running) {
            state = PackageDisuseState::running;
        } else if (!package.required_by.empty()) {
            state = PackageDisuseState::required_by_others;
        } else if (!package.access_time_evidence || package.last_used_at <= 0) {
            state = PackageDisuseState::no_evidence;
        } else if (package.last_used_at >= cutoff) {
            state = PackageDisuseState::recently_used;
        }
        result.push_back({package, state});
    }
    std::ranges::sort(result, [](const PackageDisuse& left, const PackageDisuse& right) {
        const auto left_rank = state_rank(left.state);
        const auto right_rank = state_rank(right.state);
        if (left_rank != right_rank) {
            return left_rank < right_rank;
        }
        if (left.state == PackageDisuseState::unused) {
            if (left.package.installed_bytes != right.package.installed_bytes) {
                return left.package.installed_bytes > right.package.installed_bytes;
            }
            if (left.package.last_used_at != right.package.last_used_at) {
                return left.package.last_used_at < right.package.last_used_at;
            }
        }
        return left.package.name < right.package.name;
    });
    return result;
}

PackageRemovalPlan preview_package_removal(const InstalledSoftwareScan& scan,
                                           std::span<const std::string> names,
                                           unsigned unused_days) {
    PackageRemovalPlan plan;
    plan.unused_days = unused_days;
    plan.scanned_at = scan.scanned_at;
    plan.backend = scan.backend;
    if (unused_days == 0 || unused_days > kMaximumUnusedDays) {
        plan.error = tr("installed.bad_days");
        return plan;
    }
    if (names.empty()) {
        plan.error = tr("installed.no_selection");
        return plan;
    }

    std::vector<std::string> requested(names.begin(), names.end());
    std::ranges::sort(requested);
    if (const auto duplicate = std::ranges::unique(requested); duplicate.begin() != requested.end()) {
        requested.erase(duplicate.begin(), duplicate.end());
        plan.error = tr("installed.duplicate_package");
        return plan;
    }
    for (const auto& name : requested) {
        if (!(scan.backend == PackageBackend::apt ? valid_apt_name(name, true) : valid_package_name(name))) {
            plan.error = tr(scan.backend == PackageBackend::apt ? "apt.bad_package_name" : "installed.bad_package_name");
            return plan;
        }
    }

    const auto classified = classify_installed_software(scan, unused_days);
    for (const auto& name : requested) {
        const auto found = std::ranges::find_if(classified, [&](const auto& candidate) {
            return candidate.package.name == name;
        });
        if (found == classified.end()) {
            plan.error = trf("installed.package_missing", name);
            return plan;
        }
        if (found->state != PackageDisuseState::unused) {
            plan.error = trf("installed.package_not_allowed", name, state_reason(found->state));
            return plan;
        }
        plan.packages.push_back(found->package);
        plan.estimated_bytes = saturating_add(plan.estimated_bytes, found->package.installed_bytes);
    }
    std::ranges::sort(plan.packages, {}, &InstalledPackage::name);
    return plan;
}

PackageRemovalReport remove_packages(const PackageRemovalPlan& confirmed, const PacmanRunner& command_runner,
                                     const fs::path& database, const fs::path& mountinfo,
                                     std::int64_t now, const fs::path& proc,
                                     const fs::path& apt_info) {
    if (!confirmed.error.empty()) {
        return {PackageRemovalState::failed, {}, 0, confirmed.error};
    }
    if (confirmed.packages.empty()) {
        return {PackageRemovalState::nothing_to_do, {}, 0, {}};
    }
    if (confirmed.unused_days == 0 || confirmed.unused_days > kMaximumUnusedDays) {
        return {PackageRemovalState::failed, {}, 0, tr("installed.bad_days")};
    }

    const bool apt = confirmed.backend == PackageBackend::apt;
    const auto& manager = package_manager(confirmed.backend);
    const auto run = command_runner ? command_runner : manager.runner();
    const PackageScanOptions options{mountinfo, proc, now, apt ? apt_info : database, {}, {}};
    const auto rescan = [&] { return manager.scan_installed(options, run); };
    auto refreshed = rescan();
    if (!refreshed.error.empty()) {
        return {PackageRemovalState::failed, {}, 0, std::move(refreshed.error)};
    }
    const auto names = package_names(confirmed);
    auto current = preview_package_removal(refreshed, names, confirmed.unused_days);
    if (!current.error.empty() || current.packages != confirmed.packages) {
        auto error = current.error;
        return {PackageRemovalState::changed, std::move(current), 0, std::move(error)};
    }

    const auto check = manager.removal_arguments(names, true);
    if (!check.empty()) {
        const auto result = run(check, false);
        if (result.status != 0) {
            return {PackageRemovalState::failed, {}, 0, command_failure(result, apt)};
        }
    }

    const auto arguments = manager.removal_arguments(names, false);
    const auto result = run(arguments, true);

    auto after = manager.scan_installed(options, apt ? run : manager.runner());
    if (!after.error.empty()) {
        return {PackageRemovalState::failed, {}, 0, std::move(after.error)};
    }
    std::size_t remaining = 0;
    for (const auto& name : names) {
        if (std::ranges::any_of(after.packages, [&](const auto& package) {
                return package.name == name;
            })) {
            ++remaining;
        }
    }
    const auto removed = names.size() - remaining;
    if (result.status != 0) {
        return {PackageRemovalState::failed, {}, removed, command_failure(result, apt)};
    }
    if (remaining != 0) {
        return {PackageRemovalState::failed, {}, removed, tr(apt ? "apt.recheck_failed" : "installed.recheck_failed")};
    }
    return {PackageRemovalState::completed, {}, removed, {}};
}

}  // namespace preen
