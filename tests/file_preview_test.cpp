#include "preen/file_preview.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

fs::path make_file(const fs::path& directory, const std::string& name,
                   const std::string& content) {
    const auto path = directory / name;
    std::ofstream output(path, std::ios::binary);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    return path;
}

void test_text(const fs::path& directory) {
    const auto path = make_file(directory, "notes.txt", "hello\nworld\n");
    const auto preview = preen::load_file_preview(path, {40, 5});
    check(preview.kind == preen::PreviewKind::text, "text kind");
    check(preview.lines.size() == 2, "text line count");
    if (preview.lines.size() == 2) {
        check(preview.lines[0] == "hello", "text first line");
        check(preview.lines[1] == "world", "text second line");
    }
    check(preview.note_key.empty(), "text has no note");
}

void test_tabs_and_controls(const fs::path& directory) {
    const auto path = make_file(directory, "tabs.txt", "a\tb\nx\x1b[31my\n");
    const auto preview = preen::load_file_preview(path, {40, 5});
    check(preview.kind == preen::PreviewKind::text, "control text kind");
    check(preview.lines.size() == 2, "control text line count");
    if (preview.lines.size() == 2) {
        check(preview.lines[0] == "a    b", "tab expanded");
        check(preview.lines[1].find('\x1b') == std::string::npos, "escape removed");
    }
}

void test_binary(const fs::path& directory) {
    const auto path = make_file(directory, "blob.bin", std::string("abc\0def", 7));
    const auto preview = preen::load_file_preview(path, {40, 5});
    check(preview.kind == preen::PreviewKind::binary, "binary kind");
    check(preview.note_key == "preview.binary", "binary note");
}

void test_empty(const fs::path& directory) {
    const auto path = make_file(directory, "empty.txt", "");
    const auto preview = preen::load_file_preview(path, {40, 5});
    check(preview.kind == preen::PreviewKind::text, "empty kind");
    check(preview.note_key == "preview.empty", "empty note");
}

void test_line_limit(const fs::path& directory) {
    std::string content;
    for (int i = 0; i < 20; ++i) {
        content += "line " + std::to_string(i) + "\n";
    }
    const auto path = make_file(directory, "many.txt", content);
    const auto preview = preen::load_file_preview(path, {40, 3});
    check(preview.lines.size() == 3, "line limit");
    if (preview.lines.size() == 3) {
        check(preview.lines[2] == "line 2", "line order");
    }
}

void test_directory(const fs::path& directory) {
    const auto path = directory / "subdir";
    fs::create_directory(path);
    const auto preview = preen::load_file_preview(path, {40, 5});
    check(preview.kind == preen::PreviewKind::none, "directory has no preview");
}

#ifdef PREEN_HAVE_PNG
constexpr std::array<std::uint8_t, 75> kPng{
    137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2, 0, 0, 0, 2, 8, 2,
    0, 0, 0, 253, 212, 154, 115, 0, 0, 0, 18, 73, 68, 65, 84, 120, 218, 99, 248, 207, 192, 192,
    0, 194, 12, 255, 129, 0, 0, 31, 238, 5, 251, 241, 171, 186, 119, 0, 0, 0, 0, 73, 69, 78, 68,
    174, 66, 96, 130};

void test_png(const fs::path& directory) {
    const auto path = directory / "pixels.png";
    {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(kPng.data()),
                     static_cast<std::streamsize>(kPng.size()));
    }
    const auto preview = preen::load_file_preview(path, {10, 5});
    check(preview.kind == preen::PreviewKind::image, "png kind");
    check(preview.image.width == 2 && preview.image.height == 2, "png size");
    if (preview.image.rgb.size() >= 12) {
        check(preview.image.rgb[0] == 255 && preview.image.rgb[1] == 0 &&
                  preview.image.rgb[2] == 0,
              "png first pixel");
        check(preview.image.rgb[3] == 0 && preview.image.rgb[4] == 255 &&
                  preview.image.rgb[5] == 0,
              "png second pixel");
        check(preview.image.rgb[6] == 0 && preview.image.rgb[7] == 0 &&
                  preview.image.rgb[8] == 255,
              "png third pixel");
    }
    const auto tiny = preen::load_file_preview(path, {1, 1});
    check(tiny.kind == preen::PreviewKind::image, "png tiny kind");
    check(tiny.image.width == 1 && tiny.image.height == 1, "png tiny size");
    if (!tiny.image.rgb.empty()) {
        check(tiny.image.rgb[0] > 120 && tiny.image.rgb[0] < 135, "png average red");
    }
}
#endif

}  // namespace

int main() {
    const auto directory = fs::temp_directory_path() /
                           ("preen-file-preview-" + std::to_string(::getpid()));
    std::error_code error;
    fs::remove_all(directory, error);
    fs::create_directories(directory, error);

    test_text(directory);
    test_tabs_and_controls(directory);
    test_binary(directory);
    test_empty(directory);
    test_line_limit(directory);
    test_directory(directory);
#ifdef PREEN_HAVE_PNG
    test_png(directory);
#endif

    fs::remove_all(directory, error);
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    return 0;
}
