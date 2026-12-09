#include "preen/pacman_cleanup.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

namespace fs = std::filesystem;
using namespace preen;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct PackageCache {
    fs::path root;
    fs::path archive;
    fs::path signature;
    enum class Preview { candidates, empty, malformed, failed };
    Preview mode = Preview::candidates;
    int remove_status = 0;
    int remove_calls = 0;
    unsigned expected_keep = 3;
    std::vector<std::string> expected_packages;

    PackageCache() {
        auto pattern = (fs::temp_directory_path() / "preen-pacman cache-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        root = pattern;
        archive = root / "example-1.0-1-x86_64.pkg.tar.zst";
        signature = fs::path(archive.native() + ".sig");
        std::ofstream(archive) << "archive";
        std::ofstream(signature) << "signature";
    }
    ~PackageCache() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    CommandOutput run(std::span<const std::string> args, bool interactive) {
        if (args.front() == "/usr/bin/pacman-conf") {
            require(!interactive && args.size() == 2 && args[1] == "CacheDir", "wrong config query");
            return {0, root.native() + "/\n"};
        }
        require(args.front() == "/usr/bin/paccache" && args.size() >= 6 &&
                args[2] == "--keep" && args[3] == std::to_string(expected_keep) &&
                args[4] == "--cachedir" && fs::path(args[5]) == root,
                "both commands must use the expected paths and retention");
        const auto separator = std::ranges::find(args, "--");
        const std::vector<std::string> packages(separator == args.end() ? separator : separator + 1,
                                                args.end());
        require(packages == expected_packages, "both commands must target precisely the selected package names");
        if (args[1] == "--remove") {
            require(interactive, "remove must give the native tool the terminal");
            ++remove_calls;
            if (remove_status == 0) {
                fs::remove(archive);
                fs::remove(signature);
            }
            return {remove_status, {}};
        }

        require(!interactive && args[1] == "--dryrun" &&
                std::ranges::find(args, "--null") != args.end(), "preview must be read-only and NUL-delimited");
        switch (mode) {
        case Preview::empty:
            return {0, "==> no candidate packages found for pruning\n"};
        case Preview::malformed:
            return {0, "unexpected output\n"};
        case Preview::failed:
            return {1, "mock configuration error"};
        case Preview::candidates: {
            std::string out = "==> Candidate packages:\n";
            out += signature.native();
            out += '\0';
            out += archive.native();
            out += '\0';
            out += "\n==> finished dry run: 1 candidates (disk space saved: 10 B)\n";
            return {0, out};
        }
        }
        throw std::runtime_error("unexpected mock mode");
    }

    PacmanRunner runner() {
        return [this](auto args, bool interactive) { return run(args, interactive); };
    }
};

void test_confirm_and_execute() {
    PackageCache cache;
    const auto plan = preview_pacman(cache.runner());
    require(plan.error.empty() && plan.candidates.size() == 2 && cache.remove_calls == 0,
            "preview should show package and signature without deleting");
    require(plan.candidates[0].package == "example" && plan.candidates[1].package == "example",
            "package archive and its signature should be grouped under the package name");
    require(clean_pacman(plan, cache.runner()).state == PacmanCleanupState::nothing_to_do &&
            cache.remove_calls == 0, "an unfiltered catalog is not a confirmed target");
    cache.expected_packages = {"example"};
    const auto selected = preview_pacman({3, {"example"}}, cache.runner());
    const auto report = clean_pacman(selected, cache.runner());
    require(report.state == PacmanCleanupState::completed && report.missing_after == 2 &&
            cache.remove_calls == 1, "unchanged targeted plan should execute once");
}

void test_targeted_policy() {
    PackageCache cache;
    cache.expected_keep = 0;
    cache.expected_packages = {"example"};
    const auto plan = preview_pacman({0, {"example"}}, cache.runner());
    require(plan.policy.keep == 0 && plan.policy.packages == cache.expected_packages &&
            plan.error.empty() && plan.candidates.size() == 2 && cache.remove_calls == 0,
            "targeted preview should preserve the explicit policy");
    const auto report = clean_pacman(plan, cache.runner());
    require(report.state == PacmanCleanupState::completed && report.missing_after == 2 &&
            cache.remove_calls == 1, "recheck and execution must preserve the exact selected policy");

    const auto invalid = preview_pacman({3, {"--force"}}, [](auto, bool) -> CommandOutput {
        throw std::runtime_error("invalid package name reached subprocess");
    });
    require(!invalid.error.empty(), "invalid package names must be rejected");
}

void test_changed() {
    PackageCache cache;
    cache.expected_packages = {"example"};
    const auto plan = preview_pacman({3, {"example"}}, cache.runner());
    std::ofstream(cache.archive, std::ios::app) << "changed after preview";
    const auto report = clean_pacman(plan, cache.runner());
    require(report.state == PacmanCleanupState::changed &&
            report.refreshed.candidates.size() == 2 && cache.remove_calls == 0,
            "same path with changed metadata requires another confirmation");
    cache.mode = PackageCache::Preview::empty;
    require(clean_pacman(plan, cache.runner()).state == PacmanCleanupState::changed &&
            cache.remove_calls == 0, "candidate set changes must not execute");
}

void test_error_and_empty() {
    PackageCache cache;
    cache.expected_packages = {"example"};
    const auto plan = preview_pacman({3, {"example"}}, cache.runner());
    cache.remove_status = 1;
    require(clean_pacman(plan, cache.runner()).state == PacmanCleanupState::failed &&
            cache.remove_calls == 1 && fs::exists(cache.archive), "authorization failure must be propagated");
    cache.mode = PackageCache::Preview::malformed;
    require(!preview_pacman({3, {"example"}}, cache.runner()).error.empty() &&
            clean_pacman(plan, cache.runner()).state == PacmanCleanupState::failed &&
            cache.remove_calls == 1, "unrecognized preview must prevent removal");
    cache.mode = PackageCache::Preview::failed;
    require(!preview_pacman({3, {"example"}}, cache.runner()).error.empty(), "failed subprocess must produce an error");
    cache.mode = PackageCache::Preview::empty;
    const auto empty = preview_pacman({3, {"example"}}, cache.runner());
    require(empty.error.empty() && empty.candidates.empty() &&
            clean_pacman(empty, cache.runner()).state == PacmanCleanupState::nothing_to_do,
            "empty preview must not run a privileged operation");
}

}  // namespace

int main() {
    try {
        test_confirm_and_execute();
        test_targeted_policy();
        test_changed();
        test_error_and_empty();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
