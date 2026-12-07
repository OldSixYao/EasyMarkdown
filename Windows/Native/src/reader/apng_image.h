#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader {

[[nodiscard]] bool has_apng_animation(std::span<const std::uint8_t> bytes, std::stop_token stop = {}) noexcept;
[[nodiscard]] std::optional<GifAnimation> decode_apng_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop = {}, std::size_t byte_budget = local_image_cache_bytes / 2);
[[nodiscard]] std::optional<GifAnimation> decode_apng_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget);

} // namespace easymarkdown::reader
