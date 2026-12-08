#include "app/main_window.h"
#include "app/application.h"
#include "editor/workspace_edit.h"
#include "platform/dialogs.h"
#include "platform/localization.h"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace easymarkdown::app {
namespace {

constexpr std::size_t max_counted_source_matches = 10'000;
constexpr std::size_t max_query_units = 256;
constexpr std::size_t max_replacement_units = 2'048;
constexpr UINT search_delay_ms = 120;

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

std::string to_utf8(std::wstring_view value) {
    const auto units = static_cast<int>(value.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), units, nullptr, 0, nullptr, nullptr);
    if (bytes == 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), units, result.data(), bytes,
            nullptr, nullptr) == 0) {
        return {};
    }
    return result;
}

std::wstring input_text(HWND field) {
    std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(field)) + 1, L'\0');
    text.resize(static_cast<std::size_t>(GetWindowTextW(field, text.data(), static_cast<int>(text.size()))));
    return text;
}

} // namespace

HWND MainWindow::create_search_field(UINT_PTR id, PCWSTR label, std::size_t limit) noexcept {
    // MSAA uses the preceding static as the name of the Edit control.
    const auto buddy = add_control(L"STATIC", label, SS_LEFT | SS_NOPREFIX, 0);
    const auto field = add_control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, id);
    if (!field) {
        if (buddy) DestroyWindow(buddy);
        return nullptr;
    }
    if (buddy) SetWindowPos(field, buddy, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(field, EM_SETLIMITTEXT, limit, 0);
    SendMessageW(field, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(label));
    return field;
}

bool MainWindow::create_find_controls() noexcept {
    if (!find_input_) {
        find_input_ = create_search_field(find_input_id, platform::tr(L"在文档中查找"), max_query_units);
        attach_edit_field(find_input_);
    }
    if (!find_previous_) {
        find_previous_ = add_control(L"BUTTON", platform::tr(L"上一个"), WS_TABSTOP | BS_PUSHBUTTON, find_previous_id);
        platform::add_workspace_tooltip(workspace_tooltip_, find_previous_, platform::tr(L"上一个\tShift+F3"));
    }
    if (!find_next_) {
        find_next_ = add_control(L"BUTTON", platform::tr(L"下一个"), WS_TABSTOP | BS_PUSHBUTTON, find_next_id);
        platform::add_workspace_tooltip(workspace_tooltip_, find_next_, platform::tr(L"下一个\tF3"));
    }
    if (!find_count_) {
        find_count_ = add_control(L"STATIC", L"", SS_CENTER | SS_CENTERIMAGE, find_count_id);
    }
    if (!find_close_) {
        find_close_ = add_control(L"BUTTON", platform::tr(L"关闭查找"), WS_TABSTOP | BS_PUSHBUTTON, find_close_id);
        platform::add_workspace_tooltip(workspace_tooltip_, find_close_, platform::tr(L"关闭查找（Esc）"));
    }
    if (!find_replace_) {
        find_replace_ = add_control(L"BUTTON", platform::tr(L"替换"), WS_TABSTOP | BS_PUSHBUTTON, find_replace_id);
    }
    for (const HWND item : {find_input_, find_previous_, find_next_, find_count_, find_close_, find_replace_}) {
        if (item && font_) {
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        }
    }
    return find_input_ && find_previous_ && find_next_ && find_count_ && find_close_ && find_replace_;
}

bool MainWindow::create_replace_controls() noexcept {
    if (!replace_input_) {
        replace_input_ = create_search_field(replace_input_id, platform::tr(L"替换为"), max_replacement_units);
        attach_edit_field(replace_input_);
    }
    if (!replace_one_) {
        replace_one_ = add_control(L"BUTTON", platform::tr(L"替换"), WS_TABSTOP | BS_PUSHBUTTON, replace_one_id);
    }
    if (!replace_all_) {
        replace_all_ = add_control(L"BUTTON", platform::tr(L"全部替换"), WS_TABSTOP | BS_PUSHBUTTON, replace_all_id);
    }
    for (const HWND item : {replace_input_, replace_one_, replace_all_}) {
        if (item && font_) {
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        }
    }
    return replace_input_ && replace_one_ && replace_all_;
}

void MainWindow::show_find() {
    if (!session_) {
        return;
    }
    if (!create_find_controls()) {
        return;
    }
    find_visible_ = true;
    update_find_visibility();
    layout();
    update_search(SearchMove::keep_position);
    SetFocus(find_input_);
    SendMessageW(find_input_, EM_SETSEL, 0, -1);
}

void MainWindow::show_replace() {
    if (!session_) {
        return;
    }
    if (!is_editable(session_->mode)) {
        toggle_edit();
    }
    if (!editor_ || !is_editable(session_->mode) || !create_replace_controls()) {
        return;
    }
    replace_visible_ = true;
    show_find();
    update_search(SearchMove::first);
    if (GetWindowTextLengthW(find_input_) > 0) {
        SetFocus(replace_input_);
        SendMessageW(replace_input_, EM_SETSEL, 0, -1);
    }
}

void MainWindow::apply_replacement(bool all) {
    if (!replace_visible_ || !editor_ || editor_->read_only()) {
        return;
    }
    const auto query = to_utf8(input_text(find_input_));
    const auto replacement_units = input_text(replace_input_);
    const auto replacement = to_utf8(replacement_units);
    if (query.empty() || (replacement.empty() && !replacement_units.empty())) {
        return;
    }
    if (all) {
        const auto result = editor::replace_all(editor_->handle(), query, replacement);
        if (!result) {
            const auto message = platform::tr(result.error().message);
            platform::show_error(window_, platform::tr(L"替换失败"), message.data());
            return;
        }
        update_search(SearchMove::keep_position);
        const auto message = platform::tr_format(L"已替换 {0} 处", {std::to_wstring(*result)});
        SetWindowTextW(find_count_, message.c_str());
        return;
    }
    const bool replaced = editor::replace_selected(editor_->handle(), query, replacement);
    update_search(SearchMove::keep_position);
    const auto position = editor_->position();
    const auto from = std::max(position.anchor, position.caret);
    auto next = editor_->find(query, from, editor_->length());
    if (!next) {
        next = editor_->find(query, 0, from);
    }
    if (next) {
        editor_->reveal_match(*next);
        const auto found = std::ranges::find(search_.source, next->start, &editor::TextMatch::start);
        if (found != search_.source.end()) {
            search_.current = static_cast<std::size_t>(std::distance(search_.source.begin(), found));
        }
    }
    update_find_count();
    if (replaced && !next) {
        const auto message = platform::tr_format(L"已替换 {0} 处", {L"1"});
        SetWindowTextW(find_count_, message.c_str());
    }
}

void MainWindow::hide_find(bool restore_focus) {
    if (!find_visible_) {
        return;
    }
    find_visible_ = false;
    replace_visible_ = false;
    KillTimer(window_, find_timer);
    SetWindowTextW(find_input_, L"");
    if (replace_input_) {
        SetWindowTextW(replace_input_, L"");
    }
    search_ = {};
    if (reader_ && restore_focus) {
        reader_->show_matches({});
    }
    update_find_visibility();
    if (restore_focus) {
        layout();
        SetFocus(document_view());
    }
}

void MainWindow::update_find_visibility() const noexcept {
    for (const HWND item : {find_input_, find_previous_, find_next_, find_count_, find_close_, find_replace_}) {
        if (item) {
            ShowWindow(item, find_visible_ ? SW_SHOWNA : SW_HIDE);
        }
    }
    const bool show_replace_row = find_visible_ && replace_visible_ && editor_ && !editor_->read_only();
    for (const HWND item : {replace_input_, replace_one_, replace_all_}) {
        if (item) {
            ShowWindow(item, show_replace_row ? SW_SHOWNA : SW_HIDE);
        }
    }
}

void MainWindow::schedule_find(SearchMove move) noexcept {
    search_.stale = true;
    if (find_visible_) {
        pending_find_move_ = move;
        SetTimer(window_, find_timer, search_delay_ms, nullptr);
    }
}

void MainWindow::update_search(SearchMove move) {
    if (!find_visible_) {
        return;
    }
    KillTimer(window_, find_timer);
    std::array<wchar_t, max_query_units + 1> query{};
    const auto length = GetWindowTextW(find_input_, query.data(), static_cast<int>(query.size()));
    if (search_.stale) {
        collect_matches(std::wstring_view(query.data(), static_cast<std::size_t>(length)));
    }
    reveal_match(move);
    update_find_count();
}

void MainWindow::collect_matches(std::wstring_view query) {
    search_ = {};
    search_.stale = false;
    if (reader_ && !editor_) {
        auto matches = document::find_matches(reader_->model(), query, reader_->mode());
        search_.rendered_count = matches.size();
        reader_->show_matches(std::move(matches));
        return;
    }
    search_.source_query = to_utf8(query);
    const auto length = editor_->length();
    for (std::intptr_t from = 0; from < length;) {
        const auto match = editor_->find(search_.source_query, from, length);
        if (!match || match->end <= from) {
            break;
        }
        if (search_.source.size() == max_counted_source_matches) {
            search_.source_truncated = true;
            break;
        }
        search_.source.push_back(*match);
        from = match->end;
    }
}

void MainWindow::reveal_match(SearchMove move) {
    const auto count = !editor_ ? search_.rendered_count : search_.source.size();
    if (count && move != SearchMove::keep_position) {
        const auto current = search_.current;
        if (move == SearchMove::first) {
            search_.current = 0;
        } else if (move == SearchMove::next) {
            search_.current = current >= count - 1 ? 0 : current + 1;
        } else {
            search_.current = current == 0 || current >= count ? count - 1 : current - 1;
        }
    }
    if (!count || move == SearchMove::keep_position) {
        return;
    }
    if (!editor_) {
        reader_->select_match(search_.current);
    } else if (search_.source_truncated && move != SearchMove::first) {
        reveal_uncounted_source_match(move);
    } else {
        editor_->reveal_match(search_.source[search_.current]);
    }
}

void MainWindow::reveal_uncounted_source_match(SearchMove move) {
    const auto position = editor_->position();
    const auto length = editor_->length();
    const bool backwards = move == SearchMove::previous;
    const auto boundary = backwards ? std::min(position.anchor, position.caret) : std::max(position.anchor, position.caret);
    auto match = editor_->find(search_.source_query, boundary, backwards ? 0 : length);
    if (!match) {
        match = editor_->find(search_.source_query, backwards ? length : 0, boundary);
    }
    if (match) {
        editor_->reveal_match(*match);
    }
}

void MainWindow::update_find_count() const {
    const auto count = !editor_ ? search_.rendered_count : search_.source.size();
    std::wstring message;
    if (GetWindowTextLengthW(find_input_) != 0) {
        if (search_.source_truncated) {
            message = platform::tr_format(L"{0}+ 处", {std::to_wstring(count)});
        } else if (search_.current < count) {
            message = std::to_wstring(search_.current + 1) + L" / " + std::to_wstring(count);
        } else {
            message = platform::tr_format(L"{0} 处", {std::to_wstring(count)});
        }
    }
    SetWindowTextW(find_count_, message.c_str());
    EnableWindow(find_previous_, count != 0);
    EnableWindow(find_next_, count != 0);
    for (const HWND item : {replace_one_, replace_all_}) {
        if (item) {
            EnableWindow(item, count != 0);
        }
    }
}

int MainWindow::layout_find(RECT client, int top, UINT dpi) noexcept {
    if (!find_visible_) {
        return top;
    }
    const int gap = scale(5, dpi), margin = scale(14, dpi), outer = scale(6, dpi);
    const int button = scale(70, dpi), count = scale(86, dpi), height = scale(36, dpi);
    const bool contrast = platform::workspace_colors(window_).high_contrast;
    const int arrow = contrast ? button : height;
    const int close = contrast ? scale(82, dpi) : height;
    const int end = client.right - margin;
    const int left = std::max(margin, end - scale(632, dpi));
    const int y = top + outer;
    const int action_width = close + button + 2 * arrow + count + 5 * gap;
    const bool separate_actions = end - left < action_width + scale(140, dpi);
    const int action_y = separate_actions ? y + height : y;
    int right = end;
    const auto place = [&](HWND control, int width) {
        MoveWindow(control, right - width, action_y, width, height, TRUE);
        right -= width + gap;
    };
    place(find_close_, close);
    place(find_replace_, button);
    place(find_next_, arrow);
    place(find_previous_, arrow);
    place(find_count_, count);
    if (separate_actions) right = end;
    const int field_height = scale(22, dpi), field_y = (height - field_height) / 2, icon_inset = scale(31, dpi);
    find_frame_ = {left, y + scale(2, dpi), right, y + height - scale(2, dpi)};
    MoveWindow(find_input_, left + icon_inset, y + field_y, std::max(0, right - left - icon_inset - scale(8, dpi)), field_height, TRUE);
    if (replace_visible_ && editor_ && !editor_->read_only()) {
        const int row = action_y + height + outer;
        const int all_width = scale(94, dpi);
        const int all_left = end - all_width;
        const int one_left = all_left - gap - button;
        MoveWindow(replace_all_, all_left, row, all_width, height, TRUE);
        MoveWindow(replace_one_, one_left, row, button, height, TRUE);
        replace_frame_ = {left, row + scale(2, dpi), one_left - gap, row + height - scale(2, dpi)};
        const int text_inset = scale(10, dpi);
        MoveWindow(replace_input_, left + text_inset, row + field_y,
            std::max(0, one_left - gap - left - 2 * text_inset), field_height, TRUE);
        return row + height + outer;
    }
    return action_y + height + outer;
}

namespace {

bool cycle_focus(HWND current, bool backwards, std::span<const HWND> controls) noexcept {
    const auto start = std::find(controls.begin(), controls.end(), current);
    if (start == controls.end()) {
        return false;
    }
    const auto position = static_cast<std::size_t>(std::distance(controls.begin(), start));
    for (std::size_t offset = 1; offset < controls.size(); ++offset) {
        const auto next = backwards ? controls.size() - offset : offset;
        const HWND control = controls[(position + next) % controls.size()];
        if (control && IsWindowVisible(control) && IsWindowEnabled(control)) {
            SetFocus(control);
            return true;
        }
    }
    return false;
}

} // namespace

bool MainWindow::move_workspace_focus(HWND current, bool backwards, bool include_editor) const noexcept {
    if (!session_) {
        std::array<HWND, std::tuple_size_v<decltype(welcome_recent_buttons_)> + 1> controls{open_button_};
        std::ranges::copy(welcome_recent_buttons_, controls.begin() + 1);
        return cycle_focus(current, backwards, controls);
    }
    if (!include_editor && editor_ && current == editor_->handle() && !editor_->read_only()) return false;
    const auto toolbar = workspace_toolbar_.focus_controls();
    const auto tabs = application_.tabs().tab_control(window_);
    const auto new_tab = tabs ? GetDlgItem(GetParent(tabs), new_document_tab_button_id) : nullptr;
    const std::array extra{tabs, new_tab, external_version_button_, reload_button_, external_save_as_button_, editing_toolbar_,
        find_input_, find_previous_, find_next_, find_replace_,
        find_close_, replace_input_, replace_one_, replace_all_, outline_, editor_ ? editor_->handle() : nullptr,
        split_preview_view()};
    std::array<HWND, toolbar.size() + extra.size()> controls{};
    std::ranges::copy(toolbar, controls.begin());
    std::ranges::copy(extra, controls.begin() + toolbar.size());
    return cycle_focus(current, backwards, controls);
}

} // namespace easymarkdown::app
