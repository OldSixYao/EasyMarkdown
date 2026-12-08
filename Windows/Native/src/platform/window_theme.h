#pragma once

#include <windows.h>

namespace easymarkdown::platform {

struct ThemeColors {
    COLORREF surface;
    COLORREF field;
    COLORREF button;
    COLORREF hover;
    COLORREF pressed;
    COLORREF border;
    COLORREF text;
    COLORREF muted;
    COLORREF accent;
};

inline constexpr ThemeColors dark_colors{
    RGB(34, 37, 43), RGB(28, 30, 34), RGB(45, 49, 57), RGB(58, 64, 75), RGB(54, 75, 104),
    RGB(98, 107, 123), RGB(232, 235, 241), RGB(166, 175, 190), RGB(165, 196, 255),
};

[[nodiscard]] bool high_contrast_enabled() noexcept;
[[nodiscard]] bool window_is_dark(HWND window) noexcept;
void apply_window_theme(HWND window, bool dark, bool native_client = true) noexcept;
void theme_container(HWND window) noexcept;
void apply_control_theme(HWND control) noexcept;
void set_tooltip_theme(HWND tooltip, bool dark) noexcept;
void fill_theme_rect(HDC dc, const RECT& bounds, COLORREF color) noexcept;
int show_message_box(HWND owner, PCWSTR message, PCWSTR title, UINT options) noexcept;

} // namespace easymarkdown::platform
