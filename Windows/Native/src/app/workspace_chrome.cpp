#include "app/main_window.h"
#include "app/application.h"
#include "app/editing_toolbar.h"
#include "platform/localization.h"
#include "platform/window_theme.h"
#include "platform/workspace_appearance.h"

#include <algorithm>

namespace easymarkdown::app {
namespace {

using platform::WorkspaceButton;
using platform::WorkspaceButtonStyle;
using platform::WorkspaceColors;
using platform::WorkspaceIcon;
using platform::fill_theme_rect;
using platform::tr;
using platform::workspace_scale;

void draw_field(HDC dc, RECT frame, UINT dpi, const WorkspaceColors& colors, bool focused, bool search) noexcept {
    if (IsRectEmpty(&frame)) return;
    const int radius = colors.high_contrast ? 0 : workspace_scale(7, dpi);
    platform::round_workspace_rect(dc, frame, radius, colors.paper, focused ? colors.accent : colors.border);
    if (search) {
        frame.right = frame.left + workspace_scale(32, dpi);
        platform::draw_workspace_icon(dc, frame, WorkspaceIcon::find, colors.muted, dpi);
    }
}

} // namespace

void MainWindow::paint_workspace(HDC dc) const noexcept {
    RECT client{};
    GetClientRect(window_, &client);
    const auto colors = platform::workspace_colors(window_);
    fill_theme_rect(dc, client, colors.toolbar);
    if (!session_) {
        const auto icon = reinterpret_cast<HICON>(GetClassLongPtrW(window_, GCLP_HICON));
        if (icon && !IsRectEmpty(&welcome_icon_)) DrawIconEx(dc, welcome_icon_.left, welcome_icon_.top, icon,
            welcome_icon_.right - welcome_icon_.left, welcome_icon_.bottom - welcome_icon_.top, 0, nullptr, DI_NORMAL);
        return;
    }
    fill_theme_rect(dc, {client.left, panes_top_, client.right, client.bottom}, colors.paper);
    fill_theme_rect(dc, sidebar_bounds_, colors.sidebar);
    for (const int bottom : {toolbar_bottom_, panes_top_}) {
        if (bottom > 0) fill_theme_rect(dc, {client.left, bottom - 1, client.right, bottom}, colors.border);
    }
    const auto dpi = GetDpiForWindow(window_);
    const auto focus = GetFocus();
    draw_field(dc, find_frame_, dpi, colors, focus == find_input_, true);
    draw_field(dc, replace_frame_, dpi, colors, focus == replace_input_, false);
}

HBRUSH MainWindow::color_workspace_control(UINT message, HDC dc, HWND control) const noexcept {
    if (!control) return nullptr;
    const auto colors = platform::workspace_colors(window_);
    const auto brush = [&](COLORREF background, COLORREF text) {
        return platform::workspace_control_colors(dc, background, text);
    };
    if (message == WM_CTLCOLORLISTBOX && control == outline_) return brush(colors.sidebar, colors.text);
    if (control == find_input_ || control == replace_input_) return brush(colors.paper, colors.text);
    if (message != WM_CTLCOLORSTATIC) return nullptr;
    if (control == outline_label_) return brush(colors.sidebar, colors.muted);
    if (control == preview_notice_) return brush(colors.paper, colors.muted);
    if (control == change_notice_) return brush(colors.toolbar, colors.on_warning);
    if (control == find_count_ || control == welcome_hint_ || control == welcome_recent_label_) {
        return brush(colors.toolbar, colors.muted);
    }
    if (control == welcome_title_) return brush(colors.toolbar, colors.text);
    return nullptr;
}

std::optional<LRESULT> MainWindow::draw_workspace_button(const NMHDR& notice) const noexcept {
    if (notice.code != NM_CUSTOMDRAW) return std::nullopt;
    if (const auto toolbar = workspace_toolbar_.draw_button(notice)) return toolbar;
    const auto paint = [&](WorkspaceButtonStyle style) {
        return platform::draw_workspace_button(notice, style, platform::workspace_colors(window_));
    };
    const auto control = notice.hwndFrom;
    if (control == open_button_) return paint({WorkspaceButton::primary});
    if (control == find_previous_) return paint({WorkspaceButton::quiet, WorkspaceIcon::previous});
    if (control == find_next_) return paint({WorkspaceButton::quiet, WorkspaceIcon::next});
    if (control == find_close_) return paint({WorkspaceButton::quiet, WorkspaceIcon::close});
    if (control == find_replace_ || control == replace_one_ || control == replace_all_ || control == reload_button_ ||
        control == external_version_button_ || control == external_save_as_button_) return paint({WorkspaceButton::secondary});
    if (std::ranges::find(welcome_recent_buttons_, control) != welcome_recent_buttons_.end()) {
        return paint({WorkspaceButton::recent, WorkspaceIcon::file});
    }
    return std::nullopt;
}

void MainWindow::draw_outline_item(const DRAWITEMSTRUCT& item) const noexcept {
    const auto colors = platform::workspace_colors(window_);
    fill_theme_rect(item.hDC, item.rcItem, colors.sidebar);
    if (item.itemID >= headings_.size()) return;
    const int saved = SaveDC(item.hDC);
    if (!saved) return;
    const auto dpi = GetDpiForWindow(window_);
    const auto scale = [dpi](int size) { return workspace_scale(size, dpi); };
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    RECT row = item.rcItem;
    InflateRect(&row, -scale(8), -scale(2));
    if (selected) {
        platform::round_workspace_rect(item.hDC, row, colors.high_contrast ? 0 : scale(6), colors.selected, colors.selected);
        if (!colors.high_contrast) {
            const LONG middle = (row.top + row.bottom) / 2;
            const RECT marker{row.left + scale(5), middle - scale(7), row.left + scale(7), middle + scale(7)};
            platform::round_workspace_rect(item.hDC, marker, scale(1), colors.accent, colors.accent);
        }
    }
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(item.hDC, &row);
    const auto& title = headings_[item.itemID].title;
    const auto font = selected && label_font_ ? label_font_ : font_;
    if (font) SelectObject(item.hDC, font);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, selected ? colors.selected_text : colors.text);
    row.left += scale(12 + static_cast<int>(item.itemData) * 9);
    row.right -= scale(6);
    DrawTextW(item.hDC, title.data(), static_cast<int>(title.size()), &row,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(item.hDC, saved);
}

void MainWindow::update_font() noexcept {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    const auto dpi = GetDpiForWindow(window_);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) {
        return;
    }
    const HFONT next_font = CreateFontIndirectW(&metrics.lfMessageFont);
    if (!next_font) {
        return;
    }
    for (const HWND control : {open_button_, change_notice_, reload_button_, external_version_button_, external_save_as_button_,
            outline_, preview_notice_, welcome_hint_, find_input_, find_previous_,
            find_next_, find_count_, find_close_, find_replace_, replace_input_, replace_one_, replace_all_}) {
        if (control) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(next_font), TRUE);
        }
    }
    status_.set_font(next_font);
    workspace_toolbar_.set_font(next_font);
    if (outline_) SendMessageW(outline_, LB_SETITEMHEIGHT, 0, workspace_scale(34, dpi));
    for (const HWND button : welcome_recent_buttons_) if (button) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(next_font), TRUE);
    metrics.lfMessageFont.lfWeight = FW_SEMIBOLD;
    if (const auto label = CreateFontIndirectW(&metrics.lfMessageFont)) {
        for (const HWND control : {outline_label_, welcome_recent_label_}) {
            if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(label), TRUE);
        }
        if (label_font_) DeleteObject(label_font_);
        label_font_ = label;
    }
    metrics.lfMessageFont.lfHeight = -workspace_scale(27, dpi);
    if (const auto title = CreateFontIndirectW(&metrics.lfMessageFont)) {
        if (welcome_title_) SendMessageW(welcome_title_, WM_SETFONT, reinterpret_cast<WPARAM>(title), TRUE);
        if (welcome_font_) DeleteObject(welcome_font_);
        welcome_font_ = title;
    }
    if (font_) {
        DeleteObject(font_);
    }
    font_ = next_font;
}

void MainWindow::layout() noexcept {
    cancel_divider_drag();
    RECT client{};
    GetClientRect(window_, &client);
    const UINT dpi = GetDpiForWindow(window_);
    static_cast<void>(refresh_workspace_toolbar());
    sync_preview_notice();
    find_frame_ = replace_frame_ = sidebar_bounds_ = {};
    toolbar_bottom_ = panes_top_ = 0;
    if (!session_) {
        layout_welcome(client, dpi);
        InvalidateRect(window_, nullptr, FALSE);
        return;
    }
    for (const HWND label : {welcome_title_, welcome_hint_, welcome_recent_label_}) {
        if (label && (GetWindowLongW(label, GWL_STYLE) & WS_VISIBLE)) ShowWindow(label, SW_HIDE);
    }
    for (const HWND button : welcome_recent_buttons_) if (button) ShowWindow(button, SW_HIDE);
    const int status_height = status_.layout(client, dpi);
    client.bottom = std::max<LONG>(0, client.bottom - status_height);
    toolbar_bottom_ = workspace_toolbar_.layout(client, 0, dpi);
    int top = tab_attached_ ? application_.tabs().layout(window_, client, toolbar_bottom_, dpi) : toolbar_bottom_;
    if (session_->disk_state != DiskState::current && change_notice_) {
        const int inset = workspace_scale(10, dpi);
        const int button_width = workspace_scale(application_.language() == platform::AppLanguage::english ? 124 : 104, dpi);
        const int button_height = workspace_scale(27, dpi);
        const bool changed = session_->disk_state == DiskState::changed;
        const int available = static_cast<int>(client.right);
        const int buttons_width = changed ? 3 * button_width + 2 * inset : button_width;
        const bool stacked = available < buttons_width + workspace_scale(180, dpi);
        const int notice_height = workspace_scale(stacked ? 28 : 42, dpi);
        const int total_height = stacked ? notice_height + button_height + inset : notice_height;
        const int button_y = top + (stacked ? notice_height : (notice_height - button_height) / 2);
        int button_x = std::max(inset, available - buttons_width - inset);
        MoveWindow(change_notice_, inset, top,
            std::max(0, (stacked ? available : button_x) - 2 * inset), notice_height, TRUE);
        if (changed) {
            MoveWindow(external_version_button_, button_x, button_y, button_width, button_height, TRUE);
            button_x += button_width + inset;
            MoveWindow(reload_button_, button_x, button_y, button_width, button_height, TRUE);
            button_x += button_width + inset;
        }
        MoveWindow(external_save_as_button_, button_x, button_y, button_width, button_height, TRUE);
        top += total_height;
    }
    top += layout_editing_toolbar(editing_toolbar_, client, top, dpi);
    top = layout_find(client, top, dpi);
    panes_top_ = top;
    layout_panes(client, top, dpi);
    InvalidateRect(window_, nullptr, FALSE);
}

void MainWindow::set_disk_state(DiskState state) noexcept {
    if (!session_ || (session_->disk_state == state && (state == DiskState::current || change_notice_))) {
        return;
    }
    session_->disk_state = state;
    if (state != DiskState::current) {
        if (!change_notice_) {
            change_notice_ = add_control(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, change_notice_id);
        }
        if (!reload_button_) {
            reload_button_ = add_control(L"BUTTON", tr(L"重新加载"), BS_PUSHBUTTON | WS_TABSTOP,
                reload_button_id);
        }
        if (!external_version_button_) {
            external_version_button_ = add_control(L"BUTTON", tr(L"查看外部版本"), BS_PUSHBUTTON | WS_TABSTOP,
                external_version_id);
        }
        if (!external_save_as_button_) {
            external_save_as_button_ = add_control(L"BUTTON", tr(L"另存为"), BS_PUSHBUTTON | WS_TABSTOP, external_save_as_id);
        }
        for (const HWND control : {change_notice_, reload_button_, external_version_button_, external_save_as_button_}) {
            if (control && font_) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            }
        }
        PCWSTR message = L"文件在磁盘上已更改。";
        if (state == DiskState::missing) {
            message = L"文件已被移动或删除。";
        } else if (state == DiskState::unavailable) {
            message = L"暂时无法检查磁盘文件。";
        }
        SetWindowTextW(change_notice_, tr(message));
        EnableWindow(reload_button_, state == DiskState::changed);
    }
    layout();
    if (change_notice_) {
        ShowWindow(change_notice_, state == DiskState::current ? SW_HIDE : SW_SHOWNA);
    }
    for (const HWND control : {reload_button_, external_version_button_}) {
        if (control) {
            ShowWindow(control, state == DiskState::changed ? SW_SHOWNA : SW_HIDE);
        }
    }
    if (external_save_as_button_) {
        ShowWindow(external_save_as_button_, state == DiskState::current ? SW_HIDE : SW_SHOWNA);
    }
    update_menu();
}

} // namespace easymarkdown::app
