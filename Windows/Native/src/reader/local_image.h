#pragma once

#include "reader/svg_media.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <vector>

namespace easymarkdown::reader {

inline constexpr std::size_t local_image_cache_entries = 32;
inline constexpr std::size_t local_image_cache_bytes = 16 * 1024 * 1024;
inline constexpr std::size_t maximum_image_buffer_bytes = 64 * 1024 * 1024;
inline constexpr std::size_t maximum_local_image_source_bytes = maximum_image_buffer_bytes;
inline constexpr std::size_t maximum_vector_image_bytes = 2 * 1024 * 1024;
inline constexpr std::uint32_t maximum_image_frames = 300;
inline constexpr std::uint32_t maximum_image_pixels = 32'000'000;
inline constexpr std::uint32_t maximum_preview_image_edge = 1'280;

[[nodiscard]] constexpr bool admits_raster_image(std::uint32_t width, std::uint32_t height,
    std::uint32_t frames = 1) noexcept {
    return width != 0 && height != 0 && frames != 0 && frames <= maximum_image_frames &&
        width <= maximum_image_pixels / frames / height;
}

struct LocalImage {
    struct Size { float width, height; };

    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t source_width{};
    std::uint32_t source_height{};
    std::vector<std::uint8_t> pixels;
    bool viewport_dependent{};
    std::optional<Size> intrinsic_size;

    [[nodiscard]] std::uint32_t stride() const noexcept { return width * 4; }
    [[nodiscard]] std::size_t decoded_bytes() const noexcept { return pixels.size(); }
    [[nodiscard]] Size layout_size() const noexcept {
        return intrinsic_size.value_or(Size{static_cast<float>(source_width), static_cast<float>(source_height)});
    }
};

// Input is the on-disk document and the Markdown image destination.
// Pixels use the premultiplied BGRA format supported by Direct2D.
[[nodiscard]] std::optional<LocalImage> decode_local_image(const std::filesystem::path& document_path,
    std::wstring_view reference, std::stop_token stop = {}, SvgMedia media = {});
[[nodiscard]] std::optional<LocalImage> decode_image_bytes(std::vector<std::uint8_t> bytes, std::stop_token stop = {}, SvgMedia media = {});

// Identify a raster for the original-image action, which retains the encoded bytes.
[[nodiscard]] const wchar_t* original_raster_extension(std::span<std::uint8_t> bytes, std::stop_token stop = {});

} // namespace easymarkdown::reader
