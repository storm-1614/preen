#include "preen/i18n.hpp"
#include "preen/system_cache.hpp"

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

int usage() {
    std::cerr << preen::tr("system_cache.helper_usage") << '\n';
    return 2;
}

int fail(const std::string& message) {
    std::cerr << message << '\n';
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace preen;

    if (argc != 3 || std::string_view(argv[1]) != "--clean") {
        return usage();
    }
    if (geteuid() != 0) {
        return fail(tr("system_cache.helper_root"));
    }

    const std::string_view id(argv[2]);
    const auto entries = system_cache_whitelist();
    const auto found = std::ranges::find_if(entries, [&](const auto& entry) {
        return entry.id == id;
    });
    if (found == entries.end()) {
        return fail(trf("system_cache.helper_unknown", id));
    }
    if (found->path.parent_path() != "/var/cache") {
        return fail(trf("system_cache.helper_outside", found->path.native()));
    }

    std::error_code error;
    const auto cache_root = fs::canonical("/var/cache", error);
    if (error || cache_root != "/var/cache") {
        return fail(trf("system_cache.helper_root_error", error.message()));
    }
    const auto parent = fs::canonical(found->path.parent_path(), error);
    if (error || parent != cache_root) {
        return fail(trf("system_cache.helper_outside", found->path.native()));
    }

    struct stat status {};
    if (lstat(found->path.c_str(), &status) == -1) {
        return fail(trf("system_cache.helper_error", found->path.native(),
                        std::error_code(errno, std::generic_category()).message()));
    }
    if (!S_ISDIR(status.st_mode) || status.st_uid != 0) {
        return fail(trf("system_cache.helper_not_directory", found->path.native()));
    }
    struct stat root_status {};
    if (stat("/var/cache", &root_status) == -1 || status.st_dev != root_status.st_dev) {
        return fail(trf("system_cache.helper_cross_device", found->path.native()));
    }

    if (!clear_directory_contents(found->path, error)) {
        return fail(trf("system_cache.helper_error", found->path.native(), error.message()));
    }
    std::cout << "cleaned=" << found->id << '\n';
    return 0;
}
