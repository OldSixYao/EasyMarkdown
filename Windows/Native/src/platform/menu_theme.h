#pragma once

#include <windows.h>

namespace easymarkdown::platform {

void apply_menu_theme(HWND window) noexcept;
void allow_native_dark_mode(HWND window, bool dark) noexcept;

} // namespace easymarkdown::platform
