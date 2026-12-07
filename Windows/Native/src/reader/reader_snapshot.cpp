#include "reader/reader_snapshot.h"

#include <wrl/client.h>

namespace easymarkdown::reader {

std::optional<ReaderSnapshot> ReaderSnapshot::copy(ID2D1BitmapRenderTarget& source) noexcept {
    const auto size = source.GetPixelSize();
    if (!size.width || !size.height || size.width > preview_snapshot_edge || size.height > preview_snapshot_edge) return {};
    ReaderSnapshot result;
    auto& format = result.format_.bmiHeader;
    format.biSize = sizeof(BITMAPINFOHEADER);
    format.biWidth = static_cast<LONG>(size.width);
    format.biHeight = -static_cast<LONG>(size.height);
    format.biPlanes = 1;
    format.biBitCount = 32;
    result.bitmap_.reset(CreateDIBSection(nullptr, &result.format_, DIB_RGB_COLORS, &result.pixels_, nullptr, 0));
    if (!result.bitmap_ || !result.pixels_) return {};

    Microsoft::WRL::ComPtr<ID2D1GdiInteropRenderTarget> interop;
    if (FAILED(source.QueryInterface(IID_PPV_ARGS(&interop)))) return {};
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> memory(CreateCompatibleDC(nullptr), DeleteDC);
    if (!memory) return {};
    const auto previous = SelectObject(memory.get(), result.bitmap_.get());
    if (!previous || previous == HGDI_ERROR) return {};

    HDC surface{};
    bool copied = false;
    if (SUCCEEDED(interop->GetDC(D2D1_DC_INITIALIZE_MODE_COPY, &surface))) {
        copied = BitBlt(memory.get(), 0, 0, format.biWidth, -format.biHeight, surface, 0, 0, SRCCOPY) != FALSE;
        const RECT unchanged{};
        const auto released = interop->ReleaseDC(&unchanged);
        copied = copied && SUCCEEDED(released);
    }
    GdiFlush();
    SelectObject(memory.get(), previous);
    if (!copied) return {};
    return result;
}

bool ReaderSnapshot::draw(HDC destination, const RECT& bounds) const noexcept {
    if (!destination || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
    const int width = format_.bmiHeader.biWidth;
    const int height = -format_.bmiHeader.biHeight;
    const auto drawn = StretchDIBits(destination, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        0, 0, width, height, pixels_, &format_, DIB_RGB_COLORS, SRCCOPY);
    return drawn != 0 && drawn != GDI_ERROR;
}

} // namespace easymarkdown::reader
