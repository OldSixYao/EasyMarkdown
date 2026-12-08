#pragma once

#include "app/document_format_job.h"
#include "app/document_session.h"
#include "app/document_status.h"
#include "app/window_commands.h"
#include "app/workspace_history.h"
#include "app/workspace_toolbar.h"
#include "editor/scintilla_editor.h"
#include "platform/change_monitor.h"
#include "platform/reading_positions.h"
#include "reader/markdown_reader.h"

#include <commctrl.h>
#include <shellapi.h>

#include <array>
#include <cstdint>
#include <future>
#include <memory>
#include <vector>

namespace easymarkdown::app {

class Application;

class MainWindow {
public:
    MainWindow(HINSTANCE instance, Application& application);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    [[nodiscard]] bool create() noexcept;
    void show(int show_command) const noexcept;
    void open_initial(const std::filesystem::path& path);

private:
    friend class Application;

    static constexpr UINT_PTR disk_watch_timer = 1;
    static constexpr UINT_PTR find_timer = 2;
    static constexpr UINT_PTR preview_timer = 3;
    static constexpr UINT_PTR draft_timer = 4;
    static constexpr UINT_PTR reload_timer = 5;
    static constexpr UINT_PTR formatting_timer = 6;
    static constexpr UINT_PTR outline_timer = 7;
    static constexpr UINT editor_scrolled = WM_APP + 46;

    using SourcePosition = platform::ReadingPosition;

    enum class SearchMove { keep_position, first, next, previous };

    struct SearchResults {
        std::vector<editor::TextMatch> source;
        std::string source_query;
        std::size_t rendered_count{};
        std::size_t current{reader::no_current_match};
        bool source_truncated{};
        bool stale{true};
    };

    struct OutlineHeading {
        std::wstring title;
        std::size_t source_offset;
        std::size_t block;
        unsigned level;

        [[nodiscard]] bool same_label(const OutlineHeading& other) const noexcept {
            return level == other.level && title == other.title;
        }
    };

    struct ReloadRequest {
        std::filesystem::path path;
        document::FileVersion baseline;
        std::optional<document::FileVersion> external_version;
        std::uint64_t binding;
        std::uint64_t edit_revision;
    };

    using ReloadResult = std::expected<document::DocumentSnapshot, document::FileError>;
    using ReloadTask = std::packaged_task<ReloadResult()>;

    struct PendingReload {
        ReloadRequest request;
        std::future<ReloadResult> result;
    };

    struct PendingFormatting {
        FormattingTarget target;
        FormattingJob work;
    };

    using DiskVersionResult = std::expected<std::optional<document::FileVersion>, document::FileError>;

    struct DiskInspection {
        std::filesystem::path path;
        document::FileVersion baseline;
        std::uint64_t binding;
        std::future<DiskVersionResult> result;
    };

    enum class EditTargetKind { none, scintilla, reader, input };

    struct EditTarget {
        HWND control{};
        EditTargetKind kind{};
    };

    struct EditFieldState {
        bool redo{};
        bool replaying{};
        bool composing{};
    };

    struct PendingMarkdownAction {
        HWND editor;
        std::uint64_t document;
        std::uint64_t composition;
        UINT command;
    };

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam);
    [[nodiscard]] bool create_contents() noexcept;
    [[nodiscard]] bool create_menu() noexcept;
    [[nodiscard]] EditTarget edit_target() const noexcept;
    [[nodiscard]] bool can_edit(WindowCommand command, EditTarget target) const noexcept;
    void update_edit_menu() const noexcept;
    void perform_edit_command(WindowCommand command);
    void attach_edit_field(HWND input) noexcept;
    void edit_field_changed(HWND input) noexcept;
    static LRESULT CALLBACK edit_field_proc(HWND input, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR subclass, DWORD_PTR data) noexcept;
    void dispatch_command(WPARAM wparam, LPARAM lparam);
    [[nodiscard]] bool apply_editing_action(UINT command, bool focus_editor = true);
    void finish_markdown_action(HWND editor, std::uint64_t composition);
    [[nodiscard]] std::optional<FormattingTarget> formatting_target() const noexcept;
    void start_formatting(document::FormatKind kind);
    void finish_formatting();
    void cancel_formatting() noexcept;
    void refresh_editing_toolbar();
    [[nodiscard]] bool refresh_workspace_toolbar() noexcept;
    void command(WindowCommand command);
    [[nodiscard]] bool handle_key(const MSG& message);
    [[nodiscard]] bool move_workspace_focus(HWND current, bool backwards, bool include_editor = false) const noexcept;

    void open_path(const std::filesystem::path& path);
    [[nodiscard]] bool install_document(std::filesystem::path path, document::DocumentSnapshot snapshot, bool preserve_position);
    void attach_document_history(std::optional<platform::DraftRevision> restored = std::nullopt);
    void open_from_dialog();
    void open_document_link(std::optional<reader::DocumentLink> link);
    void open_dropped_file(HDROP drop);
    [[nodiscard]] bool save(bool save_as);
    [[nodiscard]] bool write_document(std::filesystem::path target, std::optional<document::FileVersion> expected);
    [[nodiscard]] bool confirm_leave();
    void close_document();
    void toggle_edit();
    void reload();
    [[nodiscard]] bool can_present_reload() const noexcept;
    [[nodiscard]] bool matches_reload_binding(const ReloadRequest& request) const noexcept;
    static void CALLBACK read_reloaded_document(PTP_CALLBACK_INSTANCE, void* work) noexcept;
    void begin_reload(ReloadRequest request);
    void cancel_reload() noexcept;
    void finish_reload();
    void fail_reload(const ReloadRequest& request, const document::FileError& error);
    void show_external_version();
    void apply_preferences(const platform::Preferences& preferences);
    void configure_editor(editor::ScintillaEditor& editor);
    void configure_reader(reader::MarkdownReader& reader);
    void show_settings();
    void show_default_editor_settings();
    void show_about();
    void sync_status();
    void sync_tab();
    void discard_closed_draft() noexcept;
    void record_workspace_position() noexcept;
    [[nodiscard]] SourcePosition saved_position(const std::filesystem::path& path, bool rendered) const;
    void schedule_draft();
    void write_draft();
    void schedule_history_timer(WorkspaceHistory::Schedule deadline) const noexcept;
    void refresh_recent();
    void update_welcome_recents();
    void layout_welcome(RECT client, UINT dpi) noexcept;
    [[nodiscard]] bool recent_command(unsigned command);

    [[nodiscard]] HWND document_view() const noexcept;
    [[nodiscard]] SourcePosition capture_position() const noexcept;
    [[nodiscard]] SourcePosition capture_editor_position() const noexcept;
    [[nodiscard]] SourcePosition capture_reader_position() const noexcept;
    [[nodiscard]] bool reader_window_active() const noexcept;
    void refresh_reader_activity();
    void restore_position(SourcePosition position);
    [[nodiscard]] std::unique_ptr<editor::ScintillaEditor> new_editor(std::string_view source,
        std::optional<document::LineEnding> line_ending);
    [[nodiscard]] std::unique_ptr<reader::MarkdownReader> new_reader(std::string_view source, ViewMode mode,
        const std::filesystem::path& path);
    void switch_view(ViewMode mode);
    [[nodiscard]] bool transfer_to_editor();
    void request_edit();
    void refresh_workspace(SourcePosition position, bool require_active_for_focus = false);

    [[nodiscard]] ViewMode split_presentation() const noexcept;
    [[nodiscard]] bool split_active() const noexcept;
    void toggle_split();
    void start_split();
    void stop_split_refresh() noexcept;
    void schedule_split_refresh() noexcept;
    void refresh_split_preview();
    void toggle_split_synchronization();
    void sync_split_from_editor();
    void sync_split_from_reader();
    void sync_split_from_source_preview();
    void mirror_split_edit(const NMHDR& notice) noexcept;
    [[nodiscard]] HWND split_preview_view() const noexcept;
    [[nodiscard]] std::unique_ptr<editor::ScintillaEditor> make_source_preview(std::string_view source,
        std::optional<document::LineEnding> ending, const std::filesystem::path& path);
    void scroll_editor_to(std::intptr_t offset) noexcept;
    void configure_dividers() noexcept;
    void sync_preview_notice() noexcept;
    void layout_panes(RECT client, int top, UINT dpi) noexcept;
    void update_divider_drag(int x, bool commit) noexcept;
    bool cancel_divider_drag() noexcept;
    static LRESULT CALLBACK divider_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR subclass, DWORD_PTR data) noexcept;

    [[nodiscard]] bool outline_uses_source() const noexcept;
    [[nodiscard]] bool outline_available() const noexcept;
    [[nodiscard]] bool outline_visible() const noexcept;
    void create_outline_controls() noexcept;
    [[nodiscard]] std::vector<OutlineHeading> collect_outline() const;
    void rebuild_outline();
    void schedule_source_outline() noexcept;
    void refresh_source_outline();
    void toggle_outline();
    void sync_outline();
    void activate_heading();
    [[nodiscard]] std::optional<std::size_t> current_outline_row(std::size_t row);
    [[nodiscard]] HWND create_search_field(UINT_PTR id, PCWSTR label, std::size_t limit) noexcept;
    [[nodiscard]] bool create_find_controls() noexcept;
    [[nodiscard]] bool create_replace_controls() noexcept;
    void show_find();
    void show_replace();
    void apply_replacement(bool all);
    void hide_find(bool restore_focus = true);
    void update_find_visibility() const noexcept;
    void schedule_find(SearchMove move) noexcept;
    void update_search(SearchMove move);
    void collect_matches(std::wstring_view query);
    void reveal_match(SearchMove move);
    void reveal_uncounted_source_match(SearchMove move);
    void update_find_count() const;
    [[nodiscard]] int layout_find(RECT client, int top, UINT dpi) noexcept;

    [[nodiscard]] HWND add_control(PCWSTR type, PCWSTR title, DWORD style, UINT_PTR id, DWORD exstyle = 0) const noexcept;

    void start_watching();
    void check_disk_state();
    static void CALLBACK read_disk_version(PTP_CALLBACK_INSTANCE, void* work) noexcept;
    void begin_disk_inspection();
    [[nodiscard]] bool finish_disk_inspection();
    void apply_disk_version(const DiskVersionResult& version) noexcept;
    void set_disk_state(DiskState state) noexcept;
    void sync_editor_modified();
    void update_menu() noexcept;
    void update_title() const;
    void update_font() noexcept;
    void layout() noexcept;
    void paint_workspace(HDC dc) const noexcept;
    [[nodiscard]] HBRUSH color_workspace_control(UINT message, HDC dc, HWND control) const noexcept;
    [[nodiscard]] std::optional<LRESULT> draw_workspace_button(const NMHDR& notice) const noexcept;
    void draw_outline_item(const DRAWITEMSTRUCT& item) const noexcept;
    void report_file_error(const wchar_t* title, const document::FileError& error);

    HINSTANCE instance_;
    Application& application_;
    HWND window_{};
    HWND tab_origin_{};
    HWND open_button_{};
    HWND welcome_title_{};
    HWND welcome_hint_{};
    HWND welcome_recent_label_{};
    std::array<HWND, 4> welcome_recent_buttons_{};
    HWND change_notice_{};
    HWND reload_button_{};
    HWND external_version_button_{};
    HWND external_save_as_button_{};
    HWND editing_toolbar_{};
    HWND outline_{};
    HWND outline_label_{};
    HWND split_divider_{};
    HWND outline_divider_{};
    struct DividerDrag {
        HWND divider{};
        HWND guide{};
        int grab_offset{};
    } divider_drag_;
    HWND preview_notice_{};
    HWND find_input_{};
    HWND find_previous_{};
    HWND find_next_{};
    HWND find_count_{};
    HWND find_close_{};
    HWND find_replace_{};
    HWND replace_input_{};
    HWND replace_one_{};
    HWND replace_all_{};
    HWND workspace_tooltip_{};
    HMENU file_menu_{};
    HMENU edit_menu_{};
    HMENU document_menu_{};
    HMENU recent_menu_{};
    HMENU window_menu_{};
    HACCEL accelerators_{};
    HFONT font_{};
    HFONT label_font_{};
    HFONT welcome_font_{};
    RECT welcome_icon_{};
    RECT sidebar_bounds_{};
    RECT find_frame_{};
    RECT replace_frame_{};
    int toolbar_bottom_{};
    int panes_top_{};
    bool operation_in_progress_{};
    bool external_preview_open_{};
    bool disk_check_needed_{};
    bool outline_enabled_{true};
    bool source_outline_pending_{};
    bool find_visible_{};
    bool replace_visible_{};
    EditFieldState find_edit_state_;
    EditFieldState replace_edit_state_;
    bool dark_{};
    bool window_active_{};
    bool tab_attached_{};
    bool source_preview_stale_{};
    bool split_sync_{true};
    bool split_preview_pending_{};
    float split_fraction_{0.5F};
    int outline_width_{208};
    std::optional<std::intptr_t> split_editor_anchor_;
    SearchMove pending_find_move_{SearchMove::keep_position};
    std::optional<DocumentSession> session_;
    std::uint64_t reload_binding_{};
    std::uint64_t edit_revision_{};
    std::optional<PendingFormatting> pending_formatting_;
    std::optional<PendingMarkdownAction> pending_markdown_action_;
    std::optional<PendingReload> pending_reload_;
    std::optional<DiskInspection> pending_disk_inspection_;
    std::unique_ptr<editor::ScintillaEditor> editor_;
    std::unique_ptr<editor::ScintillaEditor> source_preview_;
    std::unique_ptr<reader::MarkdownReader> reader_;
    std::vector<OutlineHeading> headings_;
    SearchResults search_;
    platform::ChangeMonitor monitor_;
    DocumentStatus status_;
    WorkspaceToolbar workspace_toolbar_;
    std::optional<WorkspaceHistory> history_;
    std::optional<platform::ReadingPositions> positions_;
    std::vector<std::filesystem::path> recent_paths_;
    std::optional<std::intptr_t> split_preview_anchor_;
};

} // namespace easymarkdown::app
