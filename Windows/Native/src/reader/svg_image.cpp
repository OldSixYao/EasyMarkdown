#include "reader/svg_image.h"
#include "reader/gif_animation_decode_slot.h"
#include "reader/svg_advanced.h"
#include "reader/svg_image_xml.h"

#include <d2d1_3.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <type_traits>

namespace easymarkdown::reader {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t maximum_preview_edge = 1'280;
constexpr float svg_dpi = 96.0f;

bool looks_like_xml(std::span<const std::uint8_t> bytes) noexcept {
    constexpr std::array<std::uint8_t, 3> utf8_bom{0xef, 0xbb, 0xbf};
    constexpr std::array<std::uint8_t, 2> utf16_le_bom{0xff, 0xfe};
    constexpr std::array<std::uint8_t, 2> utf16_be_bom{0xfe, 0xff};
    if (std::ranges::starts_with(bytes, utf8_bom)) bytes = bytes.subspan(utf8_bom.size());
    std::size_t stride = 1;
    std::size_t character = 0;
    if (std::ranges::starts_with(bytes, utf16_le_bom) || std::ranges::starts_with(bytes, utf16_be_bom)) {
        character = bytes.front() == 0xfe ? 1 : 0;
        stride = 2;
        bytes = bytes.subspan(stride);
    } else if (bytes.size() >= 2 && (bytes[0] == 0 || bytes[1] == 0)) {
        character = bytes[0] == 0 ? 1 : 0;
        stride = 2;
    }
    for (std::size_t at = 0; at + stride <= bytes.size(); at += stride) {
        if (stride == 2 && bytes[at + 1 - character] != 0) return false;
        switch (bytes[at + character]) {
        case ' ': case '\t': case '\r': case '\n': break;
        case '<': return true;
        default: return false;
        }
    }
    return false;
}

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

struct FreeModule {
    void operator()(HMODULE module) const noexcept { FreeLibrary(module); }
};
using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, FreeModule>;

ComPtr<ID2D1DeviceContext5> create_context(HMODULE module) noexcept {
    // WARP works on a render worker and has no dependency on an active desktop or graphics adapter.
    const auto create_device = std::bit_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(module, "D3D11CreateDevice"));
    if (!create_device) return {};
    ComPtr<ID3D11Device> graphics;
    ComPtr<IDXGIDevice> surface_device;
    ComPtr<ID2D1Device> drawing_device;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1DeviceContext5> svg_context;
    if (FAILED(create_device(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &graphics, nullptr, nullptr)) ||
        FAILED(graphics.As(&surface_device)) || FAILED(D2D1CreateDevice(surface_device.Get(), nullptr, &drawing_device)) ||
        FAILED(drawing_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context)) ||
        FAILED(context.As(&svg_context))) return {};
    return svg_context;
}

D2D1_SIZE_U preview_size(svg::Dimensions source) noexcept {
    const auto longest = std::max(source.width, source.height);
    const auto scale = std::min(1.0f, static_cast<float>(maximum_preview_edge) / longest);
    const auto round = [&](float edge) {
        return std::clamp(static_cast<UINT>(std::lround(edge * scale)), 1u, maximum_preview_edge);
    };
    return {round(source.width), round(source.height)};
}

ComPtr<ID2D1Bitmap1> create_bitmap(ID2D1DeviceContext5& context, D2D1_SIZE_U size, D2D1_BITMAP_OPTIONS options) noexcept {
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const auto properties = D2D1::BitmapProperties1(options, format, svg_dpi, svg_dpi);
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(context.CreateBitmap(size, nullptr, 0, &properties, &bitmap))) return {};
    return bitmap;
}

std::optional<LocalImage> copy_pixels(ID2D1Bitmap1& bitmap, D2D1_SIZE_U size, svg::Dimensions dimensions,
    std::stop_token stop) {
    LocalImage output{size.width, size.height, static_cast<std::uint32_t>(std::ceil(dimensions.width)),
        static_cast<std::uint32_t>(std::ceil(dimensions.height)),
        std::vector<std::uint8_t>(static_cast<std::size_t>(size.width) * size.height * 4u)};
    output.intrinsic_size = LocalImage::Size{dimensions.width, dimensions.height};
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(bitmap.Map(D2D1_MAP_OPTIONS_READ, &mapped))) return std::nullopt;
    const bool readable = mapped.bits && mapped.pitch >= output.stride();
    if (readable) {
        for (std::size_t row = 0; row < size.height && !stop.stop_requested(); ++row) {
            std::memcpy(output.pixels.data() + row * output.stride(), mapped.bits + row * mapped.pitch, output.stride());
        }
    }
    const auto status = bitmap.Unmap();
    if (FAILED(status) || !readable || stop.stop_requested()) return std::nullopt;
    return output;
}

std::optional<LocalImage> render(const svg::Drawing& drawing, std::stop_token stop) {
    const Module graphics(LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!graphics || stop.stop_requested()) return std::nullopt;
    const auto context = create_context(graphics.get());
    if (!context || stop.stop_requested()) return std::nullopt;
    const auto [width, height] = drawing.dimensions;
    ComPtr<ID2D1SvgDocument> svg_document;
    if (FAILED(context->CreateSvgDocument(drawing.markup.Get(), {width, height}, &svg_document)) ||
        stop.stop_requested()) return std::nullopt;
    const auto size = preview_size(drawing.dimensions);
    const auto target = create_bitmap(*context.Get(), size, D2D1_BITMAP_OPTIONS_TARGET);
    const auto pixels = create_bitmap(*context.Get(), size, D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW);
    if (!target || !pixels || stop.stop_requested()) return std::nullopt;

    context->SetTarget(target.Get());
    context->SetDpi(svg_dpi, svg_dpi);
    context->SetTransform(D2D1::Matrix3x2F::Scale(static_cast<float>(size.width) / width, static_cast<float>(size.height) / height));
    context->BeginDraw();
    context->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    context->DrawSvgDocument(svg_document.Get());
    const auto drawn = context->EndDraw();
    context->SetTarget(nullptr);
    if (FAILED(drawn) || stop.stop_requested() || FAILED(pixels->CopyFromBitmap(nullptr, target.Get(), nullptr))) return std::nullopt;
    return copy_pixels(*pixels.Get(), size, drawing.dimensions, stop);
}

} // namespace

bool may_be_svg_image(std::span<const std::uint8_t> bytes) noexcept {
    return !bytes.empty() && bytes.size() <= maximum_vector_image_bytes && looks_like_xml(bytes);
}

std::optional<LocalImage> decode_svg_image(std::span<const std::uint8_t> bytes, std::stop_token stop, SvgMedia media, SvgViewport viewport) {
    if (stop.stop_requested() || !may_be_svg_image(bytes)) return std::nullopt;
    if (!viewport) {
        const ComApartment apartment;
        if (apartment.ready()) {
            const auto drawing = svg::read_drawing(bytes, stop);
            if (drawing) return stop.stop_requested() ? std::nullopt : render(*drawing, stop);
        }
    }
    return svg::render_extended(bytes, stop, media, viewport);
}

std::optional<GifAnimation> decode_svg_animation(std::span<const std::uint8_t> bytes, std::stop_token stop, std::size_t byte_budget,
    SvgMedia media, SvgViewport viewport) {
    if (stop.stop_requested() || !may_be_svg_image(bytes)) return std::nullopt;
    const auto slot = acquire_image_decode_slot(stop);
    return slot.owns_lock() ? svg::render_animated(bytes, stop, std::min(byte_budget, local_image_cache_bytes), media, viewport) : std::nullopt;
}

} // namespace easymarkdown::reader
