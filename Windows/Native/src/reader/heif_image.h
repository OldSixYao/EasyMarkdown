#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader {

[[nodiscard]] bool has_heif_signature(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] const wchar_t* heif_extension(std::span<const std::uint8_t> bytes, std::stop_token stop);
[[nodiscard]] std::optional<GifAnimation> decode_heif_image(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget = local_image_cache_bytes / 2);
// The caller already holds the shared image-decoding slot.
[[nodiscard]] std::optional<GifAnimation> decode_heif_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget);

} // namespace easymarkdown::reader
