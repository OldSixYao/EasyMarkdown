#pragma once

#include <windows.h>
#include <commctrl.h>

#include <optional>

namespace easymarkdown::platform::theme_detail {

[[nodiscard]] HBRUSH color_control(UINT message, HDC dc, HWND control) noexcept;
[[nodiscard]] std::optional<LRESULT> draw_control(const NMHDR& notice) noexcept;
void attach_control(HWND control) noexcept;

} // namespace easymarkdown::platform::theme_detail
