#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader {

[[nodiscard]] bool has_avif_signature(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] bool recognizes_avif(std::span<const std::uint8_t> bytes, std::stop_token stop);
[[nodiscard]] std::optional<GifAnimation> decode_avif_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget = local_image_cache_bytes / 2);
// The caller holds the shared image-decoding slot.
[[nodiscard]] std::optional<GifAnimation> decode_avif_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget);

} // namespace easymarkdown::reader
