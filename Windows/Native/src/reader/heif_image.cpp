#include "reader/heif_image.h"
#include "reader/gif_animation_decode_slot.h"
#include "reader/raster_frame_collector.h"

#include <algorithm>
#include <array>

namespace easymarkdown::reader {
namespace {

extern "C" std::uint32_t easymarkdown_heif_kind(const std::uint8_t* bytes, std::size_t size, KeepDecoding active,
    const void* context);
extern "C" bool easymarkdown_heif_decode(const std::uint8_t* bytes, std::size_t size, KeepDecoding active,
    ReceiveFrame receive, void* context);

std::uint32_t big_endian(std::span<const std::uint8_t> field) noexcept {
    return (static_cast<std::uint32_t>(field[0]) << 24) | (static_cast<std::uint32_t>(field[1]) << 16) |
        (static_cast<std::uint32_t>(field[2]) << 8) | static_cast<std::uint32_t>(field[3]);
}

bool image_brand(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::string_view images[]{"heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs",
        "mif1", "mif2", "msf1"};
    const std::string_view brand(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return std::ranges::contains(images, brand);
}

} // namespace

bool has_heif_signature(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::array<std::uint8_t, 4> ftyp{'f', 't', 'y', 'p'};
    if (bytes.size() < 16 || !std::ranges::starts_with(bytes.subspan(4), ftyp)) return false;
    const auto ordinary = big_endian(bytes.first(4));
    const bool extended = ordinary == 1u;
    const auto start = extended ? 16u : 8u;
    if (bytes.size() < start + 8) return false;
    const std::uint64_t size = extended ? (static_cast<std::uint64_t>(big_endian(bytes.subspan(8, 4))) << 32) |
        big_endian(bytes.subspan(12, 4)) : ordinary;
    if (size < start + 8 || size > bytes.size() || size > 4096 || (size - start) % 4 != 0) return false;
    if (image_brand(bytes.subspan(start, 4))) return true;
    for (std::size_t at = start + 8; at < size; at += 4) {
        if (image_brand(bytes.subspan(at, 4))) return true;
    }
    return false;
}

const wchar_t* heif_extension(std::span<const std::uint8_t> bytes, std::stop_token stop) {
    const auto active = [](const void* context) noexcept { return !static_cast<const std::stop_token*>(context)->stop_requested(); };
    switch (easymarkdown_heif_kind(bytes.data(), bytes.size(), active, &stop)) {
    case 1: return L".heic";
    case 2: return L".heif";
    case 3: return L".heics";
    default: return nullptr;
    }
}

std::optional<GifAnimation> decode_heif_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode_heif_in_slot(bytes, stop, byte_budget) : std::nullopt;
}

std::optional<GifAnimation> decode_heif_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget) {
    FrameCollector collector(stop, std::min(byte_budget, local_image_cache_bytes));
    const auto complete = easymarkdown_heif_decode(bytes.data(), bytes.size(), &FrameCollector::active,
        &FrameCollector::accept_timed, &collector);
    return collector.finish(complete);
}

} // namespace easymarkdown::reader
