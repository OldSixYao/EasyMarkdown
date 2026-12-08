#include "platform/window_theme.h"
#include "platform/menu_theme.h"
#include "platform/window_theme_controls.h"

#include <dwmapi.h>
#include <uxtheme.h>

#include <iterator>

namespace easymarkdown::platform {
namespace {

constexpr wchar_t appearance_property[] = L"EasyMarkdown.WindowAppearance";
constexpr wchar_t tooltip_property[] = L"EasyMarkdown.TooltipAppearance";
constexpr UINT_PTR theme_subclass = 1;
constexpr ULONG_PTR light_appearance = 1;
constexpr ULONG_PTR dark_appearance = 2;

struct MessageBoxTheme {
    HWND owner;
    PCWSTR title;
    HHOOK hook{};
    MessageBoxTheme* previous{};
};

thread_local MessageBoxTheme* active_message_box{};

LRESULT CALLBACK message_box_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, message_box_proc, id);
    if (message == WM_SETTINGCHANGE || message == WM_THEMECHANGED || message == WM_SYSCOLORCHANGE) {
        if (window_is_dark(window) == high_contrast_enabled()) apply_window_theme(window, true);
    }
    if ((message != WM_PAINT && message != WM_PRINTCLIENT) || !window_is_dark(window)) {
        return DefSubclassProc(window, message, wparam, lparam);
    }
    PAINTSTRUCT paint{};
    const auto dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wparam);
    RECT bounds{};
    GetClientRect(window, &bounds);
    fill_theme_rect(dc, bounds, dark_colors.surface);
    if (message == WM_PAINT) EndPaint(window, &paint);
    if (message == WM_PRINTCLIENT && (lparam & PRF_CHILDREN)) {
        return DefSubclassProc(window, message, wparam, lparam & ~PRF_CLIENT);
    }
    return 0;
}

LRESULT CALLBACK message_box_hook(int code, WPARAM wparam, LPARAM lparam) noexcept {
    const auto state = active_message_box;
    const auto hook = state ? state->hook : nullptr;
    if (code == HCBT_ACTIVATE && hook) {
        const auto dialog = reinterpret_cast<HWND>(wparam);
        wchar_t klass[8]{};
        wchar_t caption[256]{};
        if (GetWindow(dialog, GW_OWNER) == GetAncestor(state->owner, GA_ROOT) &&
            GetClassNameW(dialog, klass, static_cast<int>(std::size(klass))) && lstrcmpW(klass, L"#32770") == 0 &&
            GetWindowTextW(dialog, caption, static_cast<int>(std::size(caption))) && lstrcmpW(caption, state->title) == 0) {
            UnhookWindowsHookEx(state->hook);
            state->hook = nullptr;
            apply_window_theme(dialog, true);
            if (window_is_dark(dialog) && SetWindowSubclass(dialog, message_box_proc, theme_subclass, 0)) {
                SetWindowLongPtrW(dialog, GWL_STYLE, GetWindowLongPtrW(dialog, GWL_STYLE) | WS_CLIPCHILDREN);
            }
        }
    }
    return CallNextHookEx(hook, code, wparam, lparam);
}

LRESULT CALLBACK container_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id,
    DWORD_PTR native_client) noexcept {
    if (message == WM_NCDESTROY) {
        RemovePropW(window, appearance_property);
        RemoveWindowSubclass(window, container_proc, id);
    } else if (native_client && window_is_dark(window)) {
        if (message == WM_ERASEBKGND) {
            RECT bounds{};
            GetClientRect(window, &bounds);
            fill_theme_rect(reinterpret_cast<HDC>(wparam), bounds, dark_colors.surface);
            return TRUE;
        }
        if (message == WM_NOTIFY && lparam) {
            if (const auto result = theme_detail::draw_control(*reinterpret_cast<const NMHDR*>(lparam))) return *result;
        }
        if (const auto brush = theme_detail::color_control(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam))) {
            return reinterpret_cast<LRESULT>(brush);
        }
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

BOOL CALLBACK theme_child(HWND child, LPARAM) noexcept {
    apply_control_theme(child);
    return TRUE;
}

LRESULT CALLBACK tooltip_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_NCDESTROY) {
        RemovePropW(window, tooltip_property);
        RemoveWindowSubclass(window, tooltip_proc, id);
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

} // namespace

bool high_contrast_enabled() noexcept {
    HIGHCONTRASTW state{sizeof(state)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0) && (state.dwFlags & HCF_HIGHCONTRASTON);
}

bool window_is_dark(HWND window) noexcept {
    while (const auto root = GetAncestor(window, GA_ROOT)) {
        const auto value = reinterpret_cast<ULONG_PTR>(GetPropW(root, appearance_property));
        if (value) return value == dark_appearance;
        window = GetWindow(root, GW_OWNER);
    }
    return false;
}

void apply_window_theme(HWND window, bool dark, bool native_client) noexcept {
    if (!window) return;
    const BOOL dark_caption = dark && !high_contrast_enabled();
    SetPropW(window, appearance_property, reinterpret_cast<HANDLE>(dark_caption ? dark_appearance : light_appearance));
    SetWindowSubclass(window, container_proc, theme_subclass, native_client ? 1 : 0);
    apply_menu_theme(window);
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_caption, sizeof(dark_caption));
    EnumChildWindows(window, theme_child, 0);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void theme_container(HWND window) noexcept {
    if (window) SetWindowSubclass(window, container_proc, theme_subclass, 1);
}

void apply_control_theme(HWND control) noexcept {
    if (control) theme_detail::attach_control(control);
}

void set_tooltip_theme(HWND tooltip, bool dark) noexcept {
    if (!tooltip) return;
    const bool was_dark = GetPropW(tooltip, tooltip_property) != nullptr;
    if (dark == was_dark) return;
    if (dark) {
        if (!SetWindowSubclass(tooltip, tooltip_proc, theme_subclass, 0) ||
            !SetPropW(tooltip, tooltip_property, reinterpret_cast<HANDLE>(dark_appearance))) return;
        // The tooltip uses these colors when its visual style is disabled.
        SetWindowTheme(tooltip, L"", L"");
        SendMessageW(tooltip, TTM_SETTIPBKCOLOR, dark_colors.button, 0);
        SendMessageW(tooltip, TTM_SETTIPTEXTCOLOR, dark_colors.text, 0);
    } else {
        RemovePropW(tooltip, tooltip_property);
        SetWindowTheme(tooltip, nullptr, nullptr);
        SendMessageW(tooltip, TTM_SETTIPBKCOLOR, GetSysColor(COLOR_INFOBK), 0);
        SendMessageW(tooltip, TTM_SETTIPTEXTCOLOR, GetSysColor(COLOR_INFOTEXT), 0);
    }
    InvalidateRect(tooltip, nullptr, TRUE);
}

void fill_theme_rect(HDC dc, const RECT& bounds, COLORREF color) noexcept {
    const auto previous = SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}

int show_message_box(HWND owner, PCWSTR message, PCWSTR title, UINT options) noexcept {
    if (!window_is_dark(owner)) return MessageBoxW(owner, message, title, options);
    MessageBoxTheme state{owner, title, nullptr, active_message_box};
    active_message_box = &state;
    state.hook = SetWindowsHookExW(WH_CBT, message_box_hook, nullptr, GetCurrentThreadId());
    const int result = MessageBoxW(owner, message, title, options);
    if (state.hook) UnhookWindowsHookEx(state.hook);
    active_message_box = state.previous;
    return result;
}

} // namespace easymarkdown::platform
