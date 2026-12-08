#include "platform/workspace_appearance.h"
#include "platform/window_theme.h"

#include <algorithm>
#include <array>

namespace easymarkdown::platform {
namespace {

constexpr COLORREF color(unsigned hex) noexcept { return RGB(hex >> 16, hex >> 8, hex); }

constexpr WorkspaceColors light{
    color(0xF8FAFC), color(0xF0F3F8), color(0xFFFFFF), color(0xFFFFFF), color(0xDDE3EC), color(0xE8EDF4), color(0xE8EEF6), color(0xD4E2F6),
    color(0x202936), color(0x546174), color(0x7B8798), color(0x245CC6), color(0xFFFFFF), color(0xDFEAFC), color(0x174790),
    color(0xFBEBD9), color(0x81410C),
};

constexpr WorkspaceColors dark{
    color(0x21262E), color(0x1C2129), color(0x1A1D23), color(0x343E4D), color(0x414C5E), color(0x171B21), color(0x303948), color(0x34496B),
    color(0xE9EDF4), color(0xACB6C5), color(0x808B9C), color(0x96BBFF), color(0x122644), color(0x283D5D), color(0xBED5FF),
    color(0x452E1E), color(0xFFC083),
};

void draw_sidebar_icon(HDC dc, RECT area, COLORREF foreground, UINT dpi) noexcept {
    const LONG x = area.left, y = area.top;
    const LONG w = area.right - x, h = area.bottom - y;
    const auto pen = CreatePen(PS_SOLID, std::max(1, workspace_scale(1, dpi)), foreground);
    if (!pen) return;
    const auto previous_pen = SelectObject(dc, pen);
    const auto previous_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const int corner = workspace_scale(4, dpi);
    RoundRect(dc, x, y + h / 10, area.right, area.bottom - h / 10, corner, corner);
    MoveToEx(dc, x + w * 2 / 5, y + h / 10, nullptr);
    LineTo(dc, x + w * 2 / 5, area.bottom - h / 10);
    for (const LONG offset : {h * 7 / 20, h * 11 / 20}) {
        MoveToEx(dc, x + w / 7, y + offset, nullptr);
        LineTo(dc, x + w / 3, y + offset);
    }
    SelectObject(dc, previous_brush);
    SelectObject(dc, previous_pen);
    DeleteObject(pen);
}

void draw_button_label(HWND button, HDC dc, RECT bounds, WorkspaceButtonStyle style, COLORREF foreground, UINT dpi) noexcept {
    const auto font = reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0));
    SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(dc, foreground);
    SetBkMode(dc, TRANSPARENT);
    std::array<wchar_t, 512> label{};
    const int length = GetWindowTextW(button, label.data(), static_cast<int>(label.size()));
    const UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
    if (style.icon == WorkspaceIcon::none) {
        DrawTextW(dc, label.data(), length, &bounds, flags | DT_CENTER);
        return;
    }
    if (style.kind == WorkspaceButton::quiet) {
        draw_workspace_icon(dc, bounds, style.icon, foreground, dpi);
        return;
    }
    const int icon_slot = workspace_scale(19, dpi);
    const int gap = workspace_scale(6, dpi);
    const bool recent = style.kind == WorkspaceButton::recent;
    SIZE text{};
    GetTextExtentPoint32W(dc, label.data(), length, &text);
    const LONG start = recent ? bounds.left + workspace_scale(12, dpi)
        : std::max(bounds.left, (bounds.left + bounds.right - text.cx - icon_slot - gap) / 2);
    draw_workspace_icon(dc, {start, bounds.top, start + icon_slot, bounds.bottom}, style.icon, foreground, dpi);
    bounds.left = start + icon_slot + gap;
    bounds.right -= workspace_scale(8, dpi);
    DrawTextW(dc, label.data(), length, &bounds, flags);
}

} // namespace

WorkspaceColors workspace_colors(HWND window) noexcept {
    if (!high_contrast_enabled()) return window_is_dark(window) ? dark : light;
    const auto face = GetSysColor(COLOR_BTNFACE), paper = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT);
    const auto edge = GetSysColor(COLOR_BTNTEXT), accent = GetSysColor(COLOR_HIGHLIGHT), on_accent = GetSysColor(COLOR_HIGHLIGHTTEXT);
    return {face, paper, paper, paper, edge, face, face, accent, text, text, GetSysColor(COLOR_GRAYTEXT), accent, on_accent,
        accent, on_accent, paper, text, true};
}

int workspace_scale(int dips, UINT dpi) noexcept {
    return MulDiv(dips, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

HBRUSH workspace_control_colors(HDC dc, COLORREF background, COLORREF foreground) noexcept {
    SetTextColor(dc, foreground);
    SetBkColor(dc, background);
    SetDCBrushColor(dc, background);
    return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

void round_workspace_rect(HDC dc, RECT bounds, int radius, COLORREF fill, COLORREF edge) noexcept {
    if (IsRectEmpty(&bounds)) return;
    const int saved = SaveDC(dc);
    if (!saved) return;
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, 2 * radius, 2 * radius);
    RestoreDC(dc, saved);
}

void draw_workspace_icon(HDC dc, RECT bounds, WorkspaceIcon icon, COLORREF foreground, UINT dpi) noexcept {
    const auto size = workspace_scale(16, dpi);
    const LONG left = (bounds.left + bounds.right - size) / 2;
    const LONG top = (bounds.top + bounds.bottom - size) / 2;
    if (icon == WorkspaceIcon::sidebar) {
        draw_sidebar_icon(dc, {left, top, left + size, top + size}, foreground, dpi);
        return;
    }
    const auto font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
    if (!font) return;
    const auto previous = SelectObject(dc, font);
    const auto old_color = SetTextColor(dc, foreground);
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const auto glyph = static_cast<wchar_t>(icon);
    DrawTextW(dc, &glyph, 1, &bounds, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    SetBkMode(dc, old_mode);
    SetTextColor(dc, old_color);
    SelectObject(dc, previous);
    DeleteObject(font);
}

std::optional<LRESULT> draw_workspace_button(const NMHDR& notice, WorkspaceButtonStyle style,
    const WorkspaceColors& colors) noexcept {
    if (notice.code != NM_CUSTOMDRAW || colors.high_contrast) return std::nullopt;
    const auto& draw = reinterpret_cast<const NMCUSTOMDRAW&>(notice);
    if (draw.dwDrawStage != CDDS_PREPAINT) return std::nullopt;
    const auto button = notice.hwndFrom;
    const auto dpi = GetDpiForWindow(button);
    const int saved = SaveDC(draw.hdc);
    if (!saved) return std::nullopt;
    const auto state = SendMessageW(button, BM_GETSTATE, 0, 0);
    const bool enabled = IsWindowEnabled(button) != FALSE;
    const bool checked = SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool pressed = enabled && ((state & BST_PUSHED) || (draw.uItemState & CDIS_SELECTED));
    const bool hot = enabled && ((state & BST_HOT) || (draw.uItemState & CDIS_HOT));
    const bool primary = enabled && style.kind == WorkspaceButton::primary;
    const bool segment = style.kind == WorkspaceButton::segment_first || style.kind == WorkspaceButton::segment_last;
    const bool focused = GetFocus() == button && !(SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    IntersectClipRect(draw.hdc, draw.rc.left, draw.rc.top, draw.rc.right, draw.rc.bottom);
    fill_theme_rect(draw.hdc, draw.rc, colors.toolbar);

    RECT bounds = draw.rc;
    const int radius = workspace_scale(7, dpi);
    InflateRect(&bounds, 0, -workspace_scale(segment ? 5 : 3, dpi));
    if (segment) {
        RECT track = bounds;
        if (style.kind == WorkspaceButton::segment_first) track.right += radius;
        else track.left -= radius;
        round_workspace_rect(draw.hdc, track, radius, colors.track, colors.track);
        InflateRect(&bounds, -workspace_scale(3, dpi), -workspace_scale(3, dpi));
    }
    const COLORREF background = primary ? (pressed || hot ? colors.selected_text : colors.accent)
        : pressed ? colors.pressed : checked ? (segment ? colors.raised : colors.selected)
        : hot ? colors.hover : style.kind == WorkspaceButton::secondary ? colors.toolbar : colors.track;
    const COLORREF edge = focused ? colors.accent : enabled && style.kind == WorkspaceButton::secondary && !hot && !pressed
        ? colors.border : background;
    if (primary || pressed || hot || checked || focused || style.kind == WorkspaceButton::secondary) {
        const auto fill = focused && !primary && !hot && !pressed && !checked && style.kind == WorkspaceButton::quiet
            ? colors.toolbar : background;
        round_workspace_rect(draw.hdc, bounds, segment ? radius - workspace_scale(3, dpi) : radius, fill, edge);
    }
    const COLORREF primary_label = pressed || hot ? colors.sidebar : colors.on_accent;
    const COLORREF foreground = !enabled ? colors.disabled : primary ? primary_label : checked ? colors.selected_text : colors.text;
    draw_button_label(button, draw.hdc, draw.rc, style, foreground, dpi);
    if (primary && focused) {
        RECT ring = bounds;
        InflateRect(&ring, -workspace_scale(3, dpi), -workspace_scale(3, dpi));
        DrawFocusRect(draw.hdc, &ring);
    }
    RestoreDC(draw.hdc, saved);
    return CDRF_SKIPDEFAULT;
}

void draw_workspace_tabs(HWND tabs, HDC dc, int hot_tab, int drop_target) noexcept {
    RECT client{};
    GetClientRect(tabs, &client);
    const auto colors = workspace_colors(tabs);
    fill_theme_rect(dc, client, colors.sidebar);
    const int saved = SaveDC(dc);
    if (!saved) return;
    if (const auto arrows = FindWindowExW(tabs, nullptr, UPDOWN_CLASSW, nullptr); arrows && IsWindowVisible(arrows)) {
        RECT area{};
        if (GetWindowRect(arrows, &area)) {
            MapWindowPoints(nullptr, tabs, reinterpret_cast<POINT*>(&area), 2);
            IntersectClipRect(dc, client.left, client.top, area.left, client.bottom);
        }
    }
    if (const auto font = SendMessageW(tabs, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
    SetBkMode(dc, TRANSPARENT);
    const auto count = TabCtrl_GetItemCount(tabs);
    const auto selected = TabCtrl_GetCurSel(tabs);
    const bool focused = GetFocus() == tabs && !(SendMessageW(tabs, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const auto dpi = GetDpiForWindow(tabs);
    for (int index = 0; index < count; ++index) {
        RECT area{};
        if (!TabCtrl_GetItemRect(tabs, index, &area) || !RectVisible(dc, &area)) continue;
        const bool active = index == selected;
        InflateRect(&area, -workspace_scale(2, dpi), -workspace_scale(2, dpi));
        const bool hot = index == hot_tab;
        const bool dragged = index == drop_target;
        const auto background = dragged ? colors.pressed : hot && !active ? colors.hover : colors.raised;
        if (active || hot || dragged) {
            const auto edge = active && focused ? colors.accent : active ? colors.border : background;
            round_workspace_rect(dc, area, workspace_scale(6, dpi), background, edge);
        }

        wchar_t text[512]{};
        TCITEMW item{.mask = TCIF_TEXT, .pszText = text, .cchTextMax = static_cast<int>(std::size(text))};
        if (TabCtrl_GetItem(tabs, index, &item)) {
            InflateRect(&area, -workspace_scale(11, dpi), 0);
            SetTextColor(dc, active ? colors.selected_text : hot ? colors.text : colors.muted);
            DrawTextW(dc, text, -1, &area, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    RestoreDC(dc, saved);
}

void add_workspace_tooltip(HWND& tooltip, HWND control, PCWSTR text) noexcept {
    if (!control) return;
    const auto owner = GetParent(control);
    if (!tooltip) {
        const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
        tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
            0, 0, 0, 0, owner, nullptr, instance, nullptr);
        if (!tooltip) return;
        set_tooltip_theme(tooltip, window_is_dark(owner));
    }
    TOOLINFOW tool{sizeof(tool)};
    tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tool.hwnd = owner;
    tool.uId = reinterpret_cast<UINT_PTR>(control);
    tool.lpszText = const_cast<PWSTR>(text);
    SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
}

} // namespace easymarkdown::platform
