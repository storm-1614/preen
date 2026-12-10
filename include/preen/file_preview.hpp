#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace preen {

enum class PreviewKind { none, text, image, binary };

struct PreviewImage {
    int width = 0;
    int height = 0;
    // Top-down RGB triples, width * height * 3 bytes.
    std::vector<std::uint8_t> rgb;

    [[nodiscard]] bool empty() const { return width <= 0 || height <= 0; }
};

struct PreviewSize {
    // Visible terminal columns available for the preview.
    int columns = 0;
    // Visible terminal rows available for the preview. Images are rendered
    // with two vertical pixels per row.
    int rows = 0;
};

struct FilePreview {
    PreviewKind kind = PreviewKind::none;
    // Text content, one entry per line, limited to the requested rows.
    std::vector<std::string> lines;
    PreviewImage image;
    // i18n key explaining why there is no content (binary, empty, failure).
    std::string note_key;
};

// Read a small preview for `path`: the first text lines, or a downscaled
// image thumbnail when PNG/JPEG support was compiled in. The result is
// bounded by `size` and never exposes raw control bytes.
[[nodiscard]] FilePreview load_file_preview(const std::filesystem::path& path,
                                            PreviewSize size);

}  // namespace preen
