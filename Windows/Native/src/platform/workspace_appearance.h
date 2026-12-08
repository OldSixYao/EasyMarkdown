#pragma once

#include <windows.h>
#include <commctrl.h>

#include <optional>

namespace easymarkdown::platform {

struct WorkspaceColors {
    COLORREF toolbar, sidebar, paper, raised, border, track, hover, pressed;
    COLORREF text, muted, disabled, accent, on_accent, selected, selected_text, warning, on_warning;
    bool high_contrast{};
};

enum class WorkspaceIcon : wchar_t {
    none = 0, sidebar = 1, find = 0xE721, edit = 0xE70F, link = 0xE71B, previous = 0xE70E,
    next = 0xE70D, close = 0xE711, add = 0xE710, file = 0xE8A5,
};

enum class WorkspaceButton { quiet, secondary, primary, segment_first, segment_last, recent };

struct WorkspaceButtonStyle {
    WorkspaceButton kind;
    WorkspaceIcon icon{WorkspaceIcon::none};
};

[[nodiscard]] WorkspaceColors workspace_colors(HWND window) noexcept;
[[nodiscard]] int workspace_scale(int dips, UINT dpi) noexcept;
[[nodiscard]] HBRUSH workspace_control_colors(HDC dc, COLORREF background, COLORREF foreground) noexcept;
void round_workspace_rect(HDC dc, RECT bounds, int radius, COLORREF fill, COLORREF edge) noexcept;
void draw_workspace_icon(HDC dc, RECT bounds, WorkspaceIcon icon, COLORREF color, UINT dpi) noexcept;
[[nodiscard]] std::optional<LRESULT> draw_workspace_button(const NMHDR& notice, WorkspaceButtonStyle style,
    const WorkspaceColors& colors) noexcept;
void draw_workspace_tabs(HWND tabs, HDC dc, int hot_tab, int drop_target) noexcept;
void add_workspace_tooltip(HWND& tooltip, HWND control, PCWSTR text) noexcept;

} // namespace easymarkdown::platform
