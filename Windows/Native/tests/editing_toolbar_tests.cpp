#include "app/editing_toolbar.h"
#include "platform/localization.h"
#include "platform/preferences.h"
#include "platform/window_theme.h"
#include "platform/workspace_appearance.h"

#include <oleacc.h>
#include <wrl/client.h>

#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using namespace easymarkdown;
using Microsoft::WRL::ComPtr;

struct Item {
    int command;
    PCWSTR title;
    bool dropdown{};
};

constexpr std::array items{
    Item{1140, L"标题", true}, Item{1108, L"粗体"}, Item{1109, L"斜体"}, Item{1110, L"删除线"},
    Item{1141, L"列表", true}, Item{1142, L"代码", true}, Item{1143, L"插入", true},
};

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Window {
    ~Window() { if (handle) DestroyWindow(handle); }
    HWND handle{};
};

LRESULT CALLBACK host_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_NOTIFY && lparam) {
        const auto& note = *reinterpret_cast<const NMHDR*>(lparam);
        if (const auto result = app::handle_editing_toolbar_draw(note)) return *result;
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, host_proc, id);
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

template<typename Inspect>
void inspect_pixels(HWND toolbar, Inspect inspect) {
    RECT client{};
    require(GetClientRect(toolbar, &client) != FALSE && client.right > 0 && client.bottom > 0,
        "Could not read the painted toolbar bounds.");
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB};
    void* pixels{};
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> bitmap(
        CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &pixels, nullptr, 0), DeleteObject);
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> dc(CreateCompatibleDC(nullptr), DeleteDC);
    require(bitmap && dc && SelectObject(dc.get(), bitmap.get()), "Could not allocate a toolbar capture.");
    FillRect(dc.get(), &client, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    SendMessageW(toolbar, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc.get()), PRF_CLIENT | PRF_ERASEBKGND);
    inspect(dc.get(), client);
}

RECT button_rect(HWND toolbar, int command) {
    RECT bounds{};
    require(SendMessageW(toolbar, TB_GETRECT, static_cast<WPARAM>(command), reinterpret_cast<LPARAM>(&bounds)) != 0,
        "Could not locate the painted button.");
    return bounds;
}

bool has_light_mark(HDC dc, RECT bounds) noexcept {
    for (auto y = bounds.top; y < bounds.bottom; ++y) {
        for (auto x = bounds.left; x < bounds.right; ++x) {
            const auto color = GetPixel(dc, x, y);
            if (color != CLR_INVALID && GetRValue(color) >= 160) return true;
        }
    }
    return false;
}

void check_dark_glyphs(HWND toolbar) {
    inspect_pixels(toolbar, [&](HDC dc, const RECT& client) {
        require(GetPixel(dc, client.right - 1, client.bottom - 1) == platform::workspace_colors(toolbar).toolbar,
            "The Markdown toolbar background must use the application's dark color.");
        for (const auto& item : items) {
            auto bounds = button_rect(toolbar, item.command);
            if (item.dropdown) {
                auto arrow = bounds;
                arrow.left = (bounds.left + bounds.right * 2) / 3;
                require(has_light_mark(dc, arrow), "The dropdown arrow must remain visible in the dark theme.");
                bounds.right = arrow.left;
            }
            require(has_light_mark(dc, bounds), "Each Markdown icon must remain visible in the dark theme.");
        }
    });
}

void check_dark_states(HWND toolbar) {
    const auto bold_button = items[1].command;
    const auto index = SendMessageW(toolbar, TB_COMMANDTOINDEX, static_cast<WPARAM>(bold_button), 0);
    const auto bounds = button_rect(toolbar, bold_button);
    require(index >= 0, "Could not locate the bold button.");
    const auto dpi = GetDpiForWindow(toolbar);
    const auto sample_x = bounds.left + platform::workspace_scale(7, dpi);
    const auto sample_y = bounds.top + platform::workspace_scale(4, dpi);
    SendMessageW(toolbar, TB_SETHOTITEM, static_cast<WPARAM>(index), 0);
    inspect_pixels(toolbar, [&](HDC dc, const RECT&) {
        require(GetPixel(dc, sample_x, sample_y) == platform::workspace_colors(toolbar).hover,
            "A hot Markdown button must use the dark hover color.");
    });
    SendMessageW(toolbar, TB_PRESSBUTTON, static_cast<WPARAM>(bold_button), TRUE);
    inspect_pixels(toolbar, [&](HDC dc, const RECT&) {
        require(GetPixel(dc, sample_x, sample_y) == platform::workspace_colors(toolbar).pressed,
            "A pressed Markdown button must use the dark pressed color.");
    });
    SendMessageW(toolbar, TB_PRESSBUTTON, static_cast<WPARAM>(bold_button), FALSE);
    SendMessageW(toolbar, TB_SETHOTITEM, static_cast<WPARAM>(-1), 0);
}

void check_names(HWND toolbar) {
    const auto tooltip = reinterpret_cast<HWND>(SendMessageW(toolbar, TB_GETTOOLTIPS, 0, 0));
    require(tooltip != nullptr, "The editorial toolbar must expose its native tooltip window.");
    ComPtr<IAccessible> accessible;
    require(SUCCEEDED(AccessibleObjectFromWindow(toolbar, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&accessible))) && accessible,
        "The editorial toolbar must expose native accessibility.");
    for (std::size_t index = 0; index < items.size(); ++index) {
        const auto& item = items[index];
        RECT bounds{};
        require(SendMessageW(toolbar, TB_GETRECT, item.command, reinterpret_cast<LPARAM>(&bounds)) != 0,
            "Could not locate the hover target.");
        TTHITTESTINFOW hover{toolbar, {(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2}, {sizeof(TOOLINFOW)}};
        if (!SendMessageW(tooltip, TTM_HITTESTW, 0, reinterpret_cast<LPARAM>(&hover)) ||
            hover.ti.uId != static_cast<UINT_PTR>(item.command)) {
            std::cerr << "Hover at " << hover.pt.x << ',' << hover.pt.y << " found tool " << hover.ti.uId
                << " for command " << item.command << ", dark " << platform::window_is_dark(toolbar) << ".\n";
            require(false, "The icon center must hit its native hover target.");
        }
        wchar_t text[128]{};
        TOOLINFOW info{sizeof(info)};
        info.hwnd = toolbar;
        info.uId = static_cast<UINT_PTR>(item.command);
        info.lpszText = text;
        SendMessageW(tooltip, TTM_GETTEXTW, std::size(text), reinterpret_cast<LPARAM>(&info));
        require(std::wstring_view(text) == platform::tr(item.title), "The hover text must show the localized action name.");

        VARIANT child{};
        child.vt = VT_I4;
        child.lVal = static_cast<LONG>(index + 1);
        BSTR name{};
        const auto result = accessible->get_accName(child, &name);
        const bool labeled = SUCCEEDED(result) && name && std::wstring_view(name, SysStringLen(name)) == platform::tr(item.title);
        SysFreeString(name);
        require(labeled, "The icon must retain the localized accessible button name.");
    }
}

void check_toolbar(HWND toolbar, UINT dpi) {
    const auto images = reinterpret_cast<HIMAGELIST>(SendMessageW(toolbar, TB_GETIMAGELIST, 0, 0));
    require(images && ImageList_GetImageCount(images) == static_cast<int>(items.size()), "The toolbar needs seven native icons.");
    int width{}, height{};
    const auto size = MulDiv(16, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    require(ImageList_GetIconSize(images, &width, &height) && width == size && height == size, "Icons must follow the monitor DPI.");
    const auto button_width = MulDiv(40, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    const auto gap = MulDiv(8, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    RECT client{};
    GetClientRect(toolbar, &client);
    LONG previous_right{};
    for (std::size_t index = 0; index < items.size(); ++index) {
        const auto& item = items[index];
        TBBUTTON button{};
        require(SendMessageW(toolbar, TB_GETBUTTON, index, reinterpret_cast<LPARAM>(&button)) != 0, "Could not read a toolbar action.");
        require(button.idCommand == item.command && button.iBitmap == static_cast<int>(index) && !(button.fsStyle & BTNS_SHOWTEXT),
            "Markdown actions must use icons without visible captions.");
        require(((button.fsStyle & BTNS_WHOLEDROPDOWN) != 0) == item.dropdown, "Retain the native dropdown arrows on the four menus.");
        RECT rect{};
        require(SendMessageW(toolbar, TB_GETRECT, item.command, reinterpret_cast<LPARAM>(&rect)) != 0, "Could not locate a toolbar action.");
        if (rect.right - rect.left != button_width) {
            std::cerr << "Command " << item.command << " at " << dpi << " DPI is " << (rect.right - rect.left)
                << " pixels wide, expected " << button_width << ".\n";
        }
        require(rect.right - rect.left == button_width, "All Markdown buttons, including dropdowns, must use the same DPI-scaled width.");
        require(index == 0 || rect.left - previous_right == gap, "Adjacent toolbar buttons need the wider DPI-scaled horizontal gap.");
        POINT edge{rect.right - 2, (rect.top + rect.bottom) / 2};
        require(SendMessageW(toolbar, TB_HITTEST, 0, reinterpret_cast<LPARAM>(&edge)) == static_cast<LRESULT>(index),
            "The entire button width must remain clickable, including the dropdown side.");
        if (index != 0) {
            POINT between{previous_right + gap / 2, edge.y};
            require(SendMessageW(toolbar, TB_HITTEST, 0, reinterpret_cast<LPARAM>(&between)) < 0,
                "The gap between toolbar buttons must not trigger a command.");
        }
        previous_right = rect.right;
        if (rect.right > client.right || rect.bottom > client.bottom || rect.right - rect.left < size || rect.bottom - rect.top < size) {
            const auto padding = SendMessageW(toolbar, TB_GETPADDING, 0, 0);
            const auto button_size = SendMessageW(toolbar, TB_GETBUTTONSIZE, 0, 0);
            SIZE content{};
            SendMessageW(toolbar, TB_GETMAXSIZE, 0, reinterpret_cast<LPARAM>(&content));
            std::cerr << "Button " << item.command << " at " << dpi << " DPI has bounds " << rect.left << ',' << rect.top << ','
                << rect.right << ',' << rect.bottom << " in a " << client.right << 'x' << client.bottom << " toolbar. Content "
                << content.cx << 'x' << content.cy << ", button size " << LOWORD(button_size) << 'x' << HIWORD(button_size)
                << ", padding " << LOWORD(padding) << 'x' << HIWORD(padding) << ".\n";
            require(false, "Each icon and its hit target must fit in the toolbar.");
        }
    }
}

void check_format_control(HWND toolbar) {
    app::show_editing_toolbar(toolbar, false, true);
    require(SendMessageW(toolbar, TB_ISBUTTONHIDDEN, items.front().command, 0) != 0 &&
        SendMessageW(toolbar, TB_ISBUTTONHIDDEN, app::format_document_id, 0) == 0, "Show the format action only for the configuration document.");
    TBBUTTON format{};
    require(SendMessageW(toolbar, TB_GETBUTTON, items.size(), reinterpret_cast<LPARAM>(&format)) != 0 &&
        format.idCommand == app::format_document_id && (format.fsStyle & BTNS_SHOWTEXT) && format.iBitmap == I_IMAGENONE,
        "The configuration format action retains its visible caption.");
}

void check_separator_clearance(HWND toolbar, HWND host, int band_bottom) {
    RECT bounds{};
    require(GetWindowRect(toolbar, &bounds) != FALSE, "Could not read the toolbar window bounds.");
    MapWindowPoints(nullptr, host, reinterpret_cast<POINT*>(&bounds), 2);
    require(bounds.bottom < band_bottom, "The toolbar covers the workspace separator at the bottom of its band.");
}

void run(platform::AppLanguage language) {
    platform::set_ui_language(language);
    const auto instance = GetModuleHandleW(nullptr);
    const Window host{CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Toolbar test", WS_OVERLAPPEDWINDOW,
        0, 0, 720, 400, nullptr, nullptr, instance, nullptr)};
    require(host.handle != nullptr, "Could not create the toolbar test window.");
    require(SetWindowSubclass(host.handle, host_proc, 1, 0) != FALSE, "Could not route toolbar draw notifications.");
    const auto toolbar = app::create_editing_toolbar(host.handle, instance);
    require(toolbar != nullptr, "Could not create the Markdown toolbar.");
    ShowWindow(host.handle, SW_SHOWNOACTIVATE);
    app::show_editing_toolbar(toolbar, true, false);
    for (const UINT dpi : {96u, 120u, 144u, 192u, 96u}) {
        const RECT client{0, 0, MulDiv(464, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI), 300};
        constexpr int top = 10;
        const auto height = app::layout_editing_toolbar(toolbar, client, top, dpi);
        require(height > 0, "The visible toolbar needs layout space.");
        check_separator_clearance(toolbar, host.handle, top + height);
        check_toolbar(toolbar, dpi);
        check_names(toolbar);
    }
    check_format_control(toolbar);
}

void check_theme_switch() {
    const auto instance = GetModuleHandleW(nullptr);
    const Window host{CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Toolbar theme test", WS_OVERLAPPEDWINDOW,
        0, 0, 720, 400, nullptr, nullptr, instance, nullptr)};
    require(host.handle != nullptr && SetWindowSubclass(host.handle, host_proc, 1, 0), "Could not create a theme test host.");
    platform::apply_window_theme(host.handle, true);
    if (platform::high_contrast_enabled()) {
        require(!platform::window_is_dark(host.handle), "High contrast must retain the system's toolbar colors.");
        return;
    }
    const auto toolbar = app::create_editing_toolbar(host.handle, instance);
    require(toolbar != nullptr, "Could not create the editing toolbar under the dark theme.");
    ShowWindow(host.handle, SW_SHOWNOACTIVATE);
    app::show_editing_toolbar(toolbar, true, false);
    const UINT dpi = GetDpiForWindow(toolbar);
    const RECT client{0, 0, MulDiv(480, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI), 300};
    require(app::layout_editing_toolbar(toolbar, client, 10, dpi) > 0, "Could not lay out the dark toolbar.");
    check_dark_glyphs(toolbar);
    check_dark_states(toolbar);
    check_names(toolbar);
    const auto tooltip = reinterpret_cast<HWND>(SendMessageW(toolbar, TB_GETTOOLTIPS, 0, 0));
    require(SendMessageW(tooltip, TTM_GETTIPBKCOLOR, 0, 0) == static_cast<LRESULT>(platform::dark_colors.button) &&
        SendMessageW(tooltip, TTM_GETTIPTEXTCOLOR, 0, 0) == static_cast<LRESULT>(platform::dark_colors.text),
        "Native toolbar tooltips must use the dark colors.");
    check_format_control(toolbar);
    require(app::layout_editing_toolbar(toolbar, client, 10, dpi) > 0, "Could not lay out the formatting toolbar.");
    inspect_pixels(toolbar, [&](HDC dc, const RECT&) {
        require(has_light_mark(dc, button_rect(toolbar, app::format_document_id)), "The format caption must remain visible in the dark theme.");
    });
    app::show_editing_toolbar(toolbar, true, false);
    platform::apply_window_theme(host.handle, false);
    app::set_editing_toolbar_appearance(toolbar);
    require(app::layout_editing_toolbar(toolbar, client, 10, dpi) > 0, "Could not lay out the light toolbar.");
    RedrawWindow(host.handle, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    inspect_pixels(toolbar, [](HDC dc, const RECT& bounds) {
        const auto color = GetPixel(dc, bounds.right - 1, bounds.bottom - 1);
        require(color != CLR_INVALID && GetRValue(color) >= 160, "The editing toolbar must return to its light background.");
    });
    require(SendMessageW(tooltip, TTM_GETTIPBKCOLOR, 0, 0) == static_cast<LRESULT>(GetSysColor(COLOR_INFOBK)),
        "Native toolbar tooltips must restore the system colors.");
    check_names(toolbar);
    platform::apply_window_theme(host.handle, true);
    app::set_editing_toolbar_appearance(toolbar);
    check_dark_glyphs(toolbar);
}

} // namespace

int main() {
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    try {
        require(SUCCEEDED(apartment), "Could not initialize the accessibility test apartment.");
        require(GetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DESKTOP", nullptr, 0) != 0, "Run the toolbar check on the isolated desktop.");
        const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES};
        require(InitCommonControlsEx(&controls) != FALSE, "Could not initialize native toolbar controls.");
        for (const auto language : {platform::AppLanguage::simplified_chinese, platform::AppLanguage::traditional_chinese,
                platform::AppLanguage::english}) run(language);
        check_theme_switch();
        std::cout << "Markdown toolbar widths, gaps, hit targets, themes, tooltips, accessible names and DPI passed.\n";
    } catch (const std::exception& error) {
        if (SUCCEEDED(apartment)) CoUninitialize();
        std::cerr << error.what() << '\n';
        return 1;
    }
    CoUninitialize();
}
