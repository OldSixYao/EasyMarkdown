#include "app/main_window.h"
#include "app/application.h"
#include "app/draft_recovery.h"
#include "app/external_preview.h"
#include "platform/dialogs.h"
#include "platform/localization.h"

#include <chrono>
#include <exception>
#include <iterator>
#include <string_view>
#include <type_traits>
#include <utility>

namespace easymarkdown::app {
namespace {

using platform::tr;

class ActiveOperation {
public:
    explicit ActiveOperation(bool& flag) noexcept : flag_(flag) { flag_ = true; }
    ~ActiveOperation() { flag_ = false; }
    ActiveOperation(const ActiveOperation&) = delete;
    ActiveOperation& operator=(const ActiveOperation&) = delete;

private:
    bool& flag_;
};

class PauseReaderImages {
public:
    PauseReaderImages(bool& preview_open, const std::unique_ptr<reader::MarkdownReader>& reader) noexcept
        : preview_(preview_open), reader_(reader) {
        if (reader_) reader_->set_images_suspended(true);
    }

    ~PauseReaderImages() {
        // The split pane may have been rebuilt while the dialog was open.
        if (reader_) reader_->set_images_suspended(false);
    }

private:
    ActiveOperation preview_;
    const std::unique_ptr<reader::MarkdownReader>& reader_;
};

constexpr UINT disk_check_interval_ms = 750;
constexpr UINT reload_poll_interval_ms = 50;

bool is_isolated_test_desktop() noexcept {
    wchar_t expected[256]{};
    const auto length = GetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DESKTOP", expected,
        static_cast<DWORD>(std::size(expected)));
    if (length == 0 || length >= std::size(expected)) {
        return false;
    }
    using Desktop = std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)>;
    const Desktop input(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS), &CloseDesktop);
    wchar_t input_name[256]{};
    wchar_t current_name[256]{};
    const auto desktop = GetThreadDesktop(GetCurrentThreadId());
    return input && desktop && GetUserObjectInformationW(input.get(), UOI_NAME, input_name, sizeof(input_name), nullptr) &&
        GetUserObjectInformationW(desktop, UOI_NAME, current_name, sizeof(current_name), nullptr) &&
        std::wstring_view(current_name) == expected && std::wstring_view(input_name) != current_name;
}

} // namespace

bool MainWindow::can_present_reload() const noexcept {
    if (!IsWindowVisible(window_) || !IsWindowEnabled(window_) || IsIconic(window_)) {
        return false;
    }
    const auto foreground = GetForegroundWindow();
    // The isolated desktop has a local activation queue but cannot become the system foreground.
    if (foreground != window_ && (foreground || GetActiveWindow() != window_ || !is_isolated_test_desktop())) {
        return false;
    }
    GUITHREADINFO state{sizeof(state)};
    constexpr DWORD blocked = GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE;
    return GetGUIThreadInfo(GetCurrentThreadId(), &state) && !(state.flags & blocked);
}

void MainWindow::open_initial(const std::filesystem::path& path) {
    const ActiveOperation operation(operation_in_progress_);
    open_path(path);
}

void MainWindow::command(WindowCommand command) {
    if (operation_in_progress_ || application_.choosing_exit()) {
        return;
    }
    const ActiveOperation operation(operation_in_progress_);
    switch (command) {
    case WindowCommand::open: open_from_dialog(); break;
    case WindowCommand::new_tab:
        if (application_.tabs().enabled()) open_from_dialog();
        break;
    case WindowCommand::welcome: application_.show_welcome(); break;
    case WindowCommand::save: static_cast<void>(save(false)); break;
    case WindowCommand::save_as: static_cast<void>(save(true)); break;
    case WindowCommand::close_document:
        if (confirm_leave()) {
            if (application_.tabs().has_multiple_tabs(window_)) {
                application_.close_window(*this);
            } else {
                record_workspace_position();
                discard_closed_draft();
                close_document();
            }
        }
        break;
    case WindowCommand::exit:
        if (confirm_leave()) {
            application_.close_window(*this);
        }
        break;
    case WindowCommand::toggle_edit:
        if (!session_ || !is_editable(session_->mode) || !session_->modified || save(false)) {
            toggle_edit();
        }
        break;
    case WindowCommand::reload: reload(); break;
    case WindowCommand::read: switch_view(ViewMode::read); break;
    case WindowCommand::full: switch_view(ViewMode::full); break;
    case WindowCommand::source: switch_view(ViewMode::source); break;
    case WindowCommand::workspace_reading:
        if (session_ && session_->mode == ViewMode::source) switch_view(session_->reading_mode);
        break;
    case WindowCommand::workspace_edit_source:
        if (split_active()) switch_view(ViewMode::edit);
        break;
    case WindowCommand::workspace_edit_split:
        if (session_ && session_->mode == ViewMode::edit) switch_view(ViewMode::split);
        break;
    case WindowCommand::toggle_outline: toggle_outline(); break;
    case WindowCommand::find: show_find(); break;
    case WindowCommand::find_next:
        if (!find_visible_) {
            show_find();
        }
        update_search(SearchMove::next);
        break;
    case WindowCommand::find_previous:
        if (!find_visible_) {
            show_find();
        }
        update_search(SearchMove::previous);
        break;
    case WindowCommand::request_edit: request_edit(); break;
    case WindowCommand::close_find: hide_find(); break;
    case WindowCommand::toggle_split: toggle_split(); break;
    case WindowCommand::synchronize_split: toggle_split_synchronization(); break;
    case WindowCommand::settings: show_settings(); break;
    case WindowCommand::default_editor: show_default_editor_settings(); break;
    case WindowCommand::next_tab: application_.tabs().advance(window_, false); break;
    case WindowCommand::previous_tab: application_.tabs().advance(window_, true); break;
    case WindowCommand::detach_tab: application_.tabs().detach(window_); break;
    case WindowCommand::exit_all: static_cast<void>(application_.exit()); break;
    case WindowCommand::find_replace: show_replace(); break;
    case WindowCommand::replace_one: apply_replacement(false); break;
    case WindowCommand::replace_all: apply_replacement(true); break;
    case WindowCommand::check_updates: application_.check_updates(window_); break;
    case WindowCommand::about: show_about(); break;
    case WindowCommand::external_version: show_external_version(); break;
    case WindowCommand::undo:
    case WindowCommand::redo:
    case WindowCommand::cut:
    case WindowCommand::copy:
    case WindowCommand::paste:
    case WindowCommand::select_all:
        perform_edit_command(command);
        break;
    }
}

void MainWindow::open_from_dialog() {
    const auto paths = platform::choose_open_files(window_);
    if (!paths) {
        platform::show_error(window_, tr(L"打开失败"), tr(L"无法显示文件选择窗口。"));
        return;
    }
    for (const auto& path : *paths) {
        if (!application_.route_open(*this, path)) open_path(path);
    }
}

void MainWindow::open_document_link(std::optional<reader::DocumentLink> link) {
    if (session_ && link) static_cast<void>(application_.route_open(*this, link->path, link->fragment));
}

void MainWindow::open_dropped_file(HDROP drop) {
    const std::unique_ptr<std::remove_pointer_t<HDROP>, decltype(&DragFinish)> files(drop, &DragFinish);
    if (operation_in_progress_ || application_.choosing_exit() || !files) {
        return;
    }
    const ActiveOperation operation(operation_in_progress_);
    const UINT count = DragQueryFileW(drop, 0xffffffffu, nullptr, 0);
    for (UINT index = 0; index < count; ++index) {
        const UINT length = DragQueryFileW(drop, index, nullptr, 0);
        std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
        if (length == 0 || DragQueryFileW(drop, index, path.data(), length + 1) != length) {
            platform::show_error(window_, tr(L"打开失败"), tr(L"无法读取拖入的文件路径。"));
            continue;
        }
        path.resize(length);
        if (!application_.route_open(*this, path)) {
            open_path(path);
        }
    }
}

void MainWindow::open_path(const std::filesystem::path& path) {
    std::error_code error;
    auto resolved = std::filesystem::absolute(path, error).lexically_normal();
    if (error || resolved.empty()) {
        platform::show_error(window_, tr(L"打开失败"), tr(L"无法读取文件路径。"));
        return;
    }
    auto snapshot = document::read_file(resolved);
    std::optional<DraftRecovery> restored;
    if (history_ && (snapshot || snapshot.error().kind == document::FileErrorKind::missing)) {
        auto recovery = inspect_recovery(history_->drafts(), resolved, snapshot ? &*snapshot : nullptr);
        if (recovery && *recovery) {
            const auto choice = prompt_draft_recovery(window_, resolved, **recovery);
            if (choice == DraftRecoveryChoice::restore) {
                restored = std::move(**recovery);
                auto& draft = restored->draft;
                snapshot = document::DocumentSnapshot{std::move(draft.text), draft.format, draft.baseline};
            } else if (choice == DraftRecoveryChoice::discard) {
                const auto discarded = discard_draft_recovery(history_->drafts(), resolved, **recovery);
                if (!discarded) {
                    report_file_error(tr(L"恢复草稿"), discarded.error());
                }
            }
        } else if (!recovery) {
            OutputDebugStringW(recovery.error().message.c_str());
        }
    }
    if (!snapshot) {
        report_file_error(tr(L"打开失败"), snapshot.error());
        return;
    }
    if (!install_document(std::move(resolved), std::move(*snapshot), false)) {
        platform::show_error(window_, tr(L"打开失败"), tr(L"无法载入文档。"));
        return;
    }
    if (restored) {
        if (editor_) {
            editor_->mark_unsaved();
        }
        session_->modified = true;
        if (restored->disk_state != RecoveryDiskState::unchanged) {
            set_disk_state(restored->disk_state == RecoveryDiskState::changed ? DiskState::changed : DiskState::missing);
        }
        update_title();
        update_menu();
    }
    attach_document_history(restored ? std::optional(restored->draft.revision) : std::nullopt);
}

void MainWindow::attach_document_history(std::optional<platform::DraftRevision> restored) {
    sync_tab();
    if (!history_) {
        return;
    }
    history_->attach(session_->path, session_->format, session_->version, restored);
    const auto recorded = history_->recent().record(session_->path);
    if (!recorded) {
        OutputDebugStringW(recorded.error().message.c_str());
    }
}

bool MainWindow::save(bool save_as) {
    if (!session_) {
        return false;
    }
    cancel_reload();
    std::filesystem::path target = session_->path;
    std::optional<document::FileVersion> expected = session_->version;
    if (save_as) {
        auto selected = platform::choose_save_file(window_, target);
        if (!selected) {
            platform::show_error(window_, tr(L"保存失败"), tr(L"无法显示另存为窗口。"));
            return false;
        }
        if (!*selected) {
            return false;
        }
        target = (**selected).lexically_normal();
        if (!application_.path_available(*this, target)) {
            platform::show_error(window_, tr(L"保存失败"), tr(L"该文件已在另一个窗口中打开。"));
            return false;
        }
        if (target != session_->path) {
            const auto current = document::read_version(target);
            if (!current) {
                report_file_error(tr(L"保存失败"), current.error());
                return false;
            }
            expected = *current;
            if (expected && !platform::confirm_replace(window_, target)) {
                return false;
            }
        }
    }
    return write_document(std::move(target), expected);
}

bool MainWindow::write_document(std::filesystem::path target, std::optional<document::FileVersion> expected) {
    const auto snapshot = editor_ ? editor_->text() : std::string{};
    const std::string_view text = editor_ ? snapshot : session_->source;
    const auto result = document::save_file(target, text, session_->format, expected);
    if (!result) {
        disk_check_needed_ = true;
        report_file_error(tr(L"保存失败"), result.error());
        return false;
    }
    const bool moved = target != session_->path;
    session_->external_version.reset();
    session_->declined_external_version.reset();
    set_disk_state(DiskState::current);
    session_->path = std::move(target);
    session_->version = result->version;
    session_->modified = false;
    if (editor_) {
        editor_->mark_saved();
    }
    if (history_) {
        KillTimer(window_, draft_timer);
        const auto saved = history_->saved(session_->path, session_->format, session_->version);
        if (!saved) {
            OutputDebugStringW(saved.error().message.c_str());
        }
    }
    if (moved) {
        start_watching();
        if (reader_) {
            reader_->set_document_path(session_->path);
        }
        const bool markdown = document::is_markdown(session_->path);
        if (markdown != std::exchange(session_->markdown, markdown)) {
            if (!markdown && is_rendered(session_->mode)) {
                switch_view(ViewMode::source);
            } else {
                rebuild_outline();
                configure_dividers();
                sync_outline();
            }
        }
        if (editor_) {
            configure_editor(*editor_);
        }
        if (source_preview_) {
            configure_editor(*source_preview_);
            source_preview_->set_line_numbers(false);
        }
        schedule_split_refresh();
        refresh_editing_toolbar();
        layout();
    }
    if (moved && history_) {
        const auto recorded = history_->recent().record(session_->path);
        if (!recorded) {
            OutputDebugStringW(recorded.error().message.c_str());
        }
    }
    sync_tab();
    update_title();
    update_menu();
    if (result->recovery_path) {
        platform::show_recovery(window_, tr(L"保存期间磁盘上的文件发生变化，或无法验证被替换的版本。原有内容保留在以下位置。"),
            *result->recovery_path);
    }
    return true;
}

bool MainWindow::confirm_leave() {
    if (!session_ || !session_->modified) {
        return true;
    }
    switch (platform::confirm_save_changes(window_, session_->path)) {
    case platform::SaveChoice::save: return save(false);
    case platform::SaveChoice::discard: return true;
    case platform::SaveChoice::cancel: return false;
    }
    return false;
}

void MainWindow::close_document() {
    if (!session_) {
        return;
    }
    KillTimer(window_, disk_watch_timer);
    cancel_reload();
    monitor_.close();
    stop_split_refresh();
    set_disk_state(DiskState::current);
    hide_find(false);
    if (tab_attached_) {
        application_.tabs().remove_window(window_);
        tab_attached_ = false;
    }
    session_.reset();
    pending_markdown_action_.reset();
    editor_.reset();
    reader_.reset();
    source_preview_.reset();
    sync_status();
    rebuild_outline();
    configure_dividers();
    refresh_editing_toolbar();
    ShowWindow(open_button_, SW_SHOWNA);
    refresh_recent();
    layout();
    update_title();
    update_menu();
    SetFocus(open_button_);
}

void MainWindow::reload() {
    if (!session_ || pending_reload_) {
        return;
    }
    ReloadRequest request{session_->path, session_->version, session_->external_version, reload_binding_, edit_revision_};
    const bool accepted = session_->disk_state == DiskState::changed
        ? platform::confirm_external_reload(window_, request.path, session_->modified)
        : !session_->modified || platform::confirm_reload(window_);
    if (!matches_reload_binding(request)) {
        return;
    }
    if (request.external_version) {
        session_->declined_external_version = accepted ? std::nullopt : request.external_version;
    }
    disk_check_needed_ = true;
    if (accepted && edit_revision_ == request.edit_revision) {
        pending_disk_inspection_.reset();
        begin_reload(std::move(request));
    }
}

bool MainWindow::matches_reload_binding(const ReloadRequest& request) const noexcept {
    return session_ && reload_binding_ == request.binding && session_->path == request.path && session_->version == request.baseline;
}

void CALLBACK MainWindow::read_reloaded_document(PTP_CALLBACK_INSTANCE, void* work) noexcept {
    const std::unique_ptr<ReloadTask> task(static_cast<ReloadTask*>(work));
    (*task)();
}

void MainWindow::begin_reload(ReloadRequest request) {
    cancel_formatting();
    try {
        auto task = std::make_unique<ReloadTask>([path = request.path] { return document::read_file(path); });
        auto result = task->get_future();
        auto* work = task.release();
        if (TrySubmitThreadpoolCallback(read_reloaded_document, work, nullptr)) {
            pending_reload_.emplace(PendingReload{std::move(request), std::move(result)});
            SetTimer(window_, reload_timer, reload_poll_interval_ms, nullptr);
            return;
        }
        delete work;
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown could not queue the reload.\n");
    }
    fail_reload(request, {document::FileErrorKind::io, tr(L"无法载入文档。"), std::nullopt});
}

void MainWindow::cancel_reload() noexcept {
    ++reload_binding_;
    cancel_formatting();
    if (pending_disk_inspection_) {
        pending_disk_inspection_.reset();
        disk_check_needed_ = true;
    }
    if (pending_reload_) {
        KillTimer(window_, reload_timer);
        pending_reload_.reset();
        disk_check_needed_ = true;
    }
}

void MainWindow::finish_reload() {
    if (!pending_reload_) {
        return;
    }
    const auto& request = pending_reload_->request;
    if (!matches_reload_binding(request) || edit_revision_ != request.edit_revision) {
        cancel_reload();
        return;
    }
    if (pending_reload_->result.valid() &&
        pending_reload_->result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    KillTimer(window_, reload_timer);
    if (operation_in_progress_ || application_.choosing_exit() || !can_present_reload()) {
        pending_reload_->result = {};
        return;
    }
    auto pending = std::move(*pending_reload_);
    pending_reload_.reset();
    const ActiveOperation operation(operation_in_progress_);
    if (!pending.result.valid()) {
        // A ready snapshot can become stale before the owner returns to the foreground.
        begin_reload(std::move(pending.request));
        return;
    }
    try {
        auto snapshot = pending.result.get();
        if (!snapshot) {
            fail_reload(pending.request, snapshot.error());
        } else if (install_document(pending.request.path, std::move(*snapshot), true)) {
            discard_closed_draft();
            attach_document_history();
        } else {
            fail_reload(pending.request, {document::FileErrorKind::io, tr(L"无法载入文档。"), std::nullopt});
        }
    } catch (const std::exception&) {
        if (!matches_reload_binding(pending.request)) {
            throw;
        }
        fail_reload(pending.request, {document::FileErrorKind::io, tr(L"无法载入文档。"), std::nullopt});
    }
}

void MainWindow::fail_reload(const ReloadRequest& request, const document::FileError& error) {
    if (error.kind == document::FileErrorKind::missing) {
        session_->external_version.reset();
        session_->declined_external_version.reset();
        set_disk_state(DiskState::missing);
    } else {
        session_->declined_external_version = request.external_version;
    }
    disk_check_needed_ = true;
    const auto detail = platform::tr_format(L"无法加载最新内容，当前内容已保留。\n{0}", {error.message});
    platform::show_error(window_, tr(L"重新加载失败"), detail.c_str());
}

void MainWindow::show_external_version() {
    if (!session_ || session_->disk_state != DiskState::changed) {
        return;
    }
    const auto path = session_->path;
    auto snapshot = document::read_file(path);
    if (!snapshot) {
        disk_check_needed_ = true;
        report_file_error(tr(L"外部版本"), snapshot.error());
        return;
    }
    auto action = [&] {
        const PauseReaderImages pause(external_preview_open_, reader_);
        return show_external_preview(window_, path, std::move(*snapshot), application_.preferences(),
            application_.register_editor());
    }();
    if (!action) {
        platform::show_error(window_, tr(L"外部版本"), tr(L"无法显示外部版本。"));
    } else if (action->choice == ExternalPreviewChoice::load) {
        reload();
    } else if (action->choice == ExternalPreviewChoice::save_as) {
        static_cast<void>(save(true));
    } else if (action->choice == ExternalPreviewChoice::open_document) {
        open_document_link(std::move(action->link));
    }
}

void MainWindow::start_watching() {
    pending_disk_inspection_.reset();
    monitor_.watch(session_->path.parent_path());
    disk_check_needed_ = true;
    SetTimer(window_, disk_watch_timer, disk_check_interval_ms, nullptr);
}

void MainWindow::check_disk_state() {
    if (!session_ || operation_in_progress_ || application_.choosing_exit()) {
        return;
    }
    if (pending_reload_) {
        finish_reload();
        return;
    }
    if (monitor_.check() || (!pending_disk_inspection_ && session_->disk_state == DiskState::unavailable)) {
        disk_check_needed_ = true;
    }
    if (!finish_disk_inspection()) {
        return;
    }
    if (disk_check_needed_) {
        begin_disk_inspection();
        return;
    }
    if (session_->disk_state == DiskState::changed && session_->external_version &&
        session_->external_version != session_->declined_external_version && can_present_reload()) {
        const ActiveOperation operation(operation_in_progress_);
        reload();
    }
}

void CALLBACK MainWindow::read_disk_version(PTP_CALLBACK_INSTANCE, void* work) noexcept {
    const std::unique_ptr<std::packaged_task<DiskVersionResult()>> task(
        static_cast<std::packaged_task<DiskVersionResult()>*>(work));
    (*task)();
}

void MainWindow::begin_disk_inspection() {
    disk_check_needed_ = false;
    try {
        auto path = session_->path;
        auto task = std::make_unique<std::packaged_task<DiskVersionResult()>>([path] { return document::read_version(path); });
        auto result = task->get_future();
        auto* work = task.release();
        if (TrySubmitThreadpoolCallback(read_disk_version, work, nullptr)) {
            pending_disk_inspection_.emplace(DiskInspection{std::move(path), session_->version, reload_binding_, std::move(result)});
            return;
        }
        delete work;
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown could not queue the disk inspection.\n");
    }
    set_disk_state(DiskState::unavailable);
}

bool MainWindow::finish_disk_inspection() {
    if (!pending_disk_inspection_) {
        return true;
    }
    auto& pending = *pending_disk_inspection_;
    if (pending.binding != reload_binding_ || pending.path != session_->path || pending.baseline != session_->version) {
        pending_disk_inspection_.reset();
        disk_check_needed_ = true;
        return true;
    }
    if (pending.result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return false;
    }
    auto result = std::move(pending.result);
    pending_disk_inspection_.reset();
    try {
        apply_disk_version(result.get());
    } catch (const std::exception&) {
        set_disk_state(DiskState::unavailable);
    }
    return true;
}

void MainWindow::apply_disk_version(const DiskVersionResult& version) noexcept {
    if (!version && version.error().kind != document::FileErrorKind::too_large) {
        set_disk_state(DiskState::unavailable);
        return;
    }
    std::optional<document::FileVersion> external_version;
    auto state = DiskState::current;
    if (!version) {
        state = DiskState::changed;
    } else if (!*version) {
        state = DiskState::missing;
    } else if (**version != session_->version) {
        state = DiskState::changed;
        external_version = *version;
    }
    if (session_->external_version != external_version) {
        session_->external_version = external_version;
        session_->declined_external_version.reset();
    }
    set_disk_state(state);
}

void MainWindow::sync_editor_modified() {
    if (session_ && editor_ && session_->modified != editor_->modified()) {
        session_->modified = editor_->modified();
        sync_tab();
        update_title();
        update_menu();
    }
}

void MainWindow::report_file_error(const wchar_t* title, const document::FileError& error) {
    if (error.recovery_path) {
        platform::show_recovery(window_, error.message, *error.recovery_path);
    } else {
        platform::show_error(window_, title, error.message.c_str());
    }
}

} // namespace easymarkdown::app
