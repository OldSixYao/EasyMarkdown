#include "app/main_window.h"
#include "platform/window_theme.h"
#include "app/application.h"
#include "platform/dialogs.h"
#include "platform/localization.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::app {
namespace {

document::MarkdownMode presentation(ViewMode mode) noexcept {
    return mode == ViewMode::full ? document::MarkdownMode::full : document::MarkdownMode::lightweight;
}

bool can_reuse(const document::MarkdownDocument& model, ViewMode mode) noexcept {
    return !model.has_raw_html && (mode == ViewMode::full ? model.fits_full : model.fits_lightweight);
}

std::size_t to_source_index(std::intptr_t value) noexcept {
    return static_cast<std::size_t>(std::max<std::intptr_t>(value, 0));
}

} // namespace

HWND MainWindow::document_view() const noexcept {
    return editor_ ? editor_->handle() : reader_ ? reader_->handle() : nullptr;
}

bool MainWindow::reader_window_active() const noexcept {
    return window_active_ && IsWindowVisible(window_) && !IsIconic(window_);
}

void MainWindow::refresh_reader_activity() {
    if (!reader_) return;
    reader_->set_window_active(reader_window_active());
    reader_->refresh_visibility();
}

MainWindow::SourcePosition MainWindow::capture_position() const noexcept {
    return editor_ ? capture_editor_position() : capture_reader_position();
}

MainWindow::SourcePosition MainWindow::capture_reader_position() const noexcept {
    if (reader_) {
        const auto viewport = reader_->position();
        const auto& model = reader_->model();
        return {static_cast<std::intptr_t>(model.source_offset(viewport.anchor)),
            static_cast<std::intptr_t>(model.source_offset(viewport.caret)),
            static_cast<std::intptr_t>(model.source_offset({viewport.top_block, viewport.top_text_offset})),
            0, viewport.top_offset};
    }
    if (source_preview_) {
        const auto viewport = source_preview_->position();
        return {viewport.anchor, viewport.caret, source_preview_->first_visible_offset(), viewport.horizontal_offset, 0};
    }
    return {};
}

MainWindow::SourcePosition MainWindow::capture_editor_position() const noexcept {
    if (editor_) {
        const auto viewport = editor_->position();
        return {viewport.anchor, viewport.caret, editor_->first_visible_offset(), viewport.horizontal_offset, 0};
    }
    return {};
}

void MainWindow::restore_position(SourcePosition position) {
    if (editor_) {
        editor_->restore_position({position.anchor, position.caret, editor_->visible_line_at(position.top),
            position.horizontal_offset});
    } else if (reader_) {
        const auto& model = reader_->model();
        const auto top = model.display_position(to_source_index(position.top));
        reader_->restore_position({model.display_position(to_source_index(position.anchor)),
            model.display_position(to_source_index(position.caret)),
            top.block, position.rendered_top_offset, top.offset});
    }
}

std::unique_ptr<editor::ScintillaEditor> MainWindow::new_editor(std::string_view source,
    std::optional<document::LineEnding> line_ending) {
    if (!application_.register_editor()) {
        return {};
    }
    auto view = std::make_unique<editor::ScintillaEditor>(window_, instance_, editor_id, source, line_ending,
        reader::edit_requested);
    if (!view->handle()) {
        return {};
    }
    configure_editor(*view);
    return view;
}

std::unique_ptr<reader::MarkdownReader> MainWindow::new_reader(std::string_view source, ViewMode mode,
    const std::filesystem::path& path) {
    auto model = document::parse_markdown(source, presentation(mode));
    if (!model) {
        return {};
    }
    auto view = std::make_unique<reader::MarkdownReader>(window_, instance_, reader_id, std::move(*model),
        presentation(mode), path);
    if (!view->handle()) {
        return {};
    }
    view->set_images_suspended(external_preview_open_);
    configure_reader(*view);
    view->set_window_active(reader_window_active());
    return view;
}

bool MainWindow::install_document(std::filesystem::path path, document::DocumentSnapshot snapshot,
    bool preserve_position) {
    const bool markdown = document::is_markdown(path);
    const ViewMode default_mode = markdown ? ViewMode::full : ViewMode::source;
    const auto requested = preserve_position && session_ ? session_->mode : default_mode;
    const auto before_edit = preserve_position && session_ ? session_->view_before_edit : default_mode;
    const auto reading_mode = preserve_position && session_ ? session_->reading_mode : ViewMode::full;
    const bool split = requested == ViewMode::split;
    auto next_reader = markdown && (is_rendered(requested) || split)
        ? new_reader(snapshot.text, split ? ViewMode::full : requested, path) : nullptr;
    auto next_editor = (!next_reader || split) ? new_editor(snapshot.text, snapshot.format.line_ending) : nullptr;
    if ((!next_reader || split) && !next_editor) {
        return false;
    }
    auto next_source_preview = split && !next_reader
        ? make_source_preview(snapshot.text, snapshot.format.line_ending, path) : nullptr;
    if (split && !next_reader && !next_source_preview) return false;
    const auto position = preserve_position ? capture_position() : saved_position(path, next_reader != nullptr);

    const auto mode = next_reader || split ? requested : requested == ViewMode::edit ? ViewMode::edit : ViewMode::source;
    set_disk_state(DiskState::current);
    stop_split_refresh();
    if (!preserve_position) {
        hide_find(false);
    }
    session_ = DocumentSession{
        .path = std::move(path), .format = snapshot.format, .version = snapshot.version, .mode = mode,
        .view_before_edit = before_edit, .reading_mode = reading_mode, .markdown = markdown,
        .source = !next_editor ? std::move(snapshot.text) : std::string{},
    };
    ++reload_binding_;
    pending_markdown_action_.reset();
    editor_ = std::move(next_editor);
    reader_ = std::move(next_reader);
    source_preview_ = std::move(next_source_preview);
    if (editor_) {
        editor_->set_source_language(document::language_for_path(session_->path));
        editor_->set_read_only(!is_editable(mode));
    }
    refresh_workspace(position, preserve_position);
    start_watching();
    return true;
}

void MainWindow::switch_view(ViewMode requested) {
    if (!session_ || session_->mode == requested) {
        return;
    }
    pending_markdown_action_.reset();
    if (!split_active() && is_rendered(session_->mode) != is_rendered(requested)) {
        record_workspace_position();
    }
    if (requested == ViewMode::split) {
        start_split();
        return;
    }
    const auto position = split_active() && split_preview_view() && (is_rendered(requested) || GetFocus() == split_preview_view())
        ? capture_reader_position() : capture_position();
    auto mode = requested;
    if (!split_active() && reader_ && is_rendered(mode) && can_reuse(reader_->model(), mode)) {
        reader_->switch_presentation(presentation(mode));
    } else if (is_rendered(mode) && session_->markdown) {
        auto snapshot = editor_ ? editor_->text() : std::string{};
        auto view = new_reader(editor_ ? snapshot : session_->source, mode, session_->path);
        if (view) {
            if (editor_) {
                session_->modified = editor_->modified();
                session_->source = std::move(snapshot);
                editor_.reset();
            }
            reader_ = std::move(view);
        } else {
            mode = ViewMode::source;
        }
    } else if (is_rendered(mode)) {
        mode = ViewMode::source;
    }

    if (!is_rendered(mode)) {
        if (reader_) {
            if (!editor_ && !transfer_to_editor()) {
                return;
            }
            reader_.reset();
        }
        editor_->set_read_only(mode != ViewMode::edit);
    }
    source_preview_.reset();
    stop_split_refresh();
    session_->mode = mode;
    if (is_rendered(mode)) session_->reading_mode = mode;
    refresh_workspace(position);
}

bool MainWindow::transfer_to_editor() {
    auto view = new_editor(session_->source, session_->format.line_ending);
    if (!view) {
        platform::show_error(window_, platform::tr(L"打开失败"), platform::tr(L"无法载入原文。"));
        return false;
    }
    if (session_->modified) {
        view->mark_unsaved();
    }
    view->set_source_language(document::language_for_path(session_->path));
    editor_ = std::move(view);
    reader_.reset();
    std::string{}.swap(session_->source);
    return true;
}

void MainWindow::refresh_workspace(SourcePosition position, bool require_active_for_focus) {
    ShowWindow(open_button_, SW_HIDE);
    rebuild_outline();
    configure_dividers();
    refresh_editing_toolbar();
    sync_status();
    update_find_visibility();
    layout();
    if (editor_) {
        ShowWindow(editor_->handle(), SW_SHOWNA);
    }
    if (reader_) {
        ShowWindow(reader_->handle(), SW_SHOWNA);
    }
    if (source_preview_) {
        ShowWindow(source_preview_->handle(), SW_SHOWNA);
        source_preview_->restore_position({position.anchor, position.caret, source_preview_->visible_line_at(position.top),
            position.horizontal_offset});
    }
    restore_position(position);
    if (split_active() && reader_) {
        reader_->scroll_to(reader_->model().display_position(to_source_index(position.top)));
    }
    sync_outline();
    update_title();
    update_menu();
    search_.stale = true;
    if (find_visible_) {
        update_search(SearchMove::keep_position);
    }
    if (!require_active_for_focus || can_present_reload()) {
        SetFocus(document_view());
    }
}

void MainWindow::toggle_edit() {
    if (!session_) {
        return;
    }
    if (is_editable(session_->mode)) {
        switch_view(session_->view_before_edit);
    } else {
        session_->view_before_edit = session_->mode;
        switch_view(ViewMode::edit);
    }
}

void MainWindow::request_edit() {
    if (!session_) {
        return;
    }
    if (split_active() && split_preview_view() && GetFocus() == split_preview_view()) {
        SetFocus(editor_->handle());
        return;
    }
    if (is_editable(session_->mode) || GetFocus() != document_view()) {
        return;
    }
    if (platform::show_message_box(window_, platform::tr(L"当前是只读模式，是否开始编辑？"), platform::tr(L"开始编辑"),
            MB_OKCANCEL | MB_ICONINFORMATION)
        == IDOK) {
        toggle_edit();
    }
}

} // namespace easymarkdown::app
