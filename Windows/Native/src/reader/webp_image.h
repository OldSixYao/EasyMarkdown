#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader {

[[nodiscard]] bool has_webp_signature(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] bool recognizes_webp(std::span<const std::uint8_t> bytes, std::stop_token stop);

// WebP shares the reader's bounded frame-patch playback with GIF.
[[nodiscard]] std::optional<GifAnimation> decode_webp_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop = {}, std::size_t byte_budget = local_image_cache_bytes / 2);

// The caller already owns the common raster decoding slot.
[[nodiscard]] std::optional<GifAnimation> decode_webp_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget);

} // namespace easymarkdown::reader
