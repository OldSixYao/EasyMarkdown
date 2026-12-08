#include "app/main_window.h"
#include "app/application.h"
#include "platform/dialogs.h"
#include "platform/localization.h"

#include <algorithm>
#include <chrono>

namespace easymarkdown::app {
namespace {

using platform::tr;

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

} // namespace

void MainWindow::schedule_history_timer(WorkspaceHistory::Schedule deadline) const noexcept {
    KillTimer(window_, draft_timer);
    if (deadline) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(*deadline - std::chrono::steady_clock::now());
        const auto delay = std::clamp<std::int64_t>(remaining.count(), USER_TIMER_MINIMUM, USER_TIMER_MAXIMUM);
        SetTimer(window_, draft_timer, static_cast<UINT>(delay), nullptr);
    }
}

void MainWindow::schedule_draft() {
    if (history_ && session_) {
        schedule_history_timer(history_->edited(editor_ ? editor_->modified() : session_->modified));
    }
}

void MainWindow::write_draft() {
    if (!history_ || !session_) {
        KillTimer(window_, draft_timer);
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto result = history_->flush_if_due(now, [this] { return editor_ ? editor_->text() : session_->source; });
    if (!result) {
        OutputDebugStringW(result.error().message.c_str());
    }
    schedule_history_timer(result.value_or(history_->next_flush(now)));
}

void MainWindow::discard_closed_draft() noexcept {
    KillTimer(window_, draft_timer);
    if (history_) {
        try {
            const auto result = history_->discard();
            if (!result) {
                OutputDebugStringW(result.error().message.c_str());
            }
            history_->detach();
        } catch (...) {
            OutputDebugStringW(L"EasyMarkdown could not discard the draft.\n");
        }
    }
}

MainWindow::SourcePosition MainWindow::saved_position(const std::filesystem::path& path, bool rendered) const {
    if (positions_) {
        const auto kind = rendered ? platform::ReadingPositionKind::reading : platform::ReadingPositionKind::source;
        const auto position = positions_->load(path, kind);
        if (position && *position) {
            return **position;
        }
        if (!position) {
            OutputDebugStringW(position.error().message.c_str());
        }
    }
    return {};
}

void MainWindow::record_workspace_position() noexcept {
    if (!session_ || !positions_) {
        return;
    }
    try {
        const auto record = [this](platform::ReadingPositionKind kind, SourcePosition value) {
            const auto result = positions_->record(session_->path, kind, value);
            if (!result) {
                OutputDebugStringW(result.error().message.c_str());
            }
        };
        if (editor_) {
            record(platform::ReadingPositionKind::source, capture_editor_position());
        }
        if (reader_) {
            record(platform::ReadingPositionKind::reading, capture_reader_position());
        }
    } catch (...) {
        OutputDebugStringW(L"EasyMarkdown could not store the reading position.\n");
    }
}

void MainWindow::refresh_recent() {
    if (history_) {
        const auto result = history_->populate_recent_menu(recent_menu_, first_recent_id, clear_recent_id);
        if (result) {
            recent_paths_ = *result;
        } else {
            recent_paths_.clear();
            OutputDebugStringW(result.error().message.c_str());
        }
    }
    if (!session_) {
        update_welcome_recents();
        layout();
    }
}

void MainWindow::update_welcome_recents() {
    for (std::size_t index = 0; index < welcome_recent_buttons_.size(); ++index) {
        auto& button = welcome_recent_buttons_[index];
        if (index >= recent_paths_.size()) {
            if (button) ShowWindow(button, SW_HIDE);
            continue;
        }
        const auto title = recent_paths_[index].filename().native();
        if (!button) {
            button = add_control(L"BUTTON", title.c_str(), BS_PUSHBUTTON | BS_MULTILINE | WS_TABSTOP,
                first_welcome_recent_id + index);
            if (!button) break;
            if (font_) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        } else {
            SetWindowTextW(button, title.c_str());
        }
        ShowWindow(button, SW_SHOWNA);
    }
}

void MainWindow::layout_welcome(RECT client, UINT dpi) noexcept {
    const int count = static_cast<int>(std::min(recent_paths_.size(), welcome_recent_buttons_.size()));
    const int icon = scale(50, dpi), title = scale(38, dpi), button_height = scale(40, dpi), hint = scale(27, dpi);
    const int title_gap = scale(9, dpi), action_gap = scale(13, dpi), width = scale(340, dpi);
    const int recent_header = scale(24, dpi), row = scale(35, dpi), section_gap = scale(23, dpi);
    const int intro = icon + title_gap + title + action_gap + button_height + hint;
    const int recent = count ? recent_header + count * row : 0;
    const int complete = intro + (recent ? section_gap + recent : 0);
    const bool compact = count && client.bottom < complete + scale(18, dpi);
    const LONG center = client.right / (compact ? 4 : 2);
    const LONG top = std::max(0L, (client.bottom - (compact ? intro : complete)) / 2);
    welcome_icon_ = {center - icon / 2, top, center - icon / 2 + icon, top + icon};
    const int intro_width = compact ? static_cast<int>(client.right / 2) : width;
    const int button_width = scale(150, dpi);
    const LONG title_y = top + icon + title_gap;
    const LONG button_y = title_y + title + action_gap;
    MoveWindow(welcome_title_, center - intro_width / 2, title_y, intro_width, title, TRUE);
    MoveWindow(open_button_, center - button_width / 2, button_y, button_width, button_height, TRUE);
    MoveWindow(welcome_hint_, center - intro_width / 2, button_y + button_height, intro_width, hint, TRUE);
    for (const HWND label : {welcome_title_, welcome_hint_}) {
        if (label && !(GetWindowLongW(label, GWL_STYLE) & WS_VISIBLE)) ShowWindow(label, SW_SHOWNA);
    }
    if (welcome_recent_label_) ShowWindow(welcome_recent_label_, count ? SW_SHOWNA : SW_HIDE);
    if (!count) return;
    const int recent_width = compact ? static_cast<int>(client.right / 2) - scale(26, dpi) : width;
    const LONG recent_x = compact ? client.right / 2 : center - recent_width / 2;
    LONG y = compact ? std::max(0L, (client.bottom - recent) / 2) : top + intro + section_gap;
    const auto text_inset = scale(12, dpi);
    MoveWindow(welcome_recent_label_, recent_x + text_inset, y, recent_width - text_inset, recent_header, TRUE);
    y += recent_header;
    for (int index = 0; index < count; ++index) {
        if (const auto button = welcome_recent_buttons_[static_cast<std::size_t>(index)]) {
            MoveWindow(button, recent_x, y, recent_width, row, TRUE);
        }
        y += row;
    }
}

bool MainWindow::recent_command(unsigned command) {
    if (!history_ || operation_in_progress_) {
        return false;
    }
    if (command == clear_recent_id) {
        const auto result = history_->recent().clear();
        if (!result) {
            report_file_error(tr(L"最近打开"), result.error());
        } else {
            refresh_recent();
        }
        return true;
    }
    if (command < first_recent_id || command - first_recent_id >= recent_paths_.size()) {
        return false;
    }
    const auto path = recent_paths_[command - first_recent_id];
    if (!application_.route_open(*this, path)) {
        open_initial(path);
    }
    return true;
}

} // namespace easymarkdown::app
