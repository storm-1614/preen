#include "preen/cache_cleanup.hpp"
#include "preen/disk_sources.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <string>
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
        auto pattern = (fs::temp_directory_path() / "preen-cache-locations-XXXXXX").string();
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

void write_file(const fs::path& path) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    require(!error, "fixture directory creation failed");
    std::ofstream file(path);
    file << "cache";
    require(file.good(), "fixture write failed");
}

preen::CleanupRules rules() {
    preen::CleanupRules result{};
    for (const auto base : {preen::CacheBase::cache, preen::CacheBase::data,
                            preen::CacheBase::config}) {
        preen::CacheDirectoryRule rule;
        rule.id = "app-cache";
        rule.label = "App cache";
        rule.base = base;
        rule.root = "app";
        rule.directories = {{std::regex("cache")}};
        result.directories.push_back(std::move(rule));
    }

    preen::CacheDirectoryRule flatpak;
    flatpak.id = "flatpak-cache";
    flatpak.label = "Flatpak cache";
    flatpak.base = preen::CacheBase::flatpak;
    flatpak.root = ".";
    flatpak.directories = {{std::regex(".+"), std::regex("cache")}};
    result.directories.push_back(std::move(flatpak));
    return result;
}

void test_base_filtering(const fs::path& root) {
    const auto cleanup = rules();
    const auto cache = root / ".cache";
    const auto data = root / ".local/share";
    const auto config = root / ".config";
    const auto flatpak = root / ".var/app";
    write_file(cache / "app/cache/entry");
    write_file(data / "app/cache/entry");
    write_file(config / "app/cache/entry");
    write_file(flatpak / "org.example.App/cache/entry");

    const auto cache_plan = preen::preview_user_cache(cache, cleanup, preen::CacheBase::cache);
    require(cache_plan.candidates().size() == 1, "cache base should find one directory");
    require(cache_plan.candidates().front().relative_path == fs::path("app/cache"),
            "cache candidate should keep the rule-relative path");

    const auto data_plan = preen::preview_user_cache(data, cleanup, preen::CacheBase::data);
    require(data_plan.candidates().size() == 1, "data base should find one directory");
    const std::array<std::size_t, 1> selected{0};
    const auto report = preen::clean_user_cache(data_plan, selected);
    require(report.size() == 1 && report.front().state == preen::CleanupState::removed,
            "data base cleanup should remove the cache directory");
    require(!fs::exists(data / "app/cache"), "data base cleanup should delete the candidate");

    const auto config_plan = preen::preview_user_cache(config, cleanup, preen::CacheBase::config);
    require(config_plan.candidates().size() == 1, "config base should find one directory");

    const auto flatpak_plan = preen::preview_user_cache(flatpak, cleanup, preen::CacheBase::flatpak);
    require(flatpak_plan.candidates().size() == 1, "flatpak base should find one directory");
    require(flatpak_plan.candidates().front().relative_path == fs::path("org.example.App/cache"),
            "flatpak rule should match below the app directory");

    require(preen::user_cache_path_supported("app/cache", cleanup, preen::CacheBase::cache),
            "cache rule should accept its relative path");
    require(!preen::user_cache_path_supported("app/cache", cleanup, preen::CacheBase::state),
            "a base without a rule must not accept the path");
    require(preen::user_cache_path_supported("org.example.App/cache", cleanup,
                                             preen::CacheBase::flatpak),
            "flatpak rule should accept an app cache path");
}

void test_location_discovery(const fs::path& root) {
    const auto home = root / "home";
    const auto cache = root / "xdg-cache";
    const auto data = root / "xdg-data";
    const auto config = root / "xdg-config";
    const auto state = root / "xdg-state";
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_CACHE_HOME", cache.c_str(), 1);
    setenv("XDG_DATA_HOME", data.c_str(), 1);
    setenv("XDG_CONFIG_HOME", config.c_str(), 1);
    setenv("XDG_STATE_HOME", state.c_str(), 1);

    const auto runner = [](auto, bool) { return preen::CommandOutput{0, ""}; };
    const auto application_cache_rows = [&](const std::vector<preen::DiskSource>& sources) {
        return std::ranges::count_if(sources, [](const auto& source) {
            return source.category == preen::DiskCategory::application_cache;
        });
    };
    const auto has_flatpak_source = [&](const std::vector<preen::DiskSource>& sources) {
        return std::ranges::any_of(sources, [](const auto& source) {
            return source.category == preen::DiskCategory::application_cache &&
                   source.cache_base == preen::CacheBase::flatpak;
        });
    };

    // Flatpak is optional: without ~/.var/app there must be no location, and
    // no overview row that would show up as "not found".
    const auto locations = preen::discover_cache_locations();
    require(locations.size() == 4, "expected cache, data, config and state locations");
    const auto contains = [&](preen::CacheBase base, const fs::path& path) {
        return std::ranges::any_of(locations, [&](const auto& location) {
            return location.base == base && location.path == path;
        });
    };
    require(contains(preen::CacheBase::cache, cache), "missing XDG cache location");
    require(contains(preen::CacheBase::data, data), "missing XDG data location");
    require(contains(preen::CacheBase::config, config), "missing XDG config location");
    require(contains(preen::CacheBase::state, state), "missing XDG state location");
    require(!contains(preen::CacheBase::flatpak, home / ".var/app"),
            "a missing Flatpak root must not be listed");

    const auto sources = preen::discover_disk_sources(runner);
    const auto system = std::ranges::find_if(sources, [](const auto& source) {
        return source.category == preen::DiskCategory::system_cache;
    });
    require(system != sources.end() && system->root == "/var/cache",
            "system cache row should point at /var/cache");
    require(application_cache_rows(sources) == 3,
            "bases without rules should not get an overview row");
    require(!has_flatpak_source(sources), "a missing Flatpak root must not get an overview row");

    // Once the Flatpak root exists it is discovered and listed again.
    fs::create_directories(home / ".var/app");
    const auto with_flatpak = preen::discover_cache_locations();
    require(with_flatpak.size() == 5, "expected the Flatpak location once it exists");
    require(std::ranges::any_of(with_flatpak, [&](const auto& location) {
                return location.base == preen::CacheBase::flatpak &&
                       location.path == home / ".var/app";
            }),
            "missing Flatpak location");
    const auto sources_with_flatpak = preen::discover_disk_sources(runner);
    require(application_cache_rows(sources_with_flatpak) == 4,
            "the existing Flatpak root should get an overview row");
    require(has_flatpak_source(sources_with_flatpak), "missing Flatpak overview row");
}

}  // namespace

int main() {
    Fixture fixture;
    test_base_filtering(fixture.root);
    test_location_discovery(fixture.root);
}
