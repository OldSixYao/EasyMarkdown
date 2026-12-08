#include "app/workspace_toolbar.h"
#include "platform/localization.h"
#include "platform/window_theme.h"

#include <algorithm>
#include <cwchar>
#include <span>

namespace easymarkdown::app {
namespace {

using platform::WorkspaceButton;
using platform::WorkspaceIcon;
using platform::workspace_scale;

enum ButtonIndex : std::size_t { outline, reading, source, source_edit, split, synchronize, find, edit, save, done };

struct ButtonDefinition {
    UINT_PTR id;
    const wchar_t* label;
    DWORD style;
    WindowCommand command;
    platform::WorkspaceButtonStyle appearance;
    const wchar_t* tooltip;
};

constexpr DWORD selectable = BS_CHECKBOX | BS_PUSHLIKE;
constexpr std::array definitions{
    ButtonDefinition{workspace_outline_id, L"大纲", selectable, WindowCommand::toggle_outline,
        {WorkspaceButton::quiet, WorkspaceIcon::sidebar}, L"文档大纲\tCtrl+Shift+O"},
    ButtonDefinition{workspace_reading_id, L"阅读", selectable, WindowCommand::workspace_reading,
        {WorkspaceButton::segment_first}, L"阅读"},
    ButtonDefinition{workspace_source_id, L"原文", selectable, WindowCommand::source,
        {WorkspaceButton::segment_last}, L"原文"},
    ButtonDefinition{workspace_source_edit_id, L"源码", selectable, WindowCommand::workspace_edit_source,
        {WorkspaceButton::segment_first}, L"源码"},
    ButtonDefinition{workspace_split_id, L"分栏", selectable, WindowCommand::workspace_edit_split,
        {WorkspaceButton::segment_last}, L"分栏预览\tCtrl+Shift+E"},
    ButtonDefinition{workspace_sync_id, L"同步滚动", selectable, WindowCommand::synchronize_split,
        {WorkspaceButton::quiet, WorkspaceIcon::link}, L"同步滚动"},
    ButtonDefinition{workspace_find_id, L"查找", selectable, WindowCommand::find,
        {WorkspaceButton::quiet, WorkspaceIcon::find}, L"查找（Ctrl+F）"},
    ButtonDefinition{workspace_edit_id, L"编辑", BS_PUSHBUTTON, WindowCommand::toggle_edit,
        {WorkspaceButton::secondary, WorkspaceIcon::edit}, L"编辑（Ctrl+E）"},
    ButtonDefinition{workspace_save_id, L"保存", BS_PUSHBUTTON, WindowCommand::save,
        {WorkspaceButton::secondary}, L"保存（Ctrl+S）"},
    ButtonDefinition{workspace_done_id, L"完成", BS_DEFPUSHBUTTON, WindowCommand::toggle_edit,
        {WorkspaceButton::primary}, L"完成（Ctrl+E）"},
};

constexpr std::array views{reading, source, source_edit, split, synchronize};
constexpr std::array actions{find, edit, save, done};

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
    status_ = CreateWindowExW(0, L"STATIC", platform::tr(L"未保存"), WS_CHILD | SS_OWNERDRAW, 0, 0, 0, 0,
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
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        platform::add_workspace_tooltip(tooltip_, buttons_[index], platform::tr(definitions[index].tooltip));
    }
    set_font(font);
    return true;
}

bool WorkspaceToolbar::update(HWND parent, HINSTANCE instance, WorkspaceToolbarState state, HFONT font) noexcept {
    if (!parent_ && (!state.document || !create_controls(parent, instance, font))) {
        return false;
    }
    const bool reading_modes = state.document && state.markdown && !state.editing;
    const std::array visibility{
        state.document && state.markdown, reading_modes, reading_modes, state.document && state.editing,
        state.document && state.editing, state.document && state.split, state.document, state.document && !state.editing,
        state.document && state.editing, state.document && state.editing,
    };
    bool changed = show(status_, state.document && state.modified);
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        changed |= show(buttons_[index], visibility[index]);
    }
    set_enabled(buttons_[outline], state.outline_available);
    set_enabled(buttons_[synchronize], state.split_available);
    set_enabled(buttons_[save], state.modified);
    set_checked(buttons_[outline], state.outline_visible);
    set_checked(buttons_[reading], reading_modes && !state.source);
    set_checked(buttons_[source], reading_modes && state.source);
    set_checked(buttons_[source_edit], state.editing && !state.split);
    set_checked(buttons_[find], state.find_visible);
    set_checked(buttons_[split], state.split);
    set_checked(buttons_[synchronize], state.split && state.synchronize);
    return changed;
}

void WorkspaceToolbar::refresh_theme() const noexcept {
    platform::set_tooltip_theme(tooltip_, platform::window_is_dark(parent_));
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

std::optional<LRESULT> WorkspaceToolbar::draw_button(const NMHDR& notice) const noexcept {
    const auto button = std::ranges::find(buttons_, notice.hwndFrom);
    if (button == buttons_.end()) return std::nullopt;
    return platform::draw_workspace_button(notice, definitions[button - buttons_.begin()].appearance,
        platform::workspace_colors(parent_));
}

void WorkspaceToolbar::draw_status(const DRAWITEMSTRUCT& item) const noexcept {
    const auto colors = platform::workspace_colors(parent_);
    const auto dpi = GetDpiForWindow(parent_);
    const int saved = SaveDC(item.hDC);
    if (!saved) return;
    platform::fill_theme_rect(item.hDC, item.rcItem, colors.toolbar);
    RECT badge = item.rcItem;
    InflateRect(&badge, 0, -workspace_scale(7, dpi));
    platform::round_workspace_rect(item.hDC, badge, workspace_scale(6, dpi), colors.warning, colors.warning);
    const LONG x = badge.left + workspace_scale(11, dpi), y = (badge.top + badge.bottom) / 2;
    const int dot = workspace_scale(3, dpi);
    platform::round_workspace_rect(item.hDC, {x - dot, y - dot, x + dot, y + dot}, dot, colors.on_warning, colors.on_warning);
    if (const auto font = SendMessageW(status_, WM_GETFONT, 0, 0)) SelectObject(item.hDC, reinterpret_cast<HFONT>(font));
    SetTextColor(item.hDC, colors.on_warning);
    SetBkMode(item.hDC, TRANSPARENT);
    badge.left = x + workspace_scale(8, dpi);
    badge.right -= workspace_scale(8, dpi);
    DrawTextW(item.hDC, platform::tr(L"未保存"), -1, &badge, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(item.hDC, saved);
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
    const int inset = workspace_scale(14, dpi), gap = workspace_scale(5, dpi);
    const int row_height = workspace_scale(40, dpi), vertical_margin = workspace_scale(5, dpi);
    const HDC dc = GetDC(parent_);
    if (!dc) {
        return top;
    }
    const auto font = reinterpret_cast<HFONT>(SendMessageW(buttons_[find], WM_GETFONT, 0, 0));
    const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    std::array<int, definitions.size()> widths{};
    for (std::size_t index = 0; index < buttons_.size(); ++index) {
        if (!shown(buttons_[index])) continue;
        const auto& button = definitions[index];
        const auto padding = workspace_scale(index == edit ? 44 : 20, dpi);
        const int width = std::max(workspace_scale(46, dpi), text_width(dc, platform::tr(button.label), padding));
        widths[index] = button.appearance.kind == WorkspaceButton::quiet ?
            (platform::high_contrast_enabled() ? width : row_height) : width;
    }
    widths[reading] = widths[source] = std::max(widths[reading], widths[source]);
    widths[source_edit] = widths[split] = std::max(widths[source_edit], widths[split]);
    const int status_width = shown(status_) ? text_width(dc, platform::tr(L"未保存"), workspace_scale(30, dpi)) : 0;
    if (old) {
        SelectObject(dc, old);
    }
    ReleaseDC(parent_, dc);

    std::array<int, definitions.size()> offsets{};
    const auto group_width = [&](std::span<const ButtonIndex> order) {
        int width = 0;
        for (const auto index : order) {
            if (!widths[index]) continue;
            if (width && index != source && index != split) width += gap;
            offsets[index] = width;
            width += widths[index];
        }
        return width;
    };
    const int left = static_cast<int>(client.left) + inset;
    const int right = static_cast<int>(client.right) - inset;
    const int badge_x = left + widths[outline] + (widths[outline] && status_width ? gap : 0);
    const int action_x = right - group_width(actions);
    const int view_width = group_width(views);
    const int ideal_view_x = (left + right - view_width + widths[synchronize]) / 2;
    const int minimum_x = badge_x + status_width + gap;
    const int maximum_x = action_x - gap - view_width;
    const bool separate_views = view_width > 0 && maximum_x < minimum_x;
    const int view_x = separate_views ? (left + right - view_width) / 2 : std::clamp(ideal_view_x, minimum_x, std::max(minimum_x, maximum_x));
    const int y = top + vertical_margin;
    const int view_y = separate_views ? y + row_height : y;
    if (widths[outline]) place(buttons_[outline], left, y, widths[outline], row_height);
    if (status_width) place(status_, badge_x, y, status_width, row_height);
    for (const auto index : views) {
        if (widths[index]) place(buttons_[index], view_x + offsets[index], view_y, widths[index], row_height);
    }
    for (const auto index : actions) {
        if (widths[index]) place(buttons_[index], action_x + offsets[index], y, widths[index], row_height);
    }
    return view_y + row_height + vertical_margin;
}

} // namespace easymarkdown::app
