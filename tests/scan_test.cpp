#include "preen/scan.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using preen::scan_directory;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        auto pattern = (fs::temp_directory_path() / "preen-test-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path = pattern;
    }

    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::uint64_t allocated(const fs::path& path) {
    struct stat status {};
    require(lstat(path.c_str(), &status) == 0, "lstat failed on fixture");
    return static_cast<std::uint64_t>(status.st_blocks) * 512;
}

void write_file(const fs::path& path) {
    std::ofstream file(path);
    file << "fixture";
    file.close();
    require(file.good(), "fixture write failed");
}

void test_tree(const fs::path& root) {
    fs::create_directories(root / "dir" / "nested");
    write_file(root / "dir" / "nested" / "file");
    write_file(root / "top");
    const auto expected_dir = allocated(root / "dir") + allocated(root / "dir" / "nested")
                              + allocated(root / "dir" / "nested" / "file");
    const auto result = scan_directory(root);

    require(result.issues.empty(), "reading the fixture should succeed");
    require(result.entries.size() == 2, "expected two immediate entries");
    require(result.entries[0].name == "dir" && result.entries[0].allocated_bytes == expected_dir,
            "directory should include all nested allocations");
    require(result.allocated_bytes == allocated(root) + expected_dir + allocated(root / "top"),
            "total should include root, subdirectories and files");
}

void test_hardlinks(const fs::path& root) {
    fs::create_directory(root / "a");
    fs::create_directory(root / "b");
    write_file(root / "b" / "file");
    fs::create_hard_link(root / "b" / "file", root / "a" / "link");
    const auto result = scan_directory(root);

    require(result.entries.size() == 2, "expected two hardlink branches");
    require(result.entries[0].name == "a" && result.entries[0].allocated_bytes ==
                allocated(root / "a") + allocated(root / "a" / "link"),
            "shared allocation should go to the first branch");
    require(result.entries[1].name == "b" && result.entries[1].allocated_bytes == allocated(root / "b"),
            "second hardlink should not count the shared allocation");
}

void test_sparse(const fs::path& root) {
    const auto path = root / "sparse";
    {
        std::ofstream file(path, std::ios::binary);
        file.seekp(16 * 1024 * 1024);
        file.put('x');
        file.close();
        require(file.good(), "sparse file write failed");
    }
    const auto result = scan_directory(root);

    require(allocated(path) < fs::file_size(path), "test filesystem must support sparse files");
    require(result.entries.size() == 1 && result.entries[0].allocated_bytes == allocated(path),
            "sparse file should use allocation, not apparent length");
}

void test_symlinks(const fs::path& root) {
    TempDirectory outside;
    fs::create_directory(outside.path / "child");
    write_file(outside.path / "file");
    fs::create_directory_symlink(outside.path, root / "external");
    fs::create_directory_symlink(root, root / "loop");
    const auto result = scan_directory(root);

    require(result.issues.empty(), "links should not produce traversal errors");
    require(result.entries.size() == 2, "expected both symlinks as entries");
    require(result.allocated_bytes == allocated(root) + allocated(root / "external") +
                allocated(root / "loop"),
            "symlink targets must not contribute to the total");
    require(!scan_directory(root / "external").issues.empty(), "root symlink must be rejected");
    require(!scan_directory((root / "external") / "").issues.empty(),
            "root symlink with trailing separator must be rejected");
    require(!scan_directory(root / "external" / "child").issues.empty(),
            "intermediate symlink in the input path must be rejected");
}

void test_permission(const fs::path& root) {
    if (geteuid() == 0) {
        return;
    }
    const auto unreadable = root / "unreadable";
    fs::create_directory(unreadable);
    write_file(unreadable / "file");
    write_file(root / "visible");
    require(chmod(unreadable.c_str(), 0000) == 0, "fixture chmod failed");
    const auto result = scan_directory(root);
    require(chmod(unreadable.c_str(), 0700) == 0, "restoring fixture permissions failed");

    require(result.issues.size() == 1 && result.issues.front().path == unreadable &&
                result.issues.front().error == std::errc::permission_denied,
            "partial scan should report the inaccessible directory");
    require(result.allocated_bytes == allocated(root) + allocated(unreadable) +
                allocated(root / "visible"),
            "partial scan should include known directory allocation and readable siblings");
}

void test_searchable_parent(const fs::path& root) {
    const auto parent = root / "searchable";
    const auto target = parent / "target";
    fs::create_directories(target);
    write_file(target / "visible");
    require(chmod(parent.c_str(), 0100) == 0, "fixture chmod failed");
    const auto result = scan_directory(target);
    require(chmod(parent.c_str(), 0700) == 0, "restoring fixture permissions failed");

    require(result.issues.empty() && result.entries.size() == 1,
            "finding the scan root should only require search access on its parents");
}

void test_progress(const fs::path& root) {
    fs::create_directory(root / "dir");
    write_file(root / "dir" / "a");
    write_file(root / "b");
    std::vector<std::uint64_t> visits;
    preen::ScanOptions options;
    options.on_progress = [&](std::uint64_t count) { visits.push_back(count); };
    const auto result = scan_directory(root, options);

    require(result.issues.empty() && !result.cancelled, "scan should complete");
    require(visits == std::vector<std::uint64_t>{1, 2, 3},
            "progress should count directories and files as they are visited");
}

void test_cancellation(const fs::path& root) {
    write_file(root / "a");
    write_file(root / "b");
    std::stop_source stop;
    const auto result = scan_directory(root, {
        stop.get_token(), [&](std::uint64_t) { stop.request_stop(); }
    });
    require(result.cancelled && result.entries.size() == 1 && result.entries.front().name == "a",
            "cancellation should keep the visited entry and skip further work");
    const auto pre_cancelled = scan_directory(root / "missing", {stop.get_token(), {}});
    require(pre_cancelled.cancelled && pre_cancelled.issues.empty(),
            "a pre-cancelled scan should not open the root");
}

void test_missing(const fs::path& root) {
    const auto missing = root / "missing";
    const auto result = scan_directory(missing);
    require(result.entries.empty() && result.allocated_bytes == 0, "missing root should have no usage");
    require(result.issues.size() == 1 && result.issues.front().path == missing &&
                result.issues.front().error == std::errc::no_such_file_or_directory,
            "missing root should report its path and error");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected a test name");
        const std::string_view name(argv[1]);
        const TempDirectory root;
        if (name == "tree") {
            test_tree(root.path);
        } else if (name == "hardlinks") {
            test_hardlinks(root.path);
        } else if (name == "sparse") {
            test_sparse(root.path);
        } else if (name == "symlinks") {
            test_symlinks(root.path);
        } else if (name == "permission") {
            test_permission(root.path);
        } else if (name == "searchable_parent") {
            test_searchable_parent(root.path);
        } else if (name == "progress") {
            test_progress(root.path);
        } else if (name == "cancellation") {
            test_cancellation(root.path);
        } else if (name == "missing") {
            test_missing(root.path);
        } else {
            throw std::runtime_error("unknown test");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
