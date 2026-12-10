#include "preen/system_cache.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

namespace {

namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct Fixture {
    fs::path root;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-system-cache-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        root = pattern;
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

void write_file(const fs::path& path, std::string_view text = "cache") {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    require(!error, "fixture directory creation failed");
    std::ofstream file(path);
    file << text;
    require(file.good(), "fixture write failed");
}

void test_whitelist() {
    const auto entries = preen::system_cache_whitelist();
    require(entries.size() == 4, "expected four system cache entries");
    std::set<std::string> ids;
    for (const auto& entry : entries) {
        require(ids.insert(entry.id).second, "duplicate system cache id");
        require(entry.path.is_absolute(), "system cache paths must be absolute");
        require(entry.path.parent_path() == "/var/cache", "system caches must live under /var/cache");
        require(!preen::system_cache_label(entry.id).empty(), "every entry needs a label");
    }
}

void test_helper_arguments(const fs::path& root) {
    const auto helper = root / "preen-system-cache-helper";
    setenv("PREEN_SYSTEM_CACHE_HELPER", helper.c_str(), 1);
    preen::SystemCacheEntry entry{"fontconfig", "/var/cache/fontconfig"};
    const auto arguments = preen::system_cache_helper_arguments(entry);
    require(arguments.size() == 3, "helper should receive three arguments");
    require(arguments[0] == helper.native(), "helper path should honor the test override");
    require(arguments[1] == "--clean", "helper should receive the clean verb");
    require(arguments[2] == "fontconfig", "helper should receive only the whitelist id");
    unsetenv("PREEN_SYSTEM_CACHE_HELPER");
}

void test_untrusted_helper(const fs::path& root) {
    const auto helper = root / "fake-helper";
    write_file(helper, "#!/bin/sh\n");
    setenv("PREEN_SYSTEM_CACHE_HELPER", helper.c_str(), 1);
    const std::vector<std::string> arguments{helper.native(), "--clean", "fontconfig"};
    const auto output = preen::run_system_cache_command(arguments, true);
    require(output.status != 0, "a user-owned helper must not be run through sudo");
    require(output.output.find("root-owned") != std::string::npos,
            "the error should explain the ownership requirement");
    unsetenv("PREEN_SYSTEM_CACHE_HELPER");
}

void test_clean_outcomes() {
    const std::vector<preen::SystemCacheEntry> selected{
        {"fontconfig", "/var/cache/fontconfig"},
        {"man", "/var/cache/man"},
    };
    std::vector<std::vector<std::string>> calls;
    const auto runner = [&](std::span<const std::string> arguments, bool interactive) {
        require(interactive, "system cache helper must run interactively");
        calls.emplace_back(arguments.begin(), arguments.end());
        if (arguments.back() == "man") {
            return preen::CommandOutput{1, "permission denied\n"};
        }
        return preen::CommandOutput{0, "cleaned=fontconfig\n"};
    };
    const auto outcomes = preen::clean_system_caches(selected, runner);
    require(calls.size() == 2, "runner should be called once per entry");
    require(outcomes.size() == 2, "one outcome per entry");
    require(outcomes[0].cleaned && outcomes[0].error.empty(), "fontconfig should be cleaned");
    require(!outcomes[1].cleaned && outcomes[1].error == "permission denied",
            "failure should keep the helper's first output line");
}

void test_clear_directory(const fs::path& root) {
    const auto cache = root / "cache";
    const auto outside = root / "outside";
    write_file(cache / "one");
    write_file(cache / "nested/two");
    write_file(outside / "keep");
    std::error_code error;
    fs::create_directory_symlink(outside, cache / "link", error);
    require(!error, "symlink fixture creation failed");

    error.clear();
    require(preen::clear_directory_contents(cache, error), "clear should succeed");
    require(!error, "clear should not report an error");
    require(fs::is_directory(cache), "clear must keep the cache directory itself");
    require(fs::is_empty(cache), "clear must remove every entry below the directory");
    require(fs::exists(outside / "keep"), "clear must not follow symlinks");
}

}  // namespace

int main() {
    test_whitelist();
    Fixture fixture;
    test_helper_arguments(fixture.root);
    test_untrusted_helper(fixture.root);
    test_clean_outcomes();
    test_clear_directory(fixture.root);
}
