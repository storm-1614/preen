#include "preen/file_preview.hpp"

#include <algorithm>
#include <array>
#include <csetjmp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string_view>
#include <system_error>

#ifdef PREEN_HAVE_JPEG
#include <jpeglib.h>
#endif

#ifdef PREEN_HAVE_PNG
#include <png.h>
#endif

namespace preen {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kTextBytes = 16 * 1024;
constexpr std::size_t kMaxTextLineBytes = 512;
constexpr std::uint64_t kMaxImagePixels = 48'000'000;
constexpr std::uint8_t kThumbnailBackground = 0x20;

bool looks_binary(std::string_view data) {
    if (data.find('\0') != std::string_view::npos) {
        return true;
    }
    std::size_t control = 0;
    for (const unsigned char byte : data) {
        if (byte == '\n' || byte == '\r' || byte == '\t' || byte == '\f' || byte == '\b' ||
            byte == 0x1B) {
            continue;
        }
        if (byte < 0x20 || byte == 0x7F) {
            ++control;
        }
    }
    return control * 20 > data.size();
}

bool valid_utf8(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead < 0x80) {
            ++index;
            continue;
        }
        int length = 0;
        if ((lead & 0xE0) == 0xC0) {
            if (lead < 0xC2) {
                return false;
            }
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            if (lead > 0xF4) {
                return false;
            }
            length = 4;
        } else {
            return false;
        }
        if (index + static_cast<std::size_t>(length) > text.size()) {
            return false;
        }
        for (int offset = 1; offset < length; ++offset) {
            if ((static_cast<unsigned char>(text[index + offset]) & 0xC0) != 0x80) {
                return false;
            }
        }
        index += static_cast<std::size_t>(length);
    }
    return true;
}

std::vector<std::string> text_lines(std::string_view data, int max_lines) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < data.size() && static_cast<int>(lines.size()) < max_lines) {
        std::size_t end = data.find('\n', start);
        if (end == std::string_view::npos) {
            end = data.size();
        }
        std::string line(data.substr(start, end - start));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string clean;
        clean.reserve(line.size());
        for (const char character : line) {
            const auto byte = static_cast<unsigned char>(character);
            if (character == '\t') {
                clean.append(4, ' ');
            } else if (byte < 0x20 || byte == 0x7F) {
                clean.push_back(' ');
            } else {
                clean.push_back(character);
            }
        }
        if (clean.size() > kMaxTextLineBytes) {
            clean.resize(kMaxTextLineBytes);
            while (!clean.empty() && (static_cast<unsigned char>(clean.back()) & 0xC0) == 0x80) {
                clean.pop_back();
            }
        }
        lines.push_back(std::move(clean));
        if (end == data.size()) {
            break;
        }
        start = end + 1;
    }
    return lines;
}

enum class ImageFormat { none, png, jpeg, other };

ImageFormat detect_image(std::string_view head) {
    if (head.size() >= 8 && head.substr(0, 8) == std::string_view("\x89PNG\r\n\x1a\n", 8)) {
        return ImageFormat::png;
    }
    if (head.size() >= 3 && static_cast<unsigned char>(head[0]) == 0xFF &&
        static_cast<unsigned char>(head[1]) == 0xD8 &&
        static_cast<unsigned char>(head[2]) == 0xFF) {
        return ImageFormat::jpeg;
    }
    if (head.size() >= 4 && (head.substr(0, 4) == "GIF8" || head.substr(0, 2) == "BM")) {
        return ImageFormat::other;
    }
    if (head.size() >= 12 && head.substr(0, 4) == "RIFF" && head.substr(8, 4) == "WEBP") {
        return ImageFormat::other;
    }
    return ImageFormat::none;
}

PreviewImage fit_image(const PreviewImage& source, int max_width, int max_height) {
    if (source.empty() || max_width <= 0 || max_height <= 0) {
        return {};
    }
    const double scale = std::min({1.0, static_cast<double>(max_width) / source.width,
                                   static_cast<double>(max_height) / source.height});
    PreviewImage result;
    result.width = std::clamp(static_cast<int>(std::lround(source.width * scale)), 1, max_width);
    result.height = std::clamp(static_cast<int>(std::lround(source.height * scale)), 1, max_height);
    result.rgb.resize(static_cast<std::size_t>(result.width) * result.height * 3);
    for (int y = 0; y < result.height; ++y) {
        const int y0 = static_cast<int>(static_cast<std::int64_t>(y) * source.height / result.height);
        const int y1 = std::max(y0 + 1, static_cast<int>(static_cast<std::int64_t>(y + 1) *
                                                         source.height / result.height));
        for (int x = 0; x < result.width; ++x) {
            const int x0 = static_cast<int>(static_cast<std::int64_t>(x) * source.width / result.width);
            const int x1 = std::max(x0 + 1, static_cast<int>(static_cast<std::int64_t>(x + 1) *
                                                             source.width / result.width));
            const int step_x = std::max(1, (x1 - x0) / 4);
            const int step_y = std::max(1, (y1 - y0) / 4);
            std::uint64_t red = 0;
            std::uint64_t green = 0;
            std::uint64_t blue = 0;
            std::uint64_t count = 0;
            for (int sy = y0; sy < y1; sy += step_y) {
                for (int sx = x0; sx < x1; sx += step_x) {
                    const auto* pixel = source.rgb.data() +
                                        (static_cast<std::size_t>(sy) * source.width + sx) * 3;
                    red += pixel[0];
                    green += pixel[1];
                    blue += pixel[2];
                    ++count;
                }
            }
            auto* target = result.rgb.data() +
                           (static_cast<std::size_t>(y) * result.width + x) * 3;
            target[0] = static_cast<std::uint8_t>(red / count);
            target[1] = static_cast<std::uint8_t>(green / count);
            target[2] = static_cast<std::uint8_t>(blue / count);
        }
    }
    return result;
}

#ifdef PREEN_HAVE_PNG
bool decode_png(const fs::path& path, PreviewImage& image) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (png == nullptr) {
        std::fclose(file);
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (info == nullptr) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        std::fclose(file);
        return false;
    }
    if (setjmp(png_jmpbuf(png)) != 0) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(file);
        return false;
    }
    png_init_io(png, file);
    png_read_info(png, info);
    png_uint_32 width = 0;
    png_uint_32 height = 0;
    int depth = 0;
    int color = 0;
    png_get_IHDR(png, info, &width, &height, &depth, &color, nullptr, nullptr, nullptr);
    if (width == 0 || height == 0 ||
        static_cast<std::uint64_t>(width) * height > kMaxImagePixels) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(file);
        return false;
    }
    if (color == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (color == PNG_COLOR_TYPE_GRAY && depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png);
    }
    if (png_get_valid(png, info, PNG_INFO_tRNS) != 0) {
        png_set_tRNS_to_alpha(png);
    }
    if (depth == 16) {
        png_set_strip_16(png);
    }
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    if ((color & PNG_COLOR_MASK_ALPHA) != 0 ||
        png_get_valid(png, info, PNG_INFO_tRNS) != 0) {
        png_color_16 background{};
        background.red = kThumbnailBackground;
        background.green = kThumbnailBackground;
        background.blue = kThumbnailBackground;
        png_set_background(png, &background, PNG_BACKGROUND_GAMMA_SCREEN, 0, 1.0);
    }
    png_read_update_info(png, info);
    const png_size_t row_bytes = png_get_rowbytes(png, info);
    const int channels = png_get_channels(png, info);
    if (channels < 3 || row_bytes < static_cast<png_size_t>(width) * 3) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(file);
        return false;
    }
    std::vector<png_byte> pixels(row_bytes * height);
    std::vector<png_bytep> rows(height);
    for (png_uint_32 y = 0; y < height; ++y) {
        rows[y] = pixels.data() + static_cast<std::size_t>(y) * row_bytes;
    }
    png_read_image(png, rows.data());
    png_read_end(png, nullptr);
    png_destroy_read_struct(&png, &info, nullptr);
    std::fclose(file);

    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    image.rgb.resize(static_cast<std::size_t>(width) * height * 3);
    for (png_uint_32 y = 0; y < height; ++y) {
        const png_byte* source = rows[y];
        auto* target = image.rgb.data() + static_cast<std::size_t>(y) * width * 3;
        for (png_uint_32 x = 0; x < width; ++x) {
            target[x * 3] = source[x * channels];
            target[x * 3 + 1] = source[x * channels + 1];
            target[x * 3 + 2] = source[x * channels + 2];
        }
    }
    return true;
}
#endif

#ifdef PREEN_HAVE_JPEG
struct JpegErrorManager {
    jpeg_error_mgr base{};
    jmp_buf jump{};
};

void jpeg_error_exit(j_common_ptr info) {
    auto* error = reinterpret_cast<JpegErrorManager*>(info->err);
    longjmp(error->jump, 1);
}

bool decode_jpeg(const fs::path& path, PreviewImage& image, int max_width, int max_height) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    jpeg_decompress_struct decoder{};
    JpegErrorManager error{};
    decoder.err = jpeg_std_error(&error.base);
    error.base.error_exit = jpeg_error_exit;
    if (setjmp(error.jump) != 0) {
        jpeg_destroy_decompress(&decoder);
        std::fclose(file);
        return false;
    }
    jpeg_create_decompress(&decoder);
    jpeg_stdio_src(&decoder, file);
    jpeg_read_header(&decoder, TRUE);
    int denominator = 1;
    while (denominator < 8 &&
           decoder.image_width / (denominator * 2) >= static_cast<unsigned>(max_width) &&
           decoder.image_height / (denominator * 2) >= static_cast<unsigned>(max_height)) {
        denominator *= 2;
    }
    decoder.scale_num = 1;
    decoder.scale_denom = denominator;
    decoder.out_color_space = JCS_RGB;
    jpeg_start_decompress(&decoder);
    const int width = static_cast<int>(decoder.output_width);
    const int height = static_cast<int>(decoder.output_height);
    if (width <= 0 || height <= 0 ||
        static_cast<std::uint64_t>(width) * height > kMaxImagePixels) {
        jpeg_destroy_decompress(&decoder);
        std::fclose(file);
        return false;
    }
    image.width = width;
    image.height = height;
    image.rgb.resize(static_cast<std::size_t>(width) * height * 3);
    std::vector<JSAMPLE> row(static_cast<std::size_t>(width) * 3);
    while (decoder.output_scanline < decoder.output_height) {
        const int y = static_cast<int>(decoder.output_scanline);
        JSAMPROW rows[1] = {row.data()};
        jpeg_read_scanlines(&decoder, rows, 1);
        std::memcpy(image.rgb.data() + static_cast<std::size_t>(y) * width * 3, row.data(),
                    static_cast<std::size_t>(width) * 3);
    }
    jpeg_finish_decompress(&decoder);
    jpeg_destroy_decompress(&decoder);
    std::fclose(file);
    return true;
}
#endif

}  // namespace

FilePreview load_file_preview(const fs::path& path, PreviewSize size) {
    FilePreview preview;
    if (size.columns <= 0 || size.rows <= 0) {
        return preview;
    }
    std::error_code error;
    if (fs::is_directory(path, error)) {
        return preview;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        preview.note_key = "preview.unavailable";
        return preview;
    }
    std::array<char, 16> head{};
    input.read(head.data(), static_cast<std::streamsize>(head.size()));
    const auto head_size = static_cast<std::size_t>(input.gcount());
    if (head_size == 0 && input.eof()) {
        preview.kind = PreviewKind::text;
        preview.note_key = "preview.empty";
        return preview;
    }
    const std::string_view header(head.data(), head_size);
    const ImageFormat format = detect_image(header);
    if (format == ImageFormat::png || format == ImageFormat::jpeg) {
        PreviewImage image;
        bool decoded = false;
#ifdef PREEN_HAVE_PNG
        if (format == ImageFormat::png) {
            decoded = decode_png(path, image);
        }
#endif
#ifdef PREEN_HAVE_JPEG
        if (format == ImageFormat::jpeg) {
            decoded = decode_jpeg(path, image, size.columns, size.rows * 2);
        }
#endif
        if (!decoded) {
            preview.note_key = "preview.image_failed";
            return preview;
        }
        preview.kind = PreviewKind::image;
        preview.image = fit_image(image, size.columns, size.rows * 2);
        if (preview.image.empty()) {
            preview.kind = PreviewKind::none;
            preview.note_key = "preview.image_failed";
        }
        return preview;
    }
    if (format == ImageFormat::other) {
        preview.note_key = "preview.image_unsupported";
        return preview;
    }

    input.clear();
    input.seekg(0);
    std::string data(kTextBytes, '\0');
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<std::size_t>(input.gcount()));
    if (looks_binary(data)) {
        preview.kind = PreviewKind::binary;
        preview.note_key = "preview.binary";
        return preview;
    }
    if (!valid_utf8(data)) {
        preview.kind = PreviewKind::binary;
        preview.note_key = "preview.binary";
        return preview;
    }
    preview.kind = PreviewKind::text;
    preview.lines = text_lines(data, size.rows);
    if (preview.lines.empty()) {
        preview.note_key = "preview.empty";
    }
    return preview;
}

}  // namespace preen
