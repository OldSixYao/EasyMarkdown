#include "platform/task_dialog_theme.h"

#include "platform/localization.h"
#include "platform/window_theme.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace easymarkdown::platform {
namespace {

constexpr std::array common_buttons{
    TASKDIALOG_BUTTON{IDOK, L"确定"}, TASKDIALOG_BUTTON{IDNO, L"否"},
    TASKDIALOG_BUTTON{IDCANCEL, L"取消"}, TASKDIALOG_BUTTON{IDCLOSE, L"关闭"},
};
constexpr std::array common_flags{TDCBF_OK_BUTTON, TDCBF_NO_BUTTON, TDCBF_CANCEL_BUTTON, TDCBF_CLOSE_BUTTON};
constexpr UINT supported_flags = TDF_ENABLE_HYPERLINKS | TDF_USE_HICON_MAIN | TDF_ALLOW_DIALOG_CANCELLATION |
    TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
constexpr UINT supported_buttons = TDCBF_OK_BUTTON | TDCBF_NO_BUTTON | TDCBF_CANCEL_BUTTON | TDCBF_CLOSE_BUTTON;
constexpr std::size_t maximum_buttons = 4;

bool short_text(PCWSTR text, std::size_t limit) noexcept {
    return !text || (!IS_INTRESOURCE(text) && std::wstring_view{text}.size() <= limit);
}

bool supports_dark_dialog(const TASKDIALOGCONFIG& config) noexcept {
    return config.cbSize == sizeof(config) &&
        !(static_cast<UINT>(config.dwFlags) & ~supported_flags) && !(static_cast<UINT>(config.dwCommonButtons) & ~supported_buttons) &&
        !config.cRadioButtons && !config.pszVerificationText && !config.pszExpandedInformation && !config.pszFooterIcon &&
        !config.cxWidth && config.cButtons <= maximum_buttons && (!config.cButtons || config.pButtons) &&
        short_text(config.pszWindowTitle, 128) && short_text(config.pszMainInstruction, 512) &&
        short_text(config.pszContent, 512) && short_text(config.pszFooter, 512);
}

struct EmptyDialog {
    DLGTEMPLATE window{};
    WORD menu{}, klass{}, caption{};
};

struct TaskDialog {
    const TASKDIALOGCONFIG& config;
    HINSTANCE instance;
    std::array<TASKDIALOG_BUTTON, maximum_buttons> buttons{};
    UINT count{};
    int default_button{};
    HFONT body{};
    HFONT heading{};
    bool initialized{};
    bool applying_theme{};

    TaskDialog(const TASKDIALOGCONFIG& source, HINSTANCE module) noexcept : config(source), instance(module) {}
    ~TaskDialog() {
        if (heading) DeleteObject(heading);
        if (body) DeleteObject(body);
    }
    TaskDialog(const TaskDialog&) = delete;
    TaskDialog& operator=(const TaskDialog&) = delete;

    bool read_buttons() noexcept;
    [[nodiscard]] bool has_button(int id) const noexcept;
    [[nodiscard]] bool can_cancel() const noexcept {
        return has_button(IDCANCEL) || (config.dwFlags & TDF_ALLOW_DIALOG_CANCELLATION);
    }
    HRESULT notify(HWND dialog, UINT event, WPARAM param = 0, LPARAM data = 0) const noexcept {
        return config.pfCallback ? config.pfCallback(dialog, event, param, data, config.lpCallbackData) : S_OK;
    }
};

bool TaskDialog::has_button(int id) const noexcept {
    return std::any_of(buttons.begin(), buttons.begin() + count,
        [id](const TASKDIALOG_BUTTON& button) { return button.nButtonID == id; });
}

bool TaskDialog::read_buttons() noexcept {
    const auto append = [&](TASKDIALOG_BUTTON button) {
        if (count == buttons.size() || button.nButtonID < 1 || button.nButtonID > 0xffff || has_button(button.nButtonID) ||
            !button.pszButtonText || !short_text(button.pszButtonText, 80)) return false;
        buttons[count++] = button;
        return true;
    };
    for (UINT index = 0; index < config.cButtons; ++index) {
        if (!append(config.pButtons[index])) return false;
    }
    for (std::size_t index = 0; index < common_flags.size(); ++index) {
        if (!(config.dwCommonButtons & common_flags[index])) continue;
        const auto& button = common_buttons[index];
        if (!append({button.nButtonID, tr(button.pszButtonText)})) return false;
    }
    if (!count) append({IDOK, tr(L"确定")});
    default_button = has_button(config.nDefaultButton) ? config.nDefaultButton : buttons.front().nButtonID;
    return true;
}

int scale(UINT dpi, int value) noexcept {
    return MulDiv(value, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

void create_fonts(HWND dialog, TaskDialog& state, UINT dpi) noexcept {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
    state.body = CreateFontIndirectW(&metrics.lfMessageFont);
    auto heading = metrics.lfMessageFont;
    heading.lfWeight = FW_SEMIBOLD;
    heading.lfHeight = MulDiv(heading.lfHeight, 5, 4);
    state.heading = CreateFontIndirectW(&heading);
    if (state.body) SendMessageW(dialog, WM_SETFONT, reinterpret_cast<WPARAM>(state.body), FALSE);
}

HWND make_child(HWND dialog, HINSTANCE instance, PCWSTR kind, PCWSTR title, int id, DWORD styles, HFONT font) noexcept {
    const auto result = CreateWindowExW(0, kind, title, WS_CHILD | WS_VISIBLE | styles, 0, 0, 0, 0, dialog,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    if (result) SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    return result;
}

int text_height(HDC dc, HFONT font, PCWSTR text, int width) noexcept {
    const auto previous_font = SelectObject(dc, font);
    RECT bounds{0, 0, width, 0};
    const int height = DrawTextW(dc, text, -1, &bounds, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    if (previous_font) SelectObject(dc, previous_font);
    return height;
}

// A static control wraps at word boundaries. Split exceptionally long tokens so document names remain readable.
std::wstring wrap_long_words(HDC dc, HFONT font, PCWSTR text, int width) {
    const std::wstring_view input{text};
    // In the worst case each code unit is followed by CRLF. Allocate before selecting the font.
    std::wstring wrapped(input.size() * 3, L'\0');
    auto output = wrapped.begin();
    const auto previous_font = SelectObject(dc, font);
    constexpr std::wstring_view spaces = L" \t\r\n";
    for (std::size_t start = 0; start < input.size();) {
        if (spaces.find(input[start]) != spaces.npos) {
            *output++ = input[start++];
            continue;
        }
        const auto delimiter = input.find_first_of(spaces, start);
        const auto end = delimiter == input.npos ? input.size() : delimiter;
        while (start < end) {
            int fit{};
            SIZE extent{};
            const int units = static_cast<int>(end - start);
            if (!GetTextExtentExPointW(dc, input.data() + start, units, width - 1, &fit, nullptr, &extent)) fit = units;
            auto boundary = start + static_cast<std::size_t>(std::max(1, fit));
            if (boundary < end && IS_LOW_SURROGATE(input[boundary])) {
                boundary = boundary == start + 1 ? boundary + 1 : boundary - 1;
            }
            output = std::copy_n(input.data() + start, boundary - start, output);
            if (boundary < end) {
                *output++ = L'\r';
                *output++ = L'\n';
            }
            start = boundary;
        }
    }
    if (previous_font) SelectObject(dc, previous_font);
    wrapped.resize(static_cast<std::size_t>(output - wrapped.begin()));
    return wrapped;
}

bool contains_link(PCWSTR text, TASKDIALOG_FLAGS flags) noexcept {
    return (flags & TDF_ENABLE_HYPERLINKS) && std::wstring_view{text}.find(L"<a ") != std::wstring_view::npos;
}

constexpr int instruction_id = 0x7100;
constexpr int details_id = 0x7101;
constexpr int footer_id = 0x7102;

bool place_text(HWND dialog, const TaskDialog& state, HDC dc, int id, PCWSTR text, bool heading, int x, int& y,
    int width, int gutter) {
    if (!text || !*text) return true;
    const auto body_font = state.body ? state.body : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    const auto font = heading && state.heading ? state.heading : body_font;
    const auto link = contains_link(text, state.config.dwFlags);
    const DWORD style = link ? WS_TABSTOP | LWS_TRANSPARENT | LWS_NOPREFIX | LWS_USECUSTOMTEXT : SS_LEFT | SS_NOPREFIX;
    const auto wrapped = link ? std::wstring{} : wrap_long_words(dc, font, text, width);
    const auto label = link ? text : wrapped.c_str();
    const auto control = make_child(dialog, state.instance, link ? WC_LINK : WC_STATICW, label, id, style, font);
    if (!control) return false;
    const auto height = link ? static_cast<int>(SendMessageW(control, LM_GETIDEALHEIGHT, width, 0)) : text_height(dc, font, label, width);
    if (height <= 0) return false;
    if (!SetWindowPos(control, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER)) return false;
    y += height + gutter;
    return true;
}

HICON main_icon(const TASKDIALOGCONFIG& config, int size) noexcept {
    if (config.dwFlags & TDF_USE_HICON_MAIN) return config.hMainIcon;
    LPCWSTR image = config.pszMainIcon;
    if (image == TD_WARNING_ICON) image = IDI_WARNING;
    else if (image == TD_INFORMATION_ICON) image = IDI_INFORMATION;
    else if (image == TD_ERROR_ICON) image = IDI_ERROR;
    else if (image) return nullptr;
    return image ? static_cast<HICON>(LoadImageW(nullptr, image, IMAGE_ICON, size, size, LR_SHARED)) : nullptr;
}

bool place_icon(HWND dialog, HINSTANCE instance, HICON icon, int margin, int size) noexcept {
    if (!icon) return true;
    const auto control = make_child(dialog, instance, WC_STATICW, nullptr, -1, SS_ICON | SS_REALSIZECONTROL, nullptr);
    if (!control) return false;
    if (!SetWindowPos(control, nullptr, margin, margin, size, size, SWP_NOACTIVATE | SWP_NOZORDER)) return false;
    SendMessageW(control, STM_SETICON, reinterpret_cast<WPARAM>(icon), 0);
    return true;
}

bool place_buttons(HWND dialog, const TaskDialog& state, HDC dc, int client_width, int y, int margin, int gap,
    UINT dpi) noexcept {
    const auto font = state.body ? state.body : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    const auto previous_font = SelectObject(dc, font);
    std::array<int, maximum_buttons> widths{};
    int x = client_width - margin;
    for (UINT index = 0; index < state.count; ++index) {
        RECT measured{};
        DrawTextW(dc, state.buttons[index].pszButtonText, -1, &measured, DT_CALCRECT | DT_SINGLELINE);
        widths[index] = std::max(scale(dpi, 76), static_cast<int>(measured.right) + scale(dpi, 24));
        x -= widths[index] + (index == 0 ? 0 : gap);
    }
    if (previous_font) SelectObject(dc, previous_font);
    if (x < margin) return false;
    for (UINT index = 0; index < state.count; ++index) {
        const auto& button = state.buttons[index];
        const DWORD style = WS_TABSTOP | (button.nButtonID == state.default_button ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON);
        const auto control = make_child(dialog, state.instance, WC_BUTTONW, button.pszButtonText, button.nButtonID, style, font);
        if (!control || !SetWindowPos(control, nullptr, x, y, widths[index], scale(dpi, 28), SWP_NOACTIVATE | SWP_NOZORDER)) return false;
        x += widths[index] + gap;
    }
    return true;
}

bool center_dialog(HWND dialog, const RECT& work, const TASKDIALOGCONFIG& config, UINT dpi,
    int width, int height) noexcept {
    RECT bounds{0, 0, width, height};
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE));
    const auto exstyle = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE));
    if (!AdjustWindowRectExForDpi(&bounds, style, FALSE, exstyle, dpi)) return false;
    const LONG w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
    if (h > work.bottom - work.top || w > work.right - work.left) return false;
    RECT center = work;
    if (config.dwFlags & TDF_POSITION_RELATIVE_TO_WINDOW) GetWindowRect(config.hwndParent, &center);
    const auto x = std::clamp(center.left + (center.right - center.left - w) / 2, work.left, work.right - w);
    const auto y = std::clamp(center.top + (center.bottom - center.top - h) / 2, work.top, work.bottom - h);
    return SetWindowPos(dialog, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER) != FALSE;
}

bool create_dialog_controls(HWND dialog, TaskDialog& state, HDC dc) {
    MONITORINFO screen{};
    screen.cbSize = sizeof(screen);
    if (!GetMonitorInfoW(MonitorFromWindow(state.config.hwndParent, MONITOR_DEFAULTTONEAREST), &screen)) return false;
    const auto dpi = GetDpiForWindow(dialog);
    const int margin = scale(dpi, 20), gap = scale(dpi, 10), icon_size = scale(dpi, 32);
    const int width = std::min(scale(dpi, 468), static_cast<int>(screen.rcWork.right - screen.rcWork.left) - 2 * margin);
    const auto icon = main_icon(state.config, icon_size);
    const int left = margin + (icon ? icon_size + gap : 0), text_width = width - left - margin;
    if (text_width <= 0) return false;
    create_fonts(dialog, state, dpi);
    SetWindowTextW(dialog, state.config.pszWindowTitle ? state.config.pszWindowTitle : L"");
    if (!place_icon(dialog, state.instance, icon, margin, icon_size)) return false;
    int y = margin;
    if (!place_text(dialog, state, dc, instruction_id, state.config.pszMainInstruction, true, left, y, text_width, gap) ||
        !place_text(dialog, state, dc, details_id, state.config.pszContent, false, left, y, text_width, gap) ||
        !place_text(dialog, state, dc, footer_id, state.config.pszFooter, false, left, y, text_width, gap)) return false;
    if (icon) y = std::max(y, margin + icon_size + gap);
    y += gap;
    return place_buttons(dialog, state, dc, width, y, margin, gap, dpi) &&
        center_dialog(dialog, screen.rcWork, state.config, dpi, width, y + scale(dpi, 28) + margin);
}

void close_dialog(HWND dialog, TaskDialog& state, int id) noexcept {
    if (id == IDCANCEL ? !state.can_cancel() : !state.has_button(id)) return;
    if (state.notify(dialog, TDN_BUTTON_CLICKED, static_cast<WPARAM>(id)) != S_FALSE) EndDialog(dialog, id);
}

INT_PTR handle_link(HWND dialog, TaskDialog& state, NMHDR& event) noexcept {
    if (event.idFrom != instruction_id && event.idFrom != details_id && event.idFrom != footer_id) return FALSE;
    if (event.code == NM_CUSTOMTEXT) {
        auto& draw = reinterpret_cast<NMCUSTOMTEXT&>(event);
        const COLORREF color = window_is_dark(dialog) ? (draw.fLink ? dark_colors.accent : dark_colors.text)
            : GetSysColor(draw.fLink ? COLOR_HOTLIGHT : COLOR_WINDOWTEXT);
        SetTextColor(draw.hDC, color);
        SetBkMode(draw.hDC, TRANSPARENT);
        DrawTextW(draw.hDC, draw.lpString, draw.nCount, draw.lpRect, draw.uFormat);
        return TRUE;
    }
    if (event.code == NM_CLICK || event.code == NM_RETURN) {
        auto& link = reinterpret_cast<NMLINK&>(event);
        state.notify(dialog, TDN_HYPERLINK_CLICKED, 0, reinterpret_cast<LPARAM>(link.item.szUrl));
        return TRUE;
    }
    return FALSE;
}

void refresh_theme(HWND dialog, TaskDialog& state) noexcept {
    if (state.applying_theme) return;
    state.applying_theme = true;
    apply_window_theme(dialog, true);
    state.applying_theme = false;
}

INT_PTR initialize_dialog(HWND dialog, TaskDialog& state) noexcept {
    SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&state));
    const auto dc = GetDC(dialog);
    try {
        state.initialized = dc && create_dialog_controls(dialog, state, dc);
    } catch (...) {
        state.initialized = false;
    }
    if (dc) ReleaseDC(dialog, dc);
    if (!state.initialized) {
        EndDialog(dialog, -1);
        return TRUE;
    }
    refresh_theme(dialog, state);
    if (!state.can_cancel()) EnableMenuItem(GetSystemMenu(dialog, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    SetFocus(GetDlgItem(dialog, state.default_button));
    SendMessageW(dialog, DM_SETDEFID, static_cast<WPARAM>(state.default_button), 0);
    SendDlgItemMessageW(dialog, state.default_button, BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);
    state.notify(dialog, TDN_DIALOG_CONSTRUCTED);
    state.notify(dialog, TDN_CREATED);
    return FALSE;
}

INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_INITDIALOG) return initialize_dialog(dialog, *reinterpret_cast<TaskDialog*>(lparam));
    auto* state = reinterpret_cast<TaskDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state || !state->initialized) return FALSE;
    switch (message) {
    case WM_CLOSE:
        close_dialog(dialog, *state, IDCANCEL);
        return TRUE;
    case WM_COMMAND:
        if (HIWORD(wparam) != BN_CLICKED) return FALSE;
        close_dialog(dialog, *state, LOWORD(wparam));
        return TRUE;
    case TDM_CLICK_BUTTON:
        close_dialog(dialog, *state, static_cast<int>(wparam));
        return TRUE;
    case WM_NOTIFY:
        return lparam ? handle_link(dialog, *state, *reinterpret_cast<NMHDR*>(lparam)) : FALSE;
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
        refresh_theme(dialog, *state);
        return FALSE;
    case WM_DESTROY:
        state->notify(dialog, TDN_DESTROYED);
        return FALSE;
    default:
        return FALSE;
    }
}

} // namespace

HRESULT show_task_dialog(const TASKDIALOGCONFIG& config, int* button) noexcept {
    if (!supports_dark_dialog(config) || !window_is_dark(config.hwndParent) || high_contrast_enabled()) {
        return TaskDialogIndirect(&config, button, nullptr, nullptr);
    }
    const auto instance = config.hInstance ? config.hInstance : GetModuleHandleW(nullptr);
    TaskDialog state{config, instance};
    if (!state.read_buttons()) return TaskDialogIndirect(&config, button, nullptr, nullptr);

    alignas(DWORD) EmptyDialog layout{};
    layout.window.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | DS_MODALFRAME;
    layout.window.dwExtendedStyle = WS_EX_CONTROLPARENT;
    const auto result = DialogBoxIndirectParamW(instance, &layout.window, config.hwndParent, dialog_proc,
        reinterpret_cast<LPARAM>(&state));
    if (result == -1) return TaskDialogIndirect(&config, button, nullptr, nullptr);
    if (button) *button = static_cast<int>(result);
    return S_OK;
}

} // namespace easymarkdown::platform
