#include "app/main_window.h"
#include "platform/localization.h"
#include "platform/workspace_appearance.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::app {
namespace {

constexpr UINT source_outline_delay_ms = 180;

} // namespace

bool MainWindow::outline_uses_source() const noexcept {
    return session_ && session_->markdown && editor_ && !reader_;
}

bool MainWindow::outline_available() const noexcept {
    return outline_ && !headings_.empty();
}

bool MainWindow::outline_visible() const noexcept {
    return outline_available() && outline_enabled_;
}

void MainWindow::create_outline_controls() noexcept {
    outline_ = add_control(L"LISTBOX", platform::tr(L"文档大纲"), WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY |
        LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, outline_id);
    if (!outline_) return;
    outline_label_ = add_control(L"STATIC", platform::tr(L"文档大纲"), SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS,
        outline_label_id);
    if (font_) SendMessageW(outline_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    if (outline_label_ && label_font_) SendMessageW(outline_label_, WM_SETFONT, reinterpret_cast<WPARAM>(label_font_), FALSE);
    SendMessageW(outline_, LB_SETITEMHEIGHT, 0, platform::workspace_scale(34, GetDpiForWindow(window_)));
}

std::vector<MainWindow::OutlineHeading> MainWindow::collect_outline() const {
    if (!session_ || !session_->markdown) return {};
    std::optional<document::MarkdownDocument> parsed;
    if (!reader_ && editor_ && document::can_fit_markdown_by_utf8_length(static_cast<std::size_t>(editor_->length()),
            document::MarkdownMode::full)) {
        parsed = document::parse_markdown(editor_->text(), document::MarkdownMode::full);
    }
    const auto* model = reader_ ? &reader_->model() : parsed ? &*parsed : nullptr;
    if (!model) return {};

    std::vector<OutlineHeading> result;
    for (std::size_t index = 0; index < model->blocks.size(); ++index) {
        const auto& block = model->blocks[index];
        if (block.kind == document::BlockKind::heading) {
            result.push_back({block.text.empty() ? platform::tr(L"（空标题）") : block.text, block.source.start, index, block.level});
        }
    }
    if (!reader_) std::ranges::stable_sort(result, {}, &OutlineHeading::source_offset);
    return result;
}

void MainWindow::rebuild_outline() {
    KillTimer(window_, outline_timer);
    source_outline_pending_ = false;
    auto updated = collect_outline();
    if (std::ranges::equal(updated, headings_, &OutlineHeading::same_label)) {
        headings_ = std::move(updated);
        return;
    }
    if (!outline_ && !updated.empty()) create_outline_controls();
    if (!outline_) return;

    const bool drawn = (GetWindowLongW(outline_, GWL_STYLE) & WS_VISIBLE) != 0;
    if (drawn) SendMessageW(outline_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(outline_, LB_RESETCONTENT, 0, 0);
    headings_ = std::move(updated);
    const auto first = std::ranges::min_element(headings_, {}, &OutlineHeading::level);
    std::size_t inserted = 0;
    for (const auto& heading : headings_) {
        const auto row = SendMessageW(outline_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(heading.title.c_str()));
        if (row < 0) break;
        SendMessageW(outline_, LB_SETITEMDATA, row, std::min(4U, heading.level - first->level));
        ++inserted;
    }
    headings_.resize(inserted);
    if (drawn) SendMessageW(outline_, WM_SETREDRAW, TRUE, 0);
    if (!outline_visible() && GetFocus() == outline_) SetFocus(document_view());
    ShowWindow(outline_, outline_visible() ? SW_SHOWNA : SW_HIDE);
    InvalidateRect(outline_, nullptr, TRUE);
}

void MainWindow::schedule_source_outline() noexcept {
    if (!outline_uses_source()) return;
    source_outline_pending_ = true;
    if (!SetTimer(window_, outline_timer, source_outline_delay_ms, nullptr)) {
        PostMessageW(window_, WM_TIMER, outline_timer, 0);
    }
}

void MainWindow::refresh_source_outline() {
    if (!source_outline_pending_) return;
    const bool available = outline_available();
    const bool visible = outline_visible();
    rebuild_outline();
    if (visible != outline_visible()) {
        configure_dividers();
        layout();
    }
    sync_outline();
    if (available != outline_available()) update_menu();
}

void MainWindow::toggle_outline() {
    if (!outline_available()) return;
    outline_enabled_ = !outline_enabled_;
    if (!outline_enabled_ && GetFocus() == outline_) SetFocus(document_view());
    ShowWindow(outline_, outline_visible() ? SW_SHOWNA : SW_HIDE);
    configure_dividers();
    layout();
    sync_outline();
    update_menu();
}

void MainWindow::sync_outline() {
    if (!outline_visible() || source_outline_pending_) return;
    const auto position = reader_ ? std::ranges::upper_bound(headings_, reader_->active_block(), {}, &OutlineHeading::block)
        : std::ranges::upper_bound(headings_, static_cast<std::size_t>(editor_->position().caret), {}, &OutlineHeading::source_offset);
    const auto row = position - headings_.begin() - 1;
    if (row != SendMessageW(outline_, LB_GETCURSEL, 0, 0)) {
        SendMessageW(outline_, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
    }
}

std::optional<std::size_t> MainWindow::current_outline_row(std::size_t row) {
    if (!source_outline_pending_) return row;
    const auto selected = headings_[row];
    const auto same_heading = [&](const OutlineHeading& item) { return item.same_label(selected); };
    const bool unique = std::ranges::count_if(headings_, same_heading) == 1;
    refresh_source_outline();
    // Resolve a click from the previous list only when the heading is unambiguous in both revisions.
    if (!unique || std::ranges::count_if(headings_, same_heading) != 1) return std::nullopt;
    return static_cast<std::size_t>(std::ranges::find_if(headings_, same_heading) - headings_.begin());
}

void MainWindow::activate_heading() {
    if (!outline_visible()) return;
    const auto selected = SendMessageW(outline_, LB_GETCURSEL, 0, 0);
    if (selected < 0 || static_cast<std::size_t>(selected) >= headings_.size()) return;
    const auto row = current_outline_row(static_cast<std::size_t>(selected));
    if (!row) return;
    const auto& heading = headings_[*row];
    if (reader_) {
        reader_->jump_to_block(heading.block);
    } else if (editor_) {
        const auto offset = static_cast<std::intptr_t>(heading.source_offset);
        editor_->reveal_match({offset, offset});
        sync_outline();
    }
}

} // namespace easymarkdown::app
