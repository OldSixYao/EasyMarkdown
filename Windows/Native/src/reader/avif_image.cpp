#include "reader/avif_image.h"

#include "reader/gif_animation_composition.h"
#include "reader/gif_animation_decode_slot.h"

#include <avif/avif.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace easymarkdown::reader {
namespace {

using namespace std::chrono_literals;
using Decoder = std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)>;

constexpr std::uint32_t maximum_avif_dimension = 16'384;

struct Size {
    std::uint32_t width{}, height{};
};

struct Point {
    std::uint32_t x{}, y{};
};

struct Geometry {
    avifCropRect crop;
    Size display;
    Size preview;
    unsigned rotation;
    std::optional<unsigned> mirror;
};

bool admitted_frame(const avifDecoder& decoder) noexcept {
    const auto* image = decoder.image;
    return image && decoder.imageCount > 0 && image->width <= maximum_avif_dimension && image->height <= maximum_avif_dimension &&
        admits_raster_image(image->width, image->height, static_cast<std::uint32_t>(decoder.imageCount));
}

Decoder open_decoder(std::span<const std::uint8_t> bytes, std::stop_token stop) {
    Decoder decoder(nullptr, avifDecoderDestroy);
    if (stop.stop_requested() || bytes.size() > maximum_image_buffer_bytes || !has_avif_signature(bytes)) return decoder;
    decoder.reset(avifDecoderCreate());
    if (!decoder) return decoder;
    decoder->codecChoice = AVIF_CODEC_CHOICE_DAV1D;
    decoder->maxThreads = 1;
    decoder->ignoreExif = AVIF_TRUE;
    decoder->ignoreXMP = AVIF_TRUE;
    decoder->imageCountLimit = maximum_image_frames;
    decoder->imageDimensionLimit = maximum_avif_dimension;
    decoder->imageSizeLimit = maximum_image_pixels;
    if (avifDecoderSetIOMemory(decoder.get(), bytes.data(), bytes.size()) != AVIF_RESULT_OK ||
        avifDecoderParse(decoder.get()) != AVIF_RESULT_OK || !admitted_frame(*decoder) || stop.stop_requested()) {
        decoder.reset();
        return decoder;
    }
    // Also limit the actual AV1 picture, even if the bitstream disagrees with the container.
    decoder->imageSizeLimit = maximum_image_pixels / static_cast<std::uint32_t>(decoder->imageCount);
    return decoder;
}

std::uint32_t scale_edge(std::uint32_t edge, std::uint32_t longest) noexcept {
    return std::max(1u, (edge * maximum_preview_image_edge + longest / 2u) / longest);
}

std::optional<Geometry> geometry(const avifImage& image) noexcept {
    avifCropRect crop{0, 0, image.width, image.height};
    avifDiagnostics diagnostics{};
    if ((image.transformFlags & AVIF_TRANSFORM_CLAP) != 0 &&
        !avifCropRectFromCleanApertureBox(&crop, &image.clap, image.width, image.height, &diagnostics)) return std::nullopt;
    if (crop.width == 0 || crop.height == 0) return std::nullopt;
    const auto rotation = (image.transformFlags & AVIF_TRANSFORM_IROT) ? image.irot.angle : 0u;
    const std::optional<unsigned> mirror = (image.transformFlags & AVIF_TRANSFORM_IMIR)
        ? std::optional<unsigned>(image.imir.axis) : std::nullopt;
    if (rotation > 3 || (mirror && *mirror > 1)) return std::nullopt;
    const Size display = rotation % 2u == 0 ? Size{crop.width, crop.height} : Size{crop.height, crop.width};
    const auto longest = std::max(display.width, display.height);
    const auto preview = longest <= maximum_preview_image_edge ? display
        : Size{scale_edge(display.width, longest), scale_edge(display.height, longest)};
    return Geometry{crop, display, preview, rotation, mirror};
}

Point source_point(const Geometry& geometry, std::uint32_t x, std::uint32_t y) noexcept {
    if (geometry.mirror == 1u) x = geometry.display.width - 1u - x;
    if (geometry.mirror == 0u) y = geometry.display.height - 1u - y;
    const auto& crop = geometry.crop;
    switch (geometry.rotation) {
    case 1: return {crop.x + crop.width - 1u - y, crop.y + x};
    case 2: return {crop.x + crop.width - 1u - x, crop.y + crop.height - 1u - y};
    case 3: return {crop.x + y, crop.y + crop.height - 1u - x};
    default: return {crop.x + x, crop.y + y};
    }
}

bool reformat(const avifImage& image, std::span<std::uint8_t> pixels) noexcept {
    avifRGBImage output{};
    avifRGBImageSetDefaults(&output, &image);
    output.depth = 8;
    output.format = AVIF_RGB_FORMAT_BGRA;
    output.alphaPremultiplied = AVIF_TRUE;
    output.maxThreads = 1;
    output.rowBytes = image.width * 4u;
    output.pixels = pixels.data();
    return avifImageYUVToRGB(&image, &output) == AVIF_RESULT_OK;
}

bool is_identity(const Geometry& layout) noexcept {
    return layout.rotation == 0 && !layout.mirror;
}

void sample_box(std::span<const std::uint8_t> pixels, std::uint32_t stride, const Geometry& geometry,
    std::uint32_t x, std::uint32_t y, std::span<std::uint8_t, 4> destination) noexcept {
    const auto left = x * geometry.display.width / geometry.preview.width;
    const auto right = (x + 1u) * geometry.display.width / geometry.preview.width;
    const auto top = y * geometry.display.height / geometry.preview.height;
    const auto bottom = (y + 1u) * geometry.display.height / geometry.preview.height;
    const auto near = source_point(geometry, left, top);
    const auto far = source_point(geometry, right - 1u, bottom - 1u);
    const auto [first_x, last_x] = std::minmax(near.x, far.x);
    const auto [first_y, last_y] = std::minmax(near.y, far.y);
    std::array<std::uint64_t, 4> sum{};
    for (std::uint32_t row = first_y; row <= last_y; ++row) {
        const auto start = row * stride + first_x * 4u;
        for (std::uint32_t offset = start; offset < start + (last_x - first_x + 1u) * 4u; offset += 4) {
            for (std::size_t channel = 0; channel < sum.size(); ++channel) sum[channel] += pixels[offset + channel];
        }
    }
    const auto count = (right - left) * (bottom - top);
    for (std::size_t channel = 0; channel < sum.size(); ++channel) {
        destination[channel] = static_cast<std::uint8_t>((sum[channel] + count / 2u) / count);
    }
}

bool fill_preview(const avifImage& image, Geometry layout, LocalImage& result, std::stop_token stop) {
    const bool needs_upsampling = avifCropRectRequiresUpsampling(&layout.crop, image.yuvFormat) != 0;
    using Image = std::unique_ptr<avifImage, decltype(&avifImageDestroy)>;
    const Image view(needs_upsampling ? nullptr : avifImageCreateEmpty(), avifImageDestroy);
    const auto* input = &image;
    if (!needs_upsampling) {
        // The view borrows the decoded planes. Scaling allocates only the smaller planes and leaves decoder memory untouched.
        if (!view || avifImageSetViewRect(view.get(), &image, &layout.crop) != AVIF_RESULT_OK) return false;
        const bool swap_axes = layout.rotation % 2u != 0;
        const auto width = swap_axes ? result.height : result.width;
        const auto height = swap_axes ? result.width : result.height;
        avifDiagnostics diagnostics{};
        if (avifImageScale(view.get(), width, height, &diagnostics) != AVIF_RESULT_OK || stop.stop_requested()) return false;
        if (is_identity(layout)) return reformat(*view, result.pixels) && !stop.stop_requested();
        layout.crop = {0, 0, width, height};
        layout.display = layout.preview;
        input = view.get();
    }
    std::vector<std::uint8_t> source(static_cast<std::size_t>(input->width) * input->height * 4u);
    if (!reformat(*input, source)) return false;
    for (std::uint32_t y = 0; y < result.height; ++y) {
        if (stop.stop_requested()) return false;
        for (std::uint32_t x = 0; x < result.width; ++x) {
            sample_box(source, input->width * 4u, layout, x, y,
                std::span<std::uint8_t, 4>(result.pixels.data() + (y * result.width + x) * 4u, 4));
        }
    }
    return !stop.stop_requested();
}

std::optional<LocalImage> next_frame(avifDecoder& decoder, std::stop_token stop) {
    if (stop.stop_requested() || avifDecoderNextImage(&decoder) != AVIF_RESULT_OK ||
        !admitted_frame(decoder) || stop.stop_requested()) return std::nullopt;
    const auto& image = *decoder.image;
    const auto layout = geometry(image);
    if (!layout) return std::nullopt;
    const auto [width, height] = layout->preview;
    LocalImage result{width, height, layout->display.width, layout->display.height,
        std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4u)};
    if (width == image.width && height == image.height && is_identity(*layout) &&
        layout->crop.x == 0 && layout->crop.y == 0) {
        return reformat(image, result.pixels) && !stop.stop_requested() ? std::optional(std::move(result)) : std::nullopt;
    }
    return fill_preview(image, *layout, result, stop) ? std::optional(std::move(result)) : std::nullopt;
}

std::chrono::milliseconds frame_duration(avifImageTiming timing) noexcept {
    if (!std::isfinite(timing.duration) || timing.duration < 0.02) return 100ms;
    return std::chrono::milliseconds(std::llround(std::min(timing.duration, 3600.0) * 1000.0));
}

std::optional<std::uint16_t> repeat_count(int repeats) noexcept {
    if (repeats == AVIF_REPETITION_COUNT_INFINITE) return 0;
    if (repeats <= 0) return std::nullopt;
    return static_cast<std::uint16_t>(std::min(repeats, static_cast<int>(std::numeric_limits<std::uint16_t>::max())));
}

std::optional<std::vector<GifFramePatch>> make_patches(avifDecoder& decoder, const LocalImage& poster,
    std::size_t bytes_available, std::stop_token stop) {
    std::vector<GifFramePatch> result;
    const gif::FrameRect bounds{0, 0, poster.width, poster.height};
    const auto* prior = &poster;
    std::optional<LocalImage> previous;
    for (int index = 1; index < decoder.imageCount; ++index) {
        auto frame = next_frame(decoder, stop);
        if (!frame || frame->width != poster.width || frame->height != poster.height) return std::nullopt;
        const auto dirty = gif::changed_pixels(*frame, bounds, prior->pixels);
        if (dirty.bytes() > bytes_available) return std::nullopt;
        result.push_back({dirty.left, dirty.top, dirty.width(), dirty.height(),
            gif::read_pixels(*frame, dirty), frame_duration(decoder.imageTiming)});
        bytes_available -= dirty.bytes();
        previous = std::move(frame);
        prior = &*previous;
    }
    return result;
}

} // namespace

bool has_avif_signature(std::span<const std::uint8_t> bytes) noexcept {
    const avifROData header{bytes.data(), bytes.size()};
    return bytes.size() >= 16 && avifPeekCompatibleFileType(&header) != AVIF_FALSE;
}

bool recognizes_avif(std::span<const std::uint8_t> bytes, std::stop_token stop) {
    const auto decoder = open_decoder(bytes, stop);
    if (!decoder) return false;
    avifExtent extent{};
    const auto last = static_cast<std::uint32_t>(decoder->imageCount - 1);
    return avifDecoderNthImageMaxExtent(decoder.get(), last, &extent) == AVIF_RESULT_OK &&
        extent.offset <= bytes.size() && extent.size <= bytes.size() - extent.offset && !stop.stop_requested();
}

std::optional<GifAnimation> decode_avif_image(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode_avif_in_slot(bytes, stop, byte_budget) : std::nullopt;
}

std::optional<GifAnimation> decode_avif_in_slot(std::span<const std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget) {
    const auto decoder = open_decoder(bytes, stop);
    if (!decoder) return std::nullopt;
    auto poster = next_frame(*decoder, stop);
    if (!poster) return std::nullopt;
    GifAnimation result{std::move(*poster), {frame_duration(decoder->imageTiming), repeat_count(decoder->repetitionCount), {}}};
    const auto budget = std::min(byte_budget, local_image_cache_bytes);
    if (decoder->imageCount > 1 && budget > result.poster.decoded_bytes()) {
        auto patches = make_patches(*decoder, result.poster, budget - result.poster.decoded_bytes(), stop);
        if (patches) result.sequence.frames = std::move(*patches);
    }
    return stop.stop_requested() ? std::nullopt : std::optional(std::move(result));
}

} // namespace easymarkdown::reader
