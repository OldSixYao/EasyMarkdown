#pragma once

#include "reader/gif_animation.h"

#include <span>

namespace easymarkdown::reader {

[[nodiscard]] bool may_be_svg_image(std::span<const std::uint8_t> bytes) noexcept;

// Rasterizes self-contained SVG drawings to bounded premultiplied BGRA pixels.
[[nodiscard]] std::optional<LocalImage> decode_svg_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop = {}, SvgMedia media = {}, SvgViewport viewport = {});
[[nodiscard]] std::optional<GifAnimation> decode_svg_animation(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget = local_image_cache_bytes / 2, SvgMedia media = {}, SvgViewport viewport = {});

} // namespace easymarkdown::reader
