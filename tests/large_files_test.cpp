#include "preen/large_files.hpp"

#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using preen::find_large_files;
using preen::LargeFileOptions;
using preen::LargeFileResult;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        auto pattern = (fs::temp_directory_path() / "preen-large-XXXXXX").string();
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

void write_bytes(const fs::path& path, std::size_t size) {
    std::ofstream file(path, std::ios::binary);
    const std::string data(size, 'x');
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    require(file.good(), "fixture write failed");
}

void test_ranking(const fs::path& root) {
    fs::create_directories(root / "sub");
    write_bytes(root / "a.bin", 8 * 1024);
    write_bytes(root / "sub" / "b.bin", 16 * 1024);
    write_bytes(root / "sub" / "c.log", 4 * 1024);
    write_bytes(root / "small", 0);

    LargeFileOptions options;
    options.filter.min_bytes = 1024;
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && !result.cancelled, "ranking scan should succeed");
    require(result.matched_files == 3, "expected three files above the threshold");
    require(result.files.size() == 3, "expected all matching files");
    require(result.files[0].relative_path == fs::path("sub") / "b.bin" &&
                result.files[0].allocated_bytes == allocated(root / "sub" / "b.bin"),
            "largest file should rank first");
    require(result.files[1].relative_path == "a.bin" &&
                result.files[2].relative_path == fs::path("sub") / "c.log",
            "remaining files should be size ranked");
}

void test_filters(const fs::path& root) {
    fs::create_directories(root / "sub");
    fs::create_directories(root / "skip");
    write_bytes(root / "x.log", 4096);
    write_bytes(root / "a.bin", 8192);
    write_bytes(root / "sub" / "z.log", 12288);
    write_bytes(root / "skip" / "y.log", 16384);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.include_globs = {"*.log"};
    options.filter.exclude_globs = {"skip/*"};
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && result.matched_files == 2 && result.files.size() == 2,
            "include and exclude globs should select two files");
    require(result.files[0].relative_path == fs::path("sub") / "z.log" &&
                result.files[1].relative_path == "x.log",
            "filtered results should remain size ranked");
}

void test_limit(const fs::path& root) {
    write_bytes(root / "a", 16 * 1024);
    write_bytes(root / "b", 12 * 1024);
    write_bytes(root / "c", 8 * 1024);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 2;
    const auto result = find_large_files(root, options);

    require(result.matched_files == 3 && result.files.size() == 2,
            "limit should retain only the largest matches");
    require(result.files[0].relative_path == "a" && result.files[1].relative_path == "b",
            "limit should keep the largest two files");
}

void test_symlinks(const fs::path& root) {
    TempDirectory outside;
    write_bytes(outside.path / "large", 32 * 1024);
    fs::create_directory(outside.path / "dir");
    write_bytes(outside.path / "dir" / "nested", 32 * 1024);
    write_bytes(root / "real", 8192);
    fs::create_symlink(outside.path / "large", root / "file-link");
    fs::create_directory_symlink(outside.path, root / "dir-link");

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && result.files.size() == 1 &&
                result.files[0].relative_path == "real",
            "large-file scan must not follow file or directory symlinks");
}

void test_sparse(const fs::path& root) {
    const auto path = root / "sparse";
    const int fd = open(path.c_str(), O_CREAT | O_WRONLY, 0600);
    require(fd != -1, "sparse fixture open failed");
    require(ftruncate(fd, 16 * 1024 * 1024) == 0, "sparse fixture truncate failed");
    close(fd);
    if (allocated(path) >= fs::file_size(path)) {
        return;  // The test filesystem does not support sparse files.
    }

    LargeFileOptions options;
    options.filter.min_bytes = 1024 * 1024;
    const auto result = find_large_files(root, options);
    require(result.files.empty(), "sparse allocation, not apparent size, should drive the threshold");
}

void test_cancellation(const fs::path& root) {
    write_bytes(root / "a", 4096);
    write_bytes(root / "b", 4096);
    std::stop_source stop;
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.stop = stop.get_token();
    options.on_progress = [&](std::uint64_t) { stop.request_stop(); };
    const auto result = find_large_files(root, options);

    require(result.cancelled && result.visited == 1, "cancellation should stop after one visit");
    require(result.files.size() == 1 && result.files[0].relative_path == "a",
            "cancellation should keep the entry already visited");
}

void test_missing(const fs::path& root) {
    const auto missing = root / "missing";
    const auto result = find_large_files(missing);
    require(result.files.empty() && !result.cancelled, "missing root should have no results");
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
        if (name == "ranking") {
            test_ranking(root.path);
        } else if (name == "filters") {
            test_filters(root.path);
        } else if (name == "limit") {
            test_limit(root.path);
        } else if (name == "symlinks") {
            test_symlinks(root.path);
        } else if (name == "sparse") {
            test_sparse(root.path);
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
    return 0;
}
