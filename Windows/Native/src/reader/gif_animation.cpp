#include "reader/gif_animation.h"
#include "reader/gif_animation_composition.h"
#include "reader/gif_animation_decode_slot.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>

namespace easymarkdown::reader {
namespace {

using Microsoft::WRL::ComPtr;
using gif::Color;
using gif::FrameRect;
using namespace std::chrono_literals;

class ComApartment {
public:
    ComApartment() = default;
    ~ComApartment() { if (SUCCEEDED(status_)) CoUninitialize(); }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

    [[nodiscard]] bool ready() const noexcept { return SUCCEEDED(status_) || status_ == RPC_E_CHANGED_MODE; }

private:
    const HRESULT status_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
};

class Property {
public:
    Property(IWICMetadataQueryReader& reader, PCWSTR name) noexcept
        : valid_(SUCCEEDED(reader.GetMetadataByName(name, &value_))) {}
    ~Property() { PropVariantClear(&value_); }
    Property(const Property&) = delete;
    Property& operator=(const Property&) = delete;

    [[nodiscard]] std::optional<UINT> number() const noexcept {
        if (!valid_) return std::nullopt;
        switch (value_.vt) {
        case VT_UI1: return value_.bVal;
        case VT_UI2: return value_.uiVal;
        case VT_BOOL: return value_.boolVal != VARIANT_FALSE ? 1u : 0u;
        default: return std::nullopt;
        }
    }

    [[nodiscard]] std::optional<std::span<const std::uint8_t>> bytes() const noexcept {
        if (!valid_ || value_.vt != (VT_UI1 | VT_VECTOR) || !value_.caub.pElems) return std::nullopt;
        return std::span<const std::uint8_t>(value_.caub.pElems, value_.caub.cElems);
    }

private:
    PROPVARIANT value_{};
    bool valid_{};
};

struct Size { UINT width, height; };
enum class Disposal { keep, background, previous };

struct FrameInfo {
    Size dimensions;
    FrameRect bounds;
    std::chrono::milliseconds delay;
    Disposal disposal;
    bool transparent;
};

[[nodiscard]] std::optional<Size> canvas_size(IWICMetadataQueryReader& metadata, UINT count) {
    const auto width = Property(metadata, L"/logscrdesc/Width").number().value_or(0);
    const auto height = Property(metadata, L"/logscrdesc/Height").number().value_or(0);
    // A subframe still occupies part of the full composited canvas. Charge the canvas for every frame.
    return admits_raster_image(width, height, count) ? std::optional(Size{width, height}) : std::nullopt;
}

[[nodiscard]] UINT scale(UINT coordinate, UINT from, UINT to) noexcept {
    return (coordinate * to + from / 2u) / from;
}

[[nodiscard]] Size preview_size(Size source) noexcept {
    const auto edge = std::max(source.width, source.height);
    if (edge <= maximum_preview_image_edge) return source;
    return {std::max(1u, scale(source.width, edge, maximum_preview_image_edge)),
        std::max(1u, scale(source.height, edge, maximum_preview_image_edge))};
}

[[nodiscard]] Color background(IWICImagingFactory& factory, IWICBitmapDecoder& decoder, IWICMetadataQueryReader& metadata) {
    if (!Property(metadata, L"/logscrdesc/GlobalColorTableFlag").number().value_or(0)) return {};
    const auto index = Property(metadata, L"/logscrdesc/BackgroundColorIndex").number();
    ComPtr<IWICPalette> palette;
    if (!index || FAILED(factory.CreatePalette(&palette)) || FAILED(decoder.CopyPalette(palette.Get()))) return {};
    UINT used{};
    std::array<WICColor, 256> colors{};
    if (FAILED(palette->GetColors(static_cast<UINT>(colors.size()), colors.data(), &used)) || *index >= used) return {};
    const auto color = colors[*index];
    return {static_cast<std::uint8_t>(color), static_cast<std::uint8_t>(color >> 8),
        static_cast<std::uint8_t>(color >> 16), 255};
}

[[nodiscard]] std::optional<std::uint16_t> repeats(IWICMetadataQueryReader& metadata) {
    constexpr std::string_view netscape = "NETSCAPE2.0", animexts = "ANIMEXTS1.0";
    constexpr unsigned max_application_blocks = 16;
    for (unsigned index = 0; index < max_application_blocks; ++index) {
        const auto path = L"/[" + std::to_wstring(index) + L"]appext/";
        const Property app(metadata, (path + L"Application").c_str());
        const auto name = app.bytes();
        if (!name) break;
        if (!(std::ranges::equal(*name, netscape) || std::ranges::equal(*name, animexts))) continue;
        const Property data(metadata, (path + L"Data").c_str());
        const auto payload = data.bytes();
        // WIC includes the GIF sub-block size before the NETSCAPE loop sub-command.
        if (payload && payload->size() >= 4 && (*payload)[0] == 3 && (*payload)[1] == 1) {
            return static_cast<std::uint16_t>((*payload)[2] | ((*payload)[3] << 8));
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<FrameInfo> frame_info(IWICBitmapFrameDecode& frame, Size source, Size preview) {
    Size size{};
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame.GetSize(&size.width, &size.height)) || FAILED(frame.GetMetadataQueryReader(&metadata))) return std::nullopt;
    const auto left = Property(*metadata.Get(), L"/imgdesc/Left").number();
    const auto top = Property(*metadata.Get(), L"/imgdesc/Top").number();
    if (!left || !top || *left >= source.width || *top >= source.height || size.width == 0 || size.height == 0 ||
        size.width > source.width - *left || size.height > source.height - *top) return std::nullopt;
    const auto delay = 10ms * Property(*metadata.Get(), L"/grctlext/Delay").number().value_or(10);
    const auto disposal = Property(*metadata.Get(), L"/grctlext/Disposal").number().value_or(0);
    const auto bounds = FrameRect{scale(*left, source.width, preview.width), scale(*top, source.height, preview.height),
        scale(*left + size.width, source.width, preview.width), scale(*top + size.height, source.height, preview.height)};
    return FrameInfo{size, bounds, delay < 20ms ? 100ms : delay,
        disposal == 2 ? Disposal::background : disposal == 3 ? Disposal::previous : Disposal::keep,
        Property(*metadata.Get(), L"/grctlext/TransparencyFlag").number().value_or(0) != 0};
}

[[nodiscard]] std::optional<std::vector<FrameInfo>> inspect_frames(IWICBitmapDecoder& decoder, UINT count,
    Size source, Size preview, std::stop_token stop) {
    std::vector<FrameInfo> information;
    information.reserve(count);
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IWICBitmapFrameDecode> frame;
        if (stop.stop_requested() || FAILED(decoder.GetFrame(index, &frame))) return std::nullopt;
        const auto data = frame_info(*frame.Get(), source, preview);
        if (!data) return std::nullopt;
        information.push_back(*data);
    }
    return information;
}

[[nodiscard]] bool draw_frame(IWICImagingFactory& factory, IWICBitmapFrameDecode& frame,
    const FrameInfo& info, LocalImage& canvas, std::stop_token stop) {
    const auto area = info.bounds;
    if (area.empty()) return true;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory.CreateFormatConverter(&converter)) || FAILED(converter->Initialize(&frame, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    IWICBitmapSource* source = converter.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (info.dimensions.width != area.width() || info.dimensions.height != area.height()) {
        if (FAILED(factory.CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(source, area.width(), area.height(),
                WICBitmapInterpolationModeFant))) return false;
        source = scaler.Get();
    }
    std::vector<std::uint8_t> pixels(area.bytes());
    if (stop.stop_requested() || FAILED(source->CopyPixels(nullptr, area.width() * 4u,
            static_cast<UINT>(pixels.size()), pixels.data()))) return false;
    gif::overlay(canvas, area, pixels);
    return true;
}

struct Composition {
    LocalImage canvas;
    Color background;
    FrameInfo previous;
    std::vector<std::uint8_t> restore_pixels;

    [[nodiscard]] FrameRect prepare(const FrameInfo& next) const noexcept {
        return previous.disposal == Disposal::keep ? next.bounds : gif::unite(previous.bounds, next.bounds);
    }

    void advance(const FrameInfo& next, bool last) {
        if (previous.disposal == Disposal::background) {
            gif::fill(canvas, previous.bounds, previous.transparent ? Color{} : background);
        } else if (previous.disposal == Disposal::previous) {
            gif::restore(canvas, previous.bounds, restore_pixels);
        }
        restore_pixels.clear();
        if (!last && next.disposal == Disposal::previous) {
            restore_pixels = gif::read_pixels(canvas, next.bounds);
        }
        previous = next;
    }
};

[[nodiscard]] std::optional<std::vector<GifFramePatch>> further_frames(IWICImagingFactory& factory,
    IWICBitmapDecoder& decoder, Composition& composed, const std::vector<FrameInfo>& metadata,
    std::size_t remaining, std::stop_token stop) {
    std::vector<GifFramePatch> patches;
    patches.reserve(metadata.size() - 1u);
    for (UINT i = 1; i < metadata.size(); ++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        if (stop.stop_requested() || FAILED(decoder.GetFrame(i, &frame))) return std::nullopt;
        const auto& info = metadata[i];

        const auto dirty = composed.prepare(info);
        const auto prior = gif::read_pixels(composed.canvas, dirty);
        composed.advance(info, i + 1 == metadata.size());
        if (!draw_frame(factory, *frame.Get(), info, composed.canvas, stop)) return std::nullopt;
        const auto changed = gif::changed_pixels(composed.canvas, dirty, prior);
        if (changed.bytes() > remaining) return std::nullopt;
        patches.push_back({changed.left, changed.top, changed.width(), changed.height(),
            gif::read_pixels(composed.canvas, changed), info.delay});
        remaining -= changed.bytes();
    }
    return patches;
}

[[nodiscard]] std::optional<GifAnimation> read_animation(IWICImagingFactory& factory, IWICBitmapDecoder& decoder,
    std::size_t budget, std::stop_token stop) {
    ComPtr<IWICMetadataQueryReader> metadata;
    UINT count{};
    if (FAILED(decoder.GetFrameCount(&count)) || count == 0 || count > maximum_image_frames ||
        FAILED(decoder.GetMetadataQueryReader(&metadata))) return std::nullopt;
    const auto source = canvas_size(*metadata.Get(), count);
    if (!source) return std::nullopt;
    const auto preview = preview_size(*source);
    const auto frames = inspect_frames(decoder, count, *source, preview, stop);
    if (!frames || stop.stop_requested()) return std::nullopt;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder.GetFrame(0, &frame))) return std::nullopt;
    const auto& first = frames->front();

    const auto canvas_bytes = static_cast<std::size_t>(preview.width) * preview.height * 4;
    const auto fill_color = background(factory, decoder, *metadata.Get());
    Composition composed{LocalImage{preview.width, preview.height, source->width, source->height,
        std::vector<std::uint8_t>(canvas_bytes)}, fill_color, first, {}};
    if (!first.transparent && fill_color[3] != 0) gif::fill(composed.canvas, {0, 0, preview.width, preview.height}, fill_color);
    if (count > 1 && budget >= canvas_bytes && first.disposal == Disposal::previous) {
        composed.restore_pixels = gif::read_pixels(composed.canvas, first.bounds);
    }
    if (!draw_frame(factory, *frame.Get(), first, composed.canvas, stop) || stop.stop_requested()) return std::nullopt;
    if (count == 1 || budget < canvas_bytes) return GifAnimation{std::move(composed.canvas), {first.delay, {}, {}}};

    GifAnimation result{composed.canvas, {first.delay, {}, {}}};
    frame.Reset();
    auto patches = further_frames(factory, decoder, composed, *frames, budget - canvas_bytes, stop);
    if (stop.stop_requested()) return std::nullopt;
    if (patches) {
        result.sequence.frames = std::move(*patches);
        result.sequence.repeat_count = repeats(*metadata.Get());
    }
    return result;
}

} // namespace

std::size_t GifSequence::patch_bytes() const noexcept {
    std::size_t total = loop_point ? loop_point->restart.pixels.size() : 0;
    for (const auto& frame : frames) total += frame.pixels.size();
    return total;
}

std::size_t GifAnimation::cached_bytes() const noexcept {
    return poster.decoded_bytes() + sequence.patch_bytes();
}

bool has_gif_signature(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::array<std::uint8_t, 6> gif87{'G', 'I', 'F', '8', '7', 'a'};
    constexpr std::array<std::uint8_t, 6> gif89{'G', 'I', 'F', '8', '9', 'a'};
    return std::ranges::starts_with(bytes, gif87) || std::ranges::starts_with(bytes, gif89);
}

std::optional<GifAnimation> decode_gif_animation(std::span<std::uint8_t> bytes, std::stop_token stop, std::size_t byte_budget) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode_gif_in_slot(bytes, stop, byte_budget) : std::nullopt;
}

std::optional<GifAnimation> decode_gif_in_slot(std::span<std::uint8_t> bytes, std::stop_token stop, std::size_t byte_budget) {
    if (bytes.size() > maximum_image_buffer_bytes || stop.stop_requested() || !has_gif_signature(bytes)) return std::nullopt;
    const ComApartment apartment;
    if (!apartment.ready()) return std::nullopt;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) ||
        FAILED(CoCreateInstance(CLSID_WICGifDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand))) return std::nullopt;
    return read_animation(*factory.Get(), *decoder.Get(), std::min(byte_budget, local_image_cache_bytes), stop);
}

} // namespace easymarkdown::reader
