#include "reader/webp_image.h"

#include "reader/gif_animation_composition.h"
#include "reader/gif_animation_decode_slot.h"

#include <webp/decode.h>
#include <webp/demux.h>

#include <algorithm>
#include <array>
#include <memory>

namespace easymarkdown::reader {
namespace {

using namespace std::chrono_literals;
using gif::FrameRect;
using Demuxer = std::unique_ptr<WebPDemuxer, decltype(&WebPDemuxDelete)>;

struct Size { std::uint32_t width{}, height{}; };

struct Frame {
    std::span<const std::uint8_t> fragment;
    FrameRect bounds;
    std::chrono::milliseconds duration;
    bool blend{}, clear{};
};

struct WebpImage {
    Size source;
    Size preview;
    std::optional<std::uint16_t> repeats;
    std::vector<Frame> frames;
};

std::uint32_t scale(std::uint32_t coordinate, std::uint32_t from, std::uint32_t to) noexcept {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(coordinate) * to + from / 2u) / from);
}

Size preview_size(Size source) noexcept {
    const auto edge = std::max(source.width, source.height);
    if (edge <= maximum_preview_image_edge) return source;
    return {std::max(1u, scale(source.width, edge, maximum_preview_image_edge)),
        std::max(1u, scale(source.height, edge, maximum_preview_image_edge))};
}

Demuxer demux_webp(std::span<const std::uint8_t> bytes) noexcept {
    const WebPData source{bytes.data(), bytes.size()};
    return {WebPDemux(&source), &WebPDemuxDelete};
}

bool bounded_animation_chunks(std::span<const std::uint8_t> bytes, std::stop_token stop) noexcept {
    const auto word = [](std::span<const std::uint8_t, 4> value) {
        return static_cast<std::uint32_t>(value[0]) | (static_cast<std::uint32_t>(value[1]) << 8) |
            (static_cast<std::uint32_t>(value[2]) << 16) | (static_cast<std::uint32_t>(value[3]) << 24);
    };
    const auto riff_size = word(bytes.subspan<4, 4>());
    if (riff_size < 4 || riff_size > bytes.size() - 8) return false;
    auto chunks = bytes.subspan(12, riff_size - 4u);
    constexpr std::array<std::uint8_t, 4> frame{'A', 'N', 'M', 'F'};
    unsigned count = 0;
    while (!chunks.empty()) {
        if (stop.stop_requested() || chunks.size() < 8) return false;
        const auto size = word(chunks.subspan<4, 4>());
        const auto padded = static_cast<std::uint64_t>(size) + (size & 1u);
        if (padded > chunks.size() - 8) return false;
        if (std::ranges::starts_with(chunks, frame) && ++count > maximum_image_frames) return false;
        chunks = chunks.subspan(8 + static_cast<std::size_t>(padded));
    }
    return count != 0;
}

std::optional<WebPBitstreamFeatures> features_for(std::span<const std::uint8_t> bytes, std::stop_token stop) noexcept {
    if (stop.stop_requested() || bytes.size() > maximum_image_buffer_bytes || !has_webp_signature(bytes)) return std::nullopt;
    WebPBitstreamFeatures features{};
    return WebPGetFeatures(bytes.data(), bytes.size(), &features) == VP8_STATUS_OK &&
        features.width > 0 && features.height > 0 ? std::optional(features) : std::nullopt;
}

std::optional<Frame> describe_frame(const WebPIterator& item, Size source, Size preview) noexcept {
    if (!item.complete || !item.fragment.bytes || item.fragment.size == 0 || item.x_offset < 0 || item.y_offset < 0 ||
        item.width <= 0 || item.height <= 0) return std::nullopt;
    const auto x = static_cast<std::uint32_t>(item.x_offset), y = static_cast<std::uint32_t>(item.y_offset);
    const auto width = static_cast<std::uint32_t>(item.width), height = static_cast<std::uint32_t>(item.height);
    if (x >= source.width || y >= source.height || width > source.width - x || height > source.height - y) return std::nullopt;
    const auto bounds = FrameRect{scale(x, source.width, preview.width), scale(y, source.height, preview.height),
        scale(x + width, source.width, preview.width), scale(y + height, source.height, preview.height)};
    const auto delay = std::chrono::milliseconds(item.duration);
    return Frame{{item.fragment.bytes, item.fragment.size}, bounds, delay < 20ms ? 100ms : delay,
        item.blend_method == WEBP_MUX_BLEND, item.dispose_method == WEBP_MUX_DISPOSE_BACKGROUND};
}

std::optional<WebpImage> inspect_frames(const WebPDemuxer& image, bool animated, std::stop_token stop) {
    const Size source{WebPDemuxGetI(&image, WEBP_FF_CANVAS_WIDTH), WebPDemuxGetI(&image, WEBP_FF_CANVAS_HEIGHT)};
    const auto count = WebPDemuxGetI(&image, WEBP_FF_FRAME_COUNT);
    if (!admits_raster_image(source.width, source.height, count)) return std::nullopt;
    const auto preview = preview_size(source);
    WebpImage result{source, preview, {}, {}};
    const auto plays = WebPDemuxGetI(&image, WEBP_FF_LOOP_COUNT);
    if (animated && plays != 1) result.repeats = static_cast<std::uint16_t>(plays == 0 ? 0 : plays - 1);
    result.frames.reserve(count);
    for (std::uint32_t index = 1; index <= count; ++index) {
        WebPIterator item{};
        if (stop.stop_requested() || !WebPDemuxGetFrame(&image, static_cast<int>(index), &item)) return std::nullopt;
        const auto frame = describe_frame(item, source, preview);
        WebPDemuxReleaseIterator(&item);
        if (!frame) return std::nullopt;
        result.frames.push_back(*frame);
    }
    return result;
}

bool decode_pixels(std::span<const std::uint8_t> bytes, std::span<std::uint8_t> pixels, FrameRect bounds,
    std::stop_token stop) noexcept {
    if (stop.stop_requested()) return false;
    WebPDecoderConfig config{};
    if (!WebPInitDecoderConfig(&config)) return false;
    config.output.colorspace = MODE_bgrA;
    config.output.is_external_memory = 1;
    config.output.u.RGBA = {pixels.data(), static_cast<int>(bounds.width() * 4u), pixels.size()};
    config.options.use_scaling = 1;
    config.options.scaled_width = static_cast<int>(bounds.width());
    config.options.scaled_height = static_cast<int>(bounds.height());
    // Small appends let the reader discard work between decoder calls. The decoder can
    // still spend time processing a compressed block within one call.
    const std::unique_ptr<WebPIDecoder, decltype(&WebPIDelete)> decoder(WebPIDecode(nullptr, 0, &config), &WebPIDelete);
    if (!decoder) return false;
    constexpr std::size_t input_step = 32 * 1024;
    while (!bytes.empty()) {
        if (stop.stop_requested()) return false;
        const auto next = bytes.first(std::min(bytes.size(), input_step));
        const auto status = WebPIAppend(decoder.get(), next.data(), next.size());
        if (status != VP8_STATUS_SUSPENDED) return status == VP8_STATUS_OK && !stop.stop_requested();
        bytes = bytes.subspan(next.size());
    }
    return false;
}

bool draw_frame(LocalImage& canvas, const Frame& frame, std::stop_token stop) {
    if (frame.bounds.empty()) return !stop.stop_requested();
    std::vector<std::uint8_t> pixels(frame.bounds.bytes());
    if (!decode_pixels(frame.fragment, pixels, frame.bounds, stop)) return false;
    if (frame.blend) gif::overlay(canvas, frame.bounds, pixels);
    else gif::restore(canvas, frame.bounds, pixels);
    return true;
}

std::optional<std::vector<GifFramePatch>> animate(LocalImage& canvas, std::span<const Frame> frames,
    std::size_t remaining, std::stop_token stop) {
    std::vector<GifFramePatch> patches;
    patches.reserve(frames.size() - 1);
    for (std::size_t index = 1; index < frames.size(); ++index) {
        if (stop.stop_requested()) return std::nullopt;
        const auto& previous = frames[index - 1];
        const auto& next = frames[index];
        const auto dirty = previous.clear ? gif::unite(previous.bounds, next.bounds) : next.bounds;
        const auto prior = gif::read_pixels(canvas, dirty);
        // WebP composition starts transparent and disposal clears to transparent,
        // as in the upstream WebP animation decoder.
        if (previous.clear) gif::fill(canvas, previous.bounds, {});
        if (!draw_frame(canvas, next, stop)) return std::nullopt;
        const auto changed = gif::changed_pixels(canvas, dirty, prior);
        if (changed.bytes() > remaining) return std::nullopt;
        patches.push_back({changed.left, changed.top, changed.width(), changed.height(),
            gif::read_pixels(canvas, changed), next.duration});
        remaining -= changed.bytes();
    }
    return patches;
}

} // namespace

bool has_webp_signature(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::array<std::uint8_t, 4> riff{'R', 'I', 'F', 'F'}, webp{'W', 'E', 'B', 'P'};
    return bytes.size() >= 12 && std::ranges::starts_with(bytes, riff) && std::ranges::starts_with(bytes.subspan(8), webp);
}

bool recognizes_webp(std::span<const std::uint8_t> bytes, std::stop_token stop) {
    if (stop.stop_requested() || !features_for(bytes, stop)) return false;
    return demux_webp(bytes) && !stop.stop_requested();
}

std::optional<GifAnimation> decode_webp_image(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode_webp_in_slot(bytes, stop, byte_budget) : std::nullopt;
}

std::optional<GifAnimation> decode_webp_in_slot(std::span<const std::uint8_t> bytes, std::stop_token stop,
    std::size_t byte_budget) {
    const auto features = features_for(bytes, stop);
    if (!features || !admits_raster_image(static_cast<std::uint32_t>(features->width),
            static_cast<std::uint32_t>(features->height))) return std::nullopt;
    if (features->has_animation && !bounded_animation_chunks(bytes, stop)) return std::nullopt;
    const auto decoder = demux_webp(bytes);
    if (!decoder) return std::nullopt;
    const auto input = inspect_frames(*decoder, features->has_animation != 0, stop);
    if (!input) return std::nullopt;
    LocalImage canvas{input->preview.width, input->preview.height, input->source.width, input->source.height,
        std::vector<std::uint8_t>(static_cast<std::size_t>(input->preview.width) * input->preview.height * 4u)};
    const auto& first = input->frames.front();
    if (!draw_frame(canvas, first, stop) || stop.stop_requested()) return std::nullopt;
    const auto budget = std::min(byte_budget, local_image_cache_bytes);
    if (input->frames.size() == 1 || budget < canvas.decoded_bytes()) {
        return GifAnimation{std::move(canvas), {first.duration, {}, {}}};
    }
    GifAnimation result{canvas, {first.duration, {}, {}}};
    auto sequence = animate(canvas, input->frames, budget - canvas.decoded_bytes(), stop);
    if (stop.stop_requested()) return std::nullopt;
    if (sequence) result.sequence = {first.duration, input->repeats, std::move(*sequence)};
    return result;
}

} // namespace easymarkdown::reader
