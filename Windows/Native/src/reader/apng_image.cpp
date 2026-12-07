#include "reader/apng_image.h"
#include "reader/gif_animation_decode_slot.h"
#include "reader/svg_advanced.h"

#include <algorithm>
#include <array>

namespace easymarkdown::reader {

bool has_apng_animation(std::span<const std::uint8_t> bytes, std::stop_token stop) noexcept {
    constexpr std::array<std::uint8_t, 8> png{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    constexpr std::array<std::uint8_t, 4> animated{'a', 'c', 'T', 'L'}, data{'I', 'D', 'A', 'T'}, end{'I', 'E', 'N', 'D'};
    if (!std::ranges::starts_with(bytes, png)) return false;
    bytes = bytes.subspan(png.size());
    while (bytes.size() >= 12 && !stop.stop_requested()) {
        const auto name = bytes.subspan(4, 4);
        if (std::ranges::equal(name, animated)) return true;
        if (std::ranges::equal(name, data) || std::ranges::equal(name, end)) return false;
        const auto size = (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
            (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
        if (size > bytes.size() - 12) return false;
        bytes = bytes.subspan(12u + static_cast<std::size_t>(size));
    }
    return false;
}

std::optional<GifAnimation> decode_apng_image(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode_apng_in_slot(bytes, stop, byte_budget) : std::nullopt;
}

std::optional<GifAnimation> decode_apng_in_slot(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget) {
    return svg::render_animated_png(bytes, stop, std::min(byte_budget, local_image_cache_bytes));
}

} // namespace easymarkdown::reader
