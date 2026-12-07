#include "reader/local_image.h"
#include "reader/apng_image.h"
#include "reader/avif_image.h"
#include "reader/gif_animation.h"
#include "reader/gif_animation_decode_slot.h"
#include "reader/heif_image.h"
#include "reader/local_image_path.h"
#include "reader/svg_image.h"
#include "reader/webp_image.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <utility>

namespace easymarkdown::reader {
namespace {

using Microsoft::WRL::ComPtr;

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

struct RasterFormat {
    const GUID& codec;
    const wchar_t* extension;
    bool prefer_largest_frame{};
};

[[nodiscard]] std::optional<RasterFormat> raster_format(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::array<std::uint8_t, 8> png{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    constexpr std::array<std::uint8_t, 3> jpeg{0xff, 0xd8, 0xff};
    constexpr std::array<std::uint8_t, 2> bmp{'B', 'M'};
    constexpr std::array<std::uint8_t, 4> tiff_le{'I', 'I', 42, 0};
    constexpr std::array<std::uint8_t, 4> tiff_be{'M', 'M', 0, 42};
    constexpr std::array<std::uint8_t, 4> ico{0, 0, 1, 0};
    if (std::ranges::starts_with(bytes, png)) return RasterFormat{CLSID_WICPngDecoder1, L".png"};
    if (std::ranges::starts_with(bytes, jpeg)) return RasterFormat{CLSID_WICJpegDecoder, L".jpg"};
    if (has_gif_signature(bytes)) return RasterFormat{CLSID_WICGifDecoder, L".gif"};
    if (std::ranges::starts_with(bytes, bmp)) return RasterFormat{CLSID_WICBmpDecoder, L".bmp"};
    if (std::ranges::starts_with(bytes, tiff_le) || std::ranges::starts_with(bytes, tiff_be)) {
        return RasterFormat{CLSID_WICTiffDecoder, L".tiff"};
    }
    if (std::ranges::starts_with(bytes, ico)) return RasterFormat{CLSID_WICIcoDecoder, L".ico", true};
    return std::nullopt;
}

[[nodiscard]] ComPtr<IWICBitmapDecoder> open_raster(IWICImagingFactory& factory, const GUID& codec,
    std::span<std::uint8_t> bytes) {
    ComPtr<IWICStream> stream;
    if (FAILED(factory.CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size())))) return {};
    ComPtr<IWICBitmapDecoder> decoder;
    // Invoke the named Windows decoder, without enumerating unrelated codec registrations.
    if (FAILED(CoCreateInstance(codec, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand))) return {};
    return decoder;
}

struct ImageSize {
    UINT width;
    UINT height;
};

[[nodiscard]] std::optional<ImageSize> image_size(IWICBitmapSource& source) noexcept {
    ImageSize size{};
    if (FAILED(source.GetSize(&size.width, &size.height)) || size.width == 0 || size.height == 0) return std::nullopt;
    return size;
}

struct PreviewFrame {
    ComPtr<IWICBitmapFrameDecode> frame;
    ImageSize size{};
};

[[nodiscard]] std::optional<PreviewFrame> inspect_frames(IWICBitmapDecoder& decoder, bool prefer_largest,
    std::stop_token stop) {
    UINT count{};
    if (FAILED(decoder.GetFrameCount(&count)) || count == 0 || count > maximum_image_frames) return std::nullopt;

    ImageSize largest{};
    PreviewFrame chosen;
    std::uint64_t chosen_area{};
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IWICBitmapFrameDecode> next;
        if (stop.stop_requested() || FAILED(decoder.GetFrame(index, &next))) return std::nullopt;
        const auto size = image_size(*next.Get());
        if (!size) return std::nullopt;
        largest = {std::max(largest.width, size->width), std::max(largest.height, size->height)};
        if (!admits_raster_image(largest.width, largest.height, count)) return std::nullopt;

        const auto area = static_cast<std::uint64_t>(size->width) * size->height;
        if (index == 0 || (prefer_largest && area > chosen_area)) {
            chosen = {std::move(next), *size};
            chosen_area = area;
        }
    }
    return chosen;
}

[[nodiscard]] ImageSize preview_size(ImageSize source) noexcept {
    const auto longest = std::max(source.width, source.height);
    if (longest <= maximum_preview_image_edge) return source;
    const auto scale = [&](UINT length) {
        const auto scaled = (static_cast<std::uint64_t>(length) * maximum_preview_image_edge + longest / 2u) / longest;
        return std::max(1u, static_cast<UINT>(scaled));
    };
    return {scale(source.width), scale(source.height)};
}

[[nodiscard]] ComPtr<IWICBitmapSource> prepare_pixels(IWICImagingFactory& factory, IWICBitmapSource& frame,
    ImageSize source, ImageSize target) {
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory.CreateFormatConverter(&converter)) || FAILED(converter->Initialize(&frame, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    if (source.width == target.width && source.height == target.height) return converter;

    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory.CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(converter.Get(), target.width,
            target.height, WICBitmapInterpolationModeFant))) return {};
    return scaler;
}

[[nodiscard]] WICBitmapTransformOptions exif_transform(IWICBitmapFrameDecode& frame) noexcept {
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame.GetMetadataQueryReader(&metadata))) return WICBitmapTransformRotate0;
    PROPVARIANT value{};
    auto status = metadata->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    if (FAILED(status)) {
        PropVariantClear(&value);
        status = metadata->GetMetadataByName(L"/ifd/{ushort=274}", &value);
    }
    const auto orientation = SUCCEEDED(status) && value.vt == VT_UI2 ? value.uiVal : 0;
    PropVariantClear(&value);
    switch (orientation) {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipVertical);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
}

[[nodiscard]] ComPtr<IWICBitmapSource> orient_pixels(IWICImagingFactory& factory,
    const ComPtr<IWICBitmapSource>& pixels, WICBitmapTransformOptions transform) {
    if (transform == WICBitmapTransformRotate0) return pixels;
    ComPtr<IWICBitmapFlipRotator> rotator;
    if (FAILED(factory.CreateBitmapFlipRotator(&rotator)) || FAILED(rotator->Initialize(pixels.Get(), transform))) return pixels;
    return rotator;
}

[[nodiscard]] bool image_bytes_allowed(std::span<const std::uint8_t> bytes, std::stop_token stop) noexcept {
    return !bytes.empty() && bytes.size() <= maximum_image_buffer_bytes && !stop.stop_requested();
}

[[nodiscard]] std::optional<LocalImage> decode(std::vector<std::uint8_t>& bytes, std::stop_token stop, SvgMedia media) {
    if (!image_bytes_allowed(bytes, stop)) return std::nullopt;
    if (has_gif_signature(bytes)) {
        auto gif = decode_gif_in_slot(bytes, stop, 0);
        return gif ? std::optional(std::move(gif->poster)) : std::nullopt;
    }
    if (has_webp_signature(bytes)) {
        auto webp = decode_webp_in_slot(bytes, stop, 0);
        return webp ? std::optional(std::move(webp->poster)) : std::nullopt;
    }
    if (has_avif_signature(bytes)) {
        auto avif = decode_avif_in_slot(bytes, stop, 0);
        return avif ? std::optional(std::move(avif->poster)) : std::nullopt;
    }
    if (has_heif_signature(bytes)) {
        auto heif = decode_heif_in_slot(bytes, stop, 0);
        return heif ? std::optional(std::move(heif->poster)) : std::nullopt;
    }
    if (has_apng_animation(bytes, stop)) {
        auto apng = decode_apng_in_slot(bytes, stop, 0);
        return apng ? std::optional(std::move(apng->poster)) : std::nullopt;
    }
    if (stop.stop_requested()) return std::nullopt;
    const auto format = raster_format(bytes);
    if (!format) return decode_svg_image(bytes, stop, media);
    const ComApartment apartment;
    if (!apartment.ready()) return std::nullopt;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return std::nullopt;
    const auto decoder = open_raster(*factory.Get(), format->codec, bytes);
    if (!decoder) return std::nullopt;
    const auto frame = inspect_frames(*decoder.Get(), format->prefer_largest_frame, stop);
    if (!frame || stop.stop_requested()) return std::nullopt;
    const auto original = frame->size;
    const auto pixels = prepare_pixels(*factory.Get(), *frame->frame.Get(), original, preview_size(original));
    if (!pixels || stop.stop_requested()) return std::nullopt;
    const auto transform = exif_transform(*frame->frame.Get());
    const auto ready = orient_pixels(*factory.Get(), pixels, transform);
    const auto size = image_size(*ready.Get());
    if (!size || size->width > maximum_preview_image_edge || size->height > maximum_preview_image_edge) return std::nullopt;
    LocalImage result{size->width, size->height, original.width, original.height,
        std::vector<std::uint8_t>(static_cast<std::size_t>(size->width) * size->height * 4u)};
    const auto rotation = transform & WICBitmapTransformRotate270;
    if (ready.Get() != pixels.Get() && (rotation == WICBitmapTransformRotate90 || rotation == WICBitmapTransformRotate270)) {
        result.intrinsic_size = LocalImage::Size{static_cast<float>(original.height), static_cast<float>(original.width)};
    }
    if (FAILED(ready->CopyPixels(nullptr, result.stride(), static_cast<UINT>(result.decoded_bytes()), result.pixels.data())) ||
        stop.stop_requested()) return std::nullopt;
    return result;
}

} // namespace

std::optional<LocalImage> decode_image_bytes(std::vector<std::uint8_t> bytes, std::stop_token stop, SvgMedia media) {
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? decode(bytes, stop, media) : std::nullopt;
}

std::optional<LocalImage> decode_local_image(const std::filesystem::path& document_path,
    std::wstring_view reference, std::stop_token stop, SvgMedia media) {
    const EncodedImageSlot input(stop);
    if (!input.ready()) return std::nullopt;
    auto bytes = read_local_image_file(document_path, reference, stop);
    return bytes ? decode_image_bytes(std::move(*bytes), stop, media) : std::nullopt;
}

const wchar_t* original_raster_extension(std::span<std::uint8_t> bytes, std::stop_token stop) {
    if (!image_bytes_allowed(bytes, stop)) return nullptr;
    const auto slot = acquire_image_decode_slot(stop);
    if (!slot.owns_lock() || stop.stop_requested()) return nullptr;
    if (has_webp_signature(bytes)) return recognizes_webp(bytes, stop) ? L".webp" : nullptr;
    if (has_avif_signature(bytes)) return recognizes_avif(bytes, stop) ? L".avif" : nullptr;
    if (has_heif_signature(bytes)) return heif_extension(bytes, stop);
    const auto format = raster_format(bytes);
    if (!format) return nullptr;
    const ComApartment apartment;
    if (!apartment.ready()) return nullptr;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return nullptr;
    const auto decoder = open_raster(*factory.Get(), format->codec, bytes);
    ComPtr<IWICBitmapFrameDecode> frame;
    return decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && image_size(*frame.Get()) && !stop.stop_requested()
        ? format->extension : nullptr;
}

} // namespace easymarkdown::reader
