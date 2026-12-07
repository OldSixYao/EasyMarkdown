#include "app/workspace_toolbar.h"
#include "platform/localization.h"

#include <algorithm>
#include <cwchar>

namespace easymarkdown::app {
namespace {

enum ButtonIndex : std::size_t { outline, find, edit, split, synchronize, save, done };

struct ButtonDefinition {
    UINT_PTR id;
    const wchar_t* label;
    DWORD style;
    WindowCommand command;
};

constexpr std::array definitions{
    ButtonDefinition{workspace_outline_id, L"大纲", BS_CHECKBOX | BS_PUSHLIKE, WindowCommand::toggle_outline},
    ButtonDefinition{workspace_find_id, L"查找", BS_CHECKBOX | BS_PUSHLIKE, WindowCommand::find},
    ButtonDefinition{workspace_edit_id, L"编辑", BS_DEFPUSHBUTTON, WindowCommand::toggle_edit},
    ButtonDefinition{workspace_split_id, L"分栏", BS_CHECKBOX | BS_PUSHLIKE, WindowCommand::toggle_split},
    ButtonDefinition{workspace_sync_id, L"同步滚动", BS_CHECKBOX | BS_PUSHLIKE, WindowCommand::synchronize_split},
    ButtonDefinition{workspace_save_id, L"保存", BS_PUSHBUTTON, WindowCommand::save},
    ButtonDefinition{workspace_done_id, L"完成", BS_DEFPUSHBUTTON, WindowCommand::toggle_edit},
};

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

bool shown(HWND control) noexcept {
    return control && (GetWindowLongW(control, GWL_STYLE) & WS_VISIBLE) != 0;
}

bool show(HWND control, bool visible) noexcept {
    if (!control || visible == shown(control)) {
        return false;
    }
    ShowWindow(control, visible ? SW_SHOWNA : SW_HIDE);
    return true;
}

void set_enabled(HWND control, bool enabled) noexcept {
    if ((IsWindowEnabled(control) != FALSE) != enabled) {
        EnableWindow(control, enabled);
    }
}

void set_checked(HWND control, bool checked) noexcept {
    const auto value = checked ? BST_CHECKED : BST_UNCHECKED;
    if (SendMessageW(control, BM_GETCHECK, 0, 0) != value) {
        SendMessageW(control, BM_SETCHECK, value, 0);
    }
}

int text_width(HDC dc, const wchar_t* text, int padding) noexcept {
    SIZE size{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(std::wcslen(text)), &size);
    return size.cx + padding;
}

void place(HWND control, int x, int y, int width, int height) noexcept {
    SetWindowPos(control, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}

} // namespace

bool WorkspaceToolbar::create_controls(HWND parent, HINSTANCE instance, HFONT font) noexcept {
    parent_ = parent;
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        const auto& definition = definitions[index];
        buttons_[index] = CreateWindowExW(0, L"BUTTON", platform::tr(definition.label), WS_CHILD | WS_TABSTOP |
            definition.style, 0, 0, 0, 0, parent, reinterpret_cast<HMENU>(definition.id), instance, nullptr);
    }
    status_ = CreateWindowExW(0, L"STATIC", platform::tr(L"未保存"), WS_CHILD | SS_CENTERIMAGE, 0, 0, 0, 0,
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(workspace_status_id)), instance, nullptr);
    if (!status_ || std::ranges::find(buttons_, nullptr) != buttons_.end()) {
        for (const HWND button : buttons_) {
            if (button) {
                DestroyWindow(button);
            }
        }
        if (status_) {
            DestroyWindow(status_);
        }
        *this = {};
        return false;
    }
    set_font(font);
    return true;
}

bool WorkspaceToolbar::update(HWND parent, HINSTANCE instance, WorkspaceToolbarState state, HFONT font) noexcept {
    if (!parent_ && (!state.document || !create_controls(parent, instance, font))) {
        return false;
    }
    const std::array visibility{
        state.document && state.markdown, state.document, state.document && !state.editing,
        state.document && state.editing, state.document && state.split, state.document && state.editing,
        state.document && state.editing,
    };
    bool changed = show(status_, state.document && state.modified);
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        changed |= show(buttons_[index], visibility[index]);
    }
    set_enabled(buttons_[outline], state.outline_available);
    set_enabled(buttons_[synchronize], state.split_available);
    set_enabled(buttons_[save], state.modified);
    set_checked(buttons_[outline], state.outline_visible);
    set_checked(buttons_[find], state.find_visible);
    set_checked(buttons_[split], state.split);
    set_checked(buttons_[synchronize], state.split && state.synchronize);
    return changed;
}

void WorkspaceToolbar::set_font(HFONT font) const noexcept {
    for (const HWND button : buttons_) {
        if (button) {
            SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
    }
    if (status_) {
        SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
}

WorkspaceToolbar::FocusControls WorkspaceToolbar::focus_controls() const noexcept {
    auto controls = buttons_;
    for (auto& control : controls) {
        if (!shown(control)) {
            control = nullptr;
        }
    }
    return controls;
}

bool WorkspaceToolbar::is_status(HWND window) const noexcept {
    return status_ && status_ == window;
}

std::optional<WindowCommand> WorkspaceToolbar::command(HWND control, unsigned id) const noexcept {
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        if (definitions[index].id == id && control == buttons_[index] && shown(control) && IsWindowEnabled(control)) {
            return definitions[index].command;
        }
    }
    return std::nullopt;
}

int WorkspaceToolbar::layout(RECT client, int top, UINT dpi) const noexcept {
    if (!shown(buttons_[find])) {
        return top;
    }
    const int inset = scale(9, dpi);
    const int gap = scale(6, dpi);
    const int row_height = scale(27, dpi);
    const int available = std::max(0, static_cast<int>(client.right - client.left) - 2 * inset);
    const HDC dc = GetDC(parent_);
    if (!dc) {
        return top;
    }
    const auto font = reinterpret_cast<HFONT>(SendMessageW(buttons_[find], WM_GETFONT, 0, 0));
    const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    std::array<int, definitions.size()> widths{};
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        if (shown(buttons_[index])) {
            widths[index] = std::max(scale(58, dpi), text_width(dc, platform::tr(definitions[index].label), scale(19, dpi)));
        }
    }
    const int status_width = shown(status_) ? text_width(dc, platform::tr(L"未保存"), scale(7, dpi)) : 0;
    if (old) {
        SelectObject(dc, old);
    }
    ReleaseDC(parent_, dc);

    const int end = static_cast<int>(client.right) - inset;
    int y = top + inset;
    int x = static_cast<int>(client.left) + inset;
    for (std::size_t index = 0; index < widths.size(); ++index) {
        const int width = widths[index];
        if (!width) {
            continue;
        }
        if (x + width > end && x > static_cast<int>(client.left) + inset) {
            x = static_cast<int>(client.left) + inset;
            y += row_height + gap;
        }
        place(buttons_[index], x, y, std::min(width, available), row_height);
        x += width + gap;
    }
    if (status_width) {
        if (x + status_width > end) {
            y += row_height + gap;
        }
        place(status_, std::max(static_cast<int>(client.left) + inset, end - status_width), y,
            std::min(status_width, available), row_height);
    }
    return y + row_height + inset;
}

} // namespace easymarkdown::app
