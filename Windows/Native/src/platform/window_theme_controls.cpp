#include "platform/window_theme.h"
#include "platform/window_theme_controls.h"
#include "platform/menu_theme.h"

#include <uxtheme.h>

#include <algorithm>
#include <array>
#include <cwchar>

namespace easymarkdown::platform::theme_detail {
namespace {

constexpr UINT_PTR control_subclass = 1;

struct Brushes {
    HBRUSH surface{CreateSolidBrush(dark_colors.surface)};
    HBRUSH field{CreateSolidBrush(dark_colors.field)};
    ~Brushes() {
        if (surface) DeleteObject(surface);
        if (field) DeleteObject(field);
    }
};

bool is_class(HWND control, PCWSTR name) noexcept {
    wchar_t klass[64]{};
    return GetClassNameW(control, klass, static_cast<int>(std::size(klass))) && _wcsicmp(klass, name) == 0;
}

int scale(HWND window, int size) noexcept {
    return MulDiv(size, static_cast<int>(GetDpiForWindow(window)), USER_DEFAULT_SCREEN_DPI);
}

void frame(HDC dc, const RECT& bounds, COLORREF color) noexcept {
    const auto previous = SetDCBrushColor(dc, color);
    FrameRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}

void prepare_text(HWND control, HDC dc, COLORREF color) noexcept {
    const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
}

int draw_label(HWND control, HDC dc, RECT bounds, UINT flags, COLORREF color) noexcept {
    std::array<wchar_t, 1024> text{};
    const int length = GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
    prepare_text(control, dc, color);
    if (!(flags & DT_NOPREFIX) && (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL)) flags |= DT_HIDEPREFIX;
    return DrawTextW(dc, text.data(), length, &bounds, flags);
}

void outline_focus(HWND control, HDC dc, RECT bounds) noexcept {
    if (GetFocus() != control || (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) return;
    InflateRect(&bounds, -scale(control, 3), -scale(control, 3));
    DrawFocusRect(dc, &bounds);
}

bool is_check_button(LONG_PTR style) noexcept {
    switch (style & BS_TYPEMASK) {
    case BS_CHECKBOX:
    case BS_AUTOCHECKBOX:
    case BS_3STATE:
    case BS_AUTO3STATE: return true;
    default: return false;
    }
}

void draw_check_mark(HWND button, HDC dc, RECT box, LRESULT checked, COLORREF color) noexcept {
    if (!checked) return;
    const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto previous = SetDCPenColor(dc, color);
    const int inset = scale(button, 3);
    const int center = (box.top + box.bottom) / 2;
    MoveToEx(dc, box.left + inset, center, nullptr);
    if (checked == BST_INDETERMINATE) {
        LineTo(dc, box.right - inset, center);
    } else {
        LineTo(dc, (box.left + box.right) / 2 - 1, box.bottom - inset - 1);
        LineTo(dc, box.right - inset, box.top + inset);
    }
    SetDCPenColor(dc, previous);
    SelectObject(dc, old_pen);
}

void draw_check_button(HWND button, HDC dc, RECT bounds, LRESULT checked, bool pressed, bool enabled) noexcept {
    fill_theme_rect(dc, bounds, dark_colors.surface);
    const int size = scale(button, 14);
    const LONG y = bounds.top + (bounds.bottom - bounds.top - size) / 2;
    const RECT box{bounds.left, y, bounds.left + size, y + size};
    const COLORREF edge = enabled && checked ? dark_colors.accent : dark_colors.border;
    fill_theme_rect(dc, box, pressed ? dark_colors.hover : dark_colors.field);
    frame(dc, box, edge);
    draw_check_mark(button, dc, box, checked, enabled ? dark_colors.accent : dark_colors.muted);
    bounds.left = box.right + scale(button, 7);
    draw_label(button, dc, bounds, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS,
        enabled ? dark_colors.text : dark_colors.muted);
    bounds.left -= scale(button, 4);
    outline_focus(button, dc, bounds);
}

void draw_push_button(const NMCUSTOMDRAW& draw, LONG_PTR style) noexcept {
    const auto button = draw.hdr.hwndFrom;
    const auto state = SendMessageW(button, BM_GETSTATE, 0, 0);
    const bool enabled = IsWindowEnabled(button) != FALSE;
    const bool pressed = (state & BST_PUSHED) || (draw.uItemState & CDIS_SELECTED);
    const auto checked = is_check_button(style) ? SendMessageW(button, BM_GETCHECK, 0, 0) : BST_UNCHECKED;
    if (is_check_button(style) && !(style & BS_PUSHLIKE)) {
        draw_check_button(button, draw.hdc, draw.rc, checked, pressed, enabled);
        return;
    }
    const bool hot = (state & BST_HOT) || (draw.uItemState & CDIS_HOT);
    const auto background = !enabled ? dark_colors.surface : pressed || checked ? dark_colors.pressed
        : hot ? dark_colors.hover : dark_colors.button;
    const auto foreground = enabled ? dark_colors.text : dark_colors.muted;
    const bool primary = (style & BS_TYPEMASK) == BS_DEFPUSHBUTTON || (draw.uItemState & CDIS_DEFAULT);
    fill_theme_rect(draw.hdc, draw.rc, background);
    frame(draw.hdc, draw.rc, enabled && (primary || checked) ? dark_colors.accent : dark_colors.border);
    RECT label = draw.rc;
    InflateRect(&label, -scale(button, 4), 0);
    const bool multiline = (style & BS_MULTILINE) != 0;
    const UINT flags = DT_CENTER | DT_END_ELLIPSIS | (multiline ? DT_WORDBREAK : DT_SINGLELINE | DT_VCENTER);
    if (multiline) {
        const int height = draw_label(button, draw.hdc, label, flags | DT_CALCRECT, foreground);
        label.top += std::max<LONG>(0, (label.bottom - label.top - height) / 2);
    }
    draw_label(button, draw.hdc, label, flags, foreground);
    outline_focus(button, draw.hdc, draw.rc);
}

enum class ControlKind : DWORD_PTR { combo, group };

void paint_group(HWND control, HDC dc, RECT bounds) noexcept {
    std::array<wchar_t, 256> text{};
    const int length = GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
    prepare_text(control, dc, dark_colors.text);
    RECT label{bounds.left, bounds.top, bounds.right, bounds.bottom};
    const UINT prefix = (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0;
    DrawTextW(dc, text.data(), length, &label, DT_SINGLELINE | prefix | DT_CALCRECT);
    bounds.top += (label.bottom - label.top) / 2;
    frame(dc, bounds, dark_colors.border);
    OffsetRect(&label, scale(control, 8), 0);
    InflateRect(&label, scale(control, 3), 0);
    fill_theme_rect(dc, label, dark_colors.surface);
    InflateRect(&label, -scale(control, 3), 0);
    DrawTextW(dc, text.data(), length, &label, DT_SINGLELINE | prefix);
}

void paint_combo(HWND combo, HDC dc, RECT bounds) noexcept {
    const bool enabled = IsWindowEnabled(combo) != FALSE;
    const bool expanded = SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0;
    fill_theme_rect(dc, bounds, enabled ? dark_colors.field : dark_colors.surface);
    frame(dc, bounds, enabled && (GetFocus() == combo || expanded) ? dark_colors.accent : dark_colors.border);
    RECT drop = bounds;
    drop.left = std::max(drop.left, drop.right - scale(combo, 21));
    const LONG x = (drop.left + drop.right) / 2;
    const LONG y = (drop.top + drop.bottom) / 2;
    const int half = scale(combo, 3);
    const POINT arrow[]{{x - half, y - 1}, {x + half, y - 1}, {x, y + half}};
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, enabled ? dark_colors.text : dark_colors.muted);
    Polygon(dc, arrow, static_cast<int>(std::size(arrow)));
    bounds.left += scale(combo, 6);
    bounds.right = drop.left;
    draw_label(combo, dc, bounds, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX,
        enabled ? dark_colors.text : dark_colors.muted);
}

LRESULT CALLBACK control_proc(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR kind) noexcept {
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(control, control_proc, id);
    } else if (window_is_dark(control)) {
        if (message == WM_ERASEBKGND) return TRUE;
        if (message == WM_PAINT || message == WM_PRINTCLIENT) {
            PAINTSTRUCT paint{};
            const auto dc = message == WM_PAINT ? BeginPaint(control, &paint) : reinterpret_cast<HDC>(wparam);
            const int saved = SaveDC(dc);
            RECT bounds{};
            GetClientRect(control, &bounds);
            if (kind == static_cast<DWORD_PTR>(ControlKind::combo)) paint_combo(control, dc, bounds);
            else paint_group(control, dc, bounds);
            if (saved) RestoreDC(dc, saved);
            if (message == WM_PAINT) EndPaint(control, &paint);
            return 0;
        }
        if (message == WM_CTLCOLORLISTBOX) {
            return reinterpret_cast<LRESULT>(color_control(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam)));
        }
    }
    return DefSubclassProc(control, message, wparam, lparam);
}

LRESULT CALLBACK native_theme_proc(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, native_theme_proc, id);
    return DefSubclassProc(control, message, wparam, lparam);
}

void style_native_frame(HWND control, bool dark) noexcept {
    const bool styled = GetWindowSubclass(control, native_theme_proc, control_subclass, nullptr) != FALSE;
    if (styled == dark) return;
    if (dark && !SetWindowSubclass(control, native_theme_proc, control_subclass, 0)) return;
    if (!dark) RemoveWindowSubclass(control, native_theme_proc, control_subclass);
    allow_native_dark_mode(control, dark);
    SetWindowTheme(control, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
}

} // namespace

HBRUSH color_control(UINT message, HDC dc, HWND control) noexcept {
    if (message != WM_CTLCOLORDLG && message != WM_CTLCOLORSTATIC && message != WM_CTLCOLOREDIT &&
        message != WM_CTLCOLORLISTBOX && message != WM_CTLCOLORBTN) return nullptr;
    const bool field = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX ||
        (message == WM_CTLCOLORSTATIC && is_class(control, WC_EDITW));
    SetTextColor(dc, control && !IsWindowEnabled(control) ? dark_colors.muted : dark_colors.text);
    SetBkColor(dc, field ? dark_colors.field : dark_colors.surface);
    static const Brushes brushes;
    return field ? brushes.field : brushes.surface;
}

std::optional<LRESULT> draw_control(const NMHDR& notice) noexcept {
    if (notice.code != NM_CUSTOMDRAW || !is_class(notice.hwndFrom, WC_BUTTONW)) return std::nullopt;
    const auto& draw = reinterpret_cast<const NMCUSTOMDRAW&>(notice);
    const auto style = GetWindowLongPtrW(notice.hwndFrom, GWL_STYLE);
    const auto type = style & BS_TYPEMASK;
    if (draw.dwDrawStage != CDDS_PREPAINT || (type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON && !is_check_button(style))) {
        return std::nullopt;
    }
    const int saved = SaveDC(draw.hdc);
    draw_push_button(draw, style);
    if (saved) RestoreDC(draw.hdc, saved);
    return CDRF_SKIPDEFAULT;
}

void attach_control(HWND control) noexcept {
    const auto style = GetWindowLongPtrW(control, GWL_STYLE);
    if (is_class(control, WC_COMBOBOXW) && (style & CBS_DROPDOWNLIST) == CBS_DROPDOWNLIST) {
        SetWindowSubclass(control, control_proc, control_subclass, static_cast<DWORD_PTR>(ControlKind::combo));
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(control, &info) && info.hwndList) style_native_frame(info.hwndList, window_is_dark(control));
    } else if (is_class(control, WC_BUTTONW) && (style & BS_TYPEMASK) == BS_GROUPBOX) {
        SetWindowSubclass(control, control_proc, control_subclass, static_cast<DWORD_PTR>(ControlKind::group));
    } else if (is_class(control, WC_EDITW) || is_class(control, WC_LISTBOXW) ||
        is_class(control, L"Scintilla") || is_class(control, L"EasyMarkdown.MarkdownReader")) {
        style_native_frame(control, window_is_dark(control));
    }
}

} // namespace easymarkdown::platform::theme_detail
