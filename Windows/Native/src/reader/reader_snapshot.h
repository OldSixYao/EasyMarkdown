#pragma once

#include <windows.h>
#include <d2d1.h>

#include <memory>
#include <optional>
#include <type_traits>

namespace easymarkdown::reader {

inline constexpr UINT32 preview_snapshot_edge = 480;

class ReaderSnapshot {
public:
    // The caller has begun drawing to its own GDI-compatible bitmap target.
    [[nodiscard]] static std::optional<ReaderSnapshot> copy(ID2D1BitmapRenderTarget& source) noexcept;
    [[nodiscard]] bool draw(HDC destination, const RECT& bounds) const noexcept;

private:
    struct DeleteBitmap {
        void operator()(HBITMAP bitmap) const noexcept { DeleteObject(bitmap); }
    };
    std::unique_ptr<std::remove_pointer_t<HBITMAP>, DeleteBitmap> bitmap_;
    BITMAPINFO format_{};
    void* pixels_{};
};

} // namespace easymarkdown::reader
