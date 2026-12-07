#include "platform/menu_theme.h"
#include "platform/window_theme.h"

#include <commctrl.h>

#include <array>
#include <bit>
#include <memory>
#include <optional>

namespace easymarkdown::platform {
namespace {

enum class PreferredTheme { system, dark = 2, light = 3 };

bool supports_preferred_theme() noexcept {
    using ReadVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto read_version = std::bit_cast<ReadVersion>(ntdll ? GetProcAddress(ntdll, "RtlGetVersion") : nullptr);
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    constexpr DWORD windows_10_1903 = 18362;
    return read_version && read_version(&version) == 0 && version.dwMajorVersion == 10 && version.dwBuildNumber >= windows_10_1903;
}

class NativeMenuTheme {
public:
    NativeMenuTheme() noexcept {
        // These optional UxTheme entries provide process-local popup styling. Ordinal 135
        // had a different signature before Windows 10 version 1903.
        if (!supports_preferred_theme()) return;
        module_ = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) return;
        allow_ = resolve<AllowWindow>(133);
        set_ = resolve<SetPreferredTheme>(135);
        flush_ = resolve<FlushMenuThemes>(136);
    }

    ~NativeMenuTheme() { if (module_) FreeLibrary(module_); }
    NativeMenuTheme(const NativeMenuTheme&) = delete;
    NativeMenuTheme& operator=(const NativeMenuTheme&) = delete;

    void set(PreferredTheme next) noexcept {
        if (!set_ || !flush_ || current_ == next) return;
        current_ = next;
        set_(next);
        flush_();
    }

    void allow(HWND window, bool dark) const noexcept {
        if (allow_) allow_(window, dark);
    }

private:
    using AllowWindow = bool(WINAPI*)(HWND, bool);
    using SetPreferredTheme = PreferredTheme(WINAPI*)(PreferredTheme);
    using FlushMenuThemes = void(WINAPI*)();

    template <typename Function>
    Function resolve(WORD ordinal) const noexcept {
        return std::bit_cast<Function>(GetProcAddress(module_, MAKEINTRESOURCEA(ordinal)));
    }

    HMODULE module_{};
    AllowWindow allow_{};
    SetPreferredTheme set_{};
    FlushMenuThemes flush_{};
    std::optional<PreferredTheme> current_;
};

NativeMenuTheme& native_menu_theme() noexcept {
    static NativeMenuTheme theme;
    return theme;
}

constexpr UINT_PTR menu_bar_subclass_id = 1;
using MenuTitle = std::array<wchar_t, 128>;

MenuTitle menu_title(HMENU menu, ULONG_PTR submenu) noexcept {
    MenuTitle text{};
    if (!submenu) return text;
    const auto count = GetMenuItemCount(menu);
    for (int index = 0; index < count; ++index) {
        if (GetSubMenu(menu, index) != reinterpret_cast<HMENU>(submenu)) continue;
        MENUITEMINFOW item{.cbSize = sizeof(MENUITEMINFOW), .fMask = MIIM_STRING,
            .dwTypeData = text.data(), .cch = static_cast<UINT>(text.size())};
        GetMenuItemInfoW(menu, static_cast<UINT>(index), TRUE, &item);
        break;
    }
    return text;
}

class MenuFont {
public:
    MenuFont(HDC dc, UINT dpi) noexcept : dc_(dc) {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) {
            font_ = CreateFontIndirectW(&metrics.lfMenuFont);
        }
        original_ = SelectObject(dc_, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    }

    ~MenuFont() {
        if (original_) SelectObject(dc_, original_);
        if (font_) DeleteObject(font_);
    }

    MenuFont(const MenuFont&) = delete;
    MenuFont& operator=(const MenuFont&) = delete;

private:
    HDC dc_;
    HFONT font_{};
    HGDIOBJ original_{};
};

bool measure_heading(HWND window, const MenuTitle& text, MEASUREITEMSTRUCT& item) noexcept {
    if (!text.front()) return false;
    const auto dc = GetDC(window);
    if (!dc) return false;
    const auto dpi = GetDpiForWindow(window);
    {
        const MenuFont font{dc, dpi};
        RECT bounds{};
        DrawTextW(dc, text.data(), -1, &bounds, DT_CALCRECT | DT_SINGLELINE);
        item.itemWidth = static_cast<UINT>(bounds.right + MulDiv(10, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI));
        item.itemHeight = static_cast<UINT>(GetSystemMetricsForDpi(SM_CYMENU, dpi));
    }
    ReleaseDC(window, dc);
    return true;
}

bool draw_heading(HWND window, const MenuTitle& text, const DRAWITEMSTRUCT& item) noexcept {
    if (!text.front()) return false;
    const auto background = (item.itemState & ODS_SELECTED) ? dark_colors.pressed
        : (item.itemState & ODS_HOTLIGHT) ? dark_colors.hover : dark_colors.surface;
    const bool disabled = (item.itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    const auto saved = SaveDC(item.hDC);
    if (!saved) return false;
    {
        const MenuFont font{item.hDC, GetDpiForWindow(window)};
        fill_theme_rect(item.hDC, item.rcItem, background);
        SetTextColor(item.hDC, disabled ? dark_colors.muted : dark_colors.text);
        SetBkMode(item.hDC, TRANSPARENT);
        RECT bounds = item.rcItem;
        const UINT flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | ((item.itemState & ODS_NOACCEL) ? DT_HIDEPREFIX : 0);
        DrawTextW(item.hDC, text.data(), -1, &bounds, flags);
    }
    RestoreDC(item.hDC, saved);
    return true;
}

LRESULT CALLBACK menu_bar_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_MEASUREITEM && !wparam && lparam) {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
        if (item.CtlType == ODT_MENU && measure_heading(window, menu_title(GetMenu(window), item.itemData), item)) return TRUE;
    }
    if (message == WM_DRAWITEM && !wparam && lparam) {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (item.CtlType == ODT_MENU && draw_heading(window, menu_title(GetMenu(window), item.itemData), item)) return TRUE;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, menu_bar_proc, id);
    return DefSubclassProc(window, message, wparam, lparam);
}

bool style_menu_headings(HMENU menu, bool dark) noexcept {
    const auto count = GetMenuItemCount(menu);
    if (count < 0) return false;
    bool complete = true;
    for (int index = 0; index < count; ++index) {
        MENUITEMINFOW item{.cbSize = sizeof(MENUITEMINFOW), .fMask = MIIM_FTYPE | MIIM_SUBMENU | MIIM_DATA};
        const auto position = static_cast<UINT>(index);
        if (!GetMenuItemInfoW(menu, position, TRUE, &item)) {
            complete = false;
            continue;
        }
        const auto submenu = reinterpret_cast<ULONG_PTR>(item.hSubMenu);
        if (!submenu || (item.fType & (MFT_SEPARATOR | MFT_BITMAP))) continue;
        const bool owner_drawn = (item.fType & MFT_OWNERDRAW) != 0;
        const bool set = dark && !owner_drawn && item.dwItemData == 0;
        const bool clear = !dark && owner_drawn && item.dwItemData == submenu;
        if (!set && !clear) continue;

        // Retaining MIIM_STRING lets Windows keep the label and its Alt mnemonic.
        item.fMask = MIIM_FTYPE | MIIM_DATA;
        item.fType ^= MFT_OWNERDRAW;
        item.dwItemData = dark ? submenu : 0;
        if (!SetMenuItemInfoW(menu, position, TRUE, &item)) complete = false;
    }
    return complete;
}

bool set_menu_background(HMENU menu, HBRUSH brush) noexcept {
    const MENUINFO info{.cbSize = sizeof(MENUINFO), .fMask = MIM_BACKGROUND, .hbrBack = brush};
    return SetMenuInfo(menu, &info) != FALSE;
}

void apply_menu_bar(HWND window, HMENU menu, bool dark) noexcept {
    const bool applied = GetWindowSubclass(window, menu_bar_proc, menu_bar_subclass_id, nullptr) != FALSE;
    if (dark == applied) return;
    if (dark) {
        static const std::unique_ptr<std::remove_pointer_t<HBRUSH>, decltype(&DeleteObject)> brush{
            CreateSolidBrush(dark_colors.surface), DeleteObject};
        if (!brush || !SetWindowSubclass(window, menu_bar_proc, menu_bar_subclass_id, 0)) return;
        if (style_menu_headings(menu, true) && set_menu_background(menu, brush.get())) {
            DrawMenuBar(window);
            return;
        }
    }
    const bool headings_restored = style_menu_headings(menu, false);
    set_menu_background(menu, nullptr);
    if (headings_restored) RemoveWindowSubclass(window, menu_bar_proc, menu_bar_subclass_id);
    DrawMenuBar(window);
}

} // namespace

void allow_native_dark_mode(HWND window, bool dark) noexcept {
    if (window) native_menu_theme().allow(window, dark);
}

void apply_menu_theme(HWND window) noexcept {
    const bool high_contrast = high_contrast_enabled();
    const bool dark = !high_contrast && window_is_dark(window);
    native_menu_theme().set(high_contrast ? PreferredTheme::system : dark ? PreferredTheme::dark : PreferredTheme::light);
    allow_native_dark_mode(window, dark);
    if (window && !(GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)) {
        if (const auto menu = GetMenu(window)) apply_menu_bar(window, menu, dark);
    }
}

} // namespace easymarkdown::platform
