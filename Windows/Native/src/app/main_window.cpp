#include "app/main_window.h"
#include "app/application.h"
#include "app/editing_toolbar.h"
#include "editor/workspace_edit.h"
#include "platform/dialogs.h"
#include "platform/localization.h"
#include "platform/window_theme.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace easymarkdown::app {
namespace {

using platform::tr;

constexpr wchar_t window_class_name[] = L"EasyMarkdown.Native";
constexpr wchar_t application_name[] = L"EasyMarkdown";
constexpr int application_icon_id = 101;
constexpr UINT deferred_editor_update = WM_APP + 1;
constexpr UINT deferred_undo_trim = WM_APP + 2;

constexpr WORD command_id(WindowCommand value) noexcept {
    return static_cast<WORD>(value);
}

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

bool add_command(HMENU menu, WindowCommand command, PCWSTR title) noexcept {
    return AppendMenuW(menu, MF_STRING, command_id(command), tr(title)) != FALSE;
}

void set_enabled(HMENU menu, WindowCommand command, bool enabled) noexcept {
    EnableMenuItem(menu, command_id(command), MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
}

document::MarkdownEditingLanguage editing_language(platform::AppLanguage language) noexcept {
    switch (language) {
    case platform::AppLanguage::english: return document::MarkdownEditingLanguage::english;
    case platform::AppLanguage::traditional_chinese: return document::MarkdownEditingLanguage::traditional_chinese;
    default: return document::MarkdownEditingLanguage::simplified_chinese;
    }
}

} // namespace

MainWindow::MainWindow(HINSTANCE instance, Application& application) : instance_(instance), application_(application) {
    if (!application_.data_directory().empty()) {
        history_.emplace(application_.data_directory());
        positions_.emplace(application_.data_directory());
    }
}

MainWindow::~MainWindow() {
    if (window_) {
        DestroyWindow(window_);
    }
    if (accelerators_) {
        DestroyAcceleratorTable(accelerators_);
    }
    if (font_) {
        DeleteObject(font_);
    }
}

bool MainWindow::create() noexcept {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &MainWindow::window_proc;
    window_class.hInstance = instance_;
    window_class.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(application_icon_id));
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    window_class.lpszClassName = window_class_name;
    if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    const UINT dpi = GetDpiForSystem();
    return CreateWindowExW(0, window_class_name, application_name, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, scale(900, dpi), scale(660, dpi), nullptr, nullptr, instance_, this) != nullptr;
}

void MainWindow::show(int show_command) const noexcept {
    ShowWindow(window_, show_command);
}

bool MainWindow::handle_key(const MSG& message) {
    const bool readonly_editor = editor_ && message.hwnd == editor_->handle() && editor_->read_only();
    const bool repeated = (static_cast<ULONG_PTR>(message.lParam) & (1ULL << 30)) != 0;
    if (readonly_editor && message.message == WM_CHAR && message.wParam > L' ' && message.wParam != 127) {
        if (!repeated) {
            PostMessageW(window_, reader::edit_requested, 0, reinterpret_cast<LPARAM>(message.hwnd));
        }
        return true;
    }
    if (message.message != WM_KEYDOWN || GetKeyState(VK_MENU) < 0) {
        return false;
    }
    const bool control = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    const auto key = message.wParam;
    if (!control && (key == VK_ESCAPE || key == VK_RETURN || key == VK_TAB) &&
        ((message.hwnd == find_input_ && find_edit_state_.composing) ||
         (message.hwnd == replace_input_ && replace_edit_state_.composing) ||
         (editor_ && message.hwnd == editor_->handle() && editor_->composing()))) {
        return false;
    }
    if (!control && key == VK_ESCAPE && cancel_divider_drag()) {
        return true;
    }
    if (control && (message.hwnd == find_input_ || message.hwnd == replace_input_) && (key == 'Z' || key == 'Y')) {
        command(key == 'Y' || shift ? WindowCommand::redo : WindowCommand::undo);
        return true;
    }
    if (!control && key == VK_ESCAPE && find_visible_) {
        PostMessageW(window_, WM_COMMAND, command_id(WindowCommand::close_find), 0);
        return true;
    }
    if (!control && key == VK_RETURN && find_visible_ && message.hwnd == find_input_) {
        PostMessageW(window_, WM_COMMAND,
            command_id(shift ? WindowCommand::find_previous : WindowCommand::find_next), 0);
        return true;
    }
    if (!control && key == VK_RETURN && replace_visible_ && message.hwnd == replace_input_) {
        PostMessageW(window_, WM_COMMAND, command_id(WindowCommand::replace_one), 0);
        return true;
    }
    if (!control && key == VK_RETURN &&
        workspace_toolbar_.command(message.hwnd, static_cast<unsigned>(GetDlgCtrlID(message.hwnd)))) {
        if (!repeated) {
            PostMessageW(message.hwnd, BM_CLICK, 0, 0);
        }
        return true;
    }
    if (!control && key == VK_TAB) {
        if (reader_ && message.hwnd == reader_->handle() && reader_->tab_action(shift)) {
            return true;
        }
        if (move_workspace_focus(message.hwnd, shift)) {
            return true;
        }
    }
    if (!control && key == VK_F6 && move_workspace_focus(message.hwnd, shift, true)) {
        return true;
    }
    if (!control && !shift && key == VK_RETURN && !session_ &&
        (message.hwnd == open_button_ || std::ranges::contains(welcome_recent_buttons_, message.hwnd))) {
        PostMessageW(message.hwnd, BM_CLICK, 0, 0);
        return true;
    }
    if (!readonly_editor) {
        return false;
    }
    if (!control && key == VK_SPACE) {
        SendMessageW(editor_->handle(), WM_VSCROLL, shift ? SB_PAGEUP : SB_PAGEDOWN, 0);
        return true;
    }
    const bool attempts_edit = control ? key == 'V' || key == 'X' : key == VK_RETURN || key == VK_BACK || key == VK_DELETE;
    if (attempts_edit && !repeated) {
        PostMessageW(window_, reader::edit_requested, 0, reinterpret_cast<LPARAM>(message.hwnd));
    }
    return attempts_edit;
}

LRESULT CALLBACK MainWindow::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto& creation = *reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<MainWindow*>(creation.lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->window_ = nullptr;
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        return self->dispatch(message, wparam, lparam);
    } catch (...) {
        if (message == WM_CREATE) {
            return -1;
        }
        platform::show_error(window, tr(L"操作失败"), tr(L"应用无法完成本次操作。"));
        return 0;
    }
}

LRESULT MainWindow::dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE:
        return create_contents() ? 0 : -1;
    case WM_COMMAND:
        dispatch_command(wparam, lparam);
        return 0;
    case WM_INITMENUPOPUP:
        if (edit_menu_ && reinterpret_cast<HMENU>(wparam) == edit_menu_) {
            update_edit_menu();
        } else if (recent_menu_ && reinterpret_cast<HMENU>(wparam) == recent_menu_) {
            refresh_recent();
        }
        break;
    case WM_CLOSE:
        command(WindowCommand::exit);
        return 0;
    case WM_QUERYENDSESSION:
        return !session_ || !session_->modified;
    case WM_CANCELMODE:
        cancel_divider_drag();
        break;
    case WM_DESTROY:
        cancel_divider_drag();
        DragAcceptFiles(window_, FALSE);
        cancel_formatting();
        monitor_.close();
        editor_.reset();
        reader_.reset();
        source_preview_.reset();
        application_.window_destroyed(window_);
        return 0;
    case WM_DROPFILES:
        open_dropped_file(reinterpret_cast<HDROP>(wparam));
        return 0;
    case WM_TIMER:
        if (wparam == disk_watch_timer) {
            check_disk_state();
            return 0;
        }
        if (wparam == find_timer) {
            update_search(pending_find_move_);
            return 0;
        }
        if (wparam == preview_timer) {
            refresh_split_preview();
            return 0;
        }
        if (wparam == draft_timer) {
            write_draft();
            return 0;
        }
        if (wparam == reload_timer) {
            finish_reload();
            return 0;
        }
        if (wparam == formatting_timer) {
            finish_formatting();
            return 0;
        }
        break;
    case WM_SETFOCUS:
        SetFocus(session_ ? document_view() : open_button_);
        return 0;
    case WM_ACTIVATE:
        window_active_ = LOWORD(wparam) != WA_INACTIVE;
        if (!window_active_) cancel_divider_drag();
        refresh_reader_activity();
        if (window_active_) {
            application_.set_updates_owner(window_);
            if (session_) {
                disk_check_needed_ = true;
                application_.tabs().note_activation(window_);
            } else if (recent_menu_) {
                refresh_recent();
            }
        }
        break;
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) {
            layout();
        } else {
            cancel_divider_drag();
        }
        refresh_reader_activity();
        return 0;
    case WM_WINDOWPOSCHANGED: {
        const auto flags = reinterpret_cast<const WINDOWPOS*>(lparam)->flags;
        if ((flags & SWP_HIDEWINDOW) != 0) cancel_divider_drag();
        if ((flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0) {
            refresh_reader_activity();
        }
        break;
    }
    case WM_DPICHANGED: {
        const auto& suggested = *reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(window_, nullptr, suggested.left, suggested.top, suggested.right - suggested.left,
            suggested.bottom - suggested.top, SWP_NOACTIVATE | SWP_NOZORDER);
        update_font();
        layout();
        PostMessageW(window_, deferred_editor_update, 0, 0);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        const UINT dpi = GetDpiForWindow(window_);
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lparam);
        limits.ptMinTrackSize = {scale(480, dpi), scale(300, dpi)};
        return 0;
    }
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
    case WM_SETTINGCHANGE:
        apply_preferences(application_.preferences());
        break;
    case WM_CTLCOLORSTATIC:
        if (workspace_toolbar_.is_status(reinterpret_cast<HWND>(lparam))) {
            const auto dc = reinterpret_cast<HDC>(wparam);
            HIGHCONTRASTW contrast{sizeof(contrast)};
            const bool high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                (contrast.dwFlags & HCF_HIGHCONTRASTON);
            const COLORREF background = GetSysColor(COLOR_WINDOW);
            const bool bright_background = GetRValue(background) + GetGValue(background) + GetBValue(background) >= 600;
            SetTextColor(dc, !high_contrast && bright_background ? RGB(143, 63, 12) : GetSysColor(COLOR_WINDOWTEXT));
            SetBkColor(dc, background);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        if (reinterpret_cast<HWND>(lparam) == change_notice_ || reinterpret_cast<HWND>(lparam) == find_count_) {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        break;
    case WM_NOTIFY: {
        const auto* notice = reinterpret_cast<const NMHDR*>(lparam);
        if (notice) {
            if (const auto draw = handle_editing_toolbar_draw(*notice)) return *draw;
        }
        if (notice && handle_editing_toolbar_menu(window_, *notice)) {
            return TBDDRET_DEFAULT;
        }
        if (editor_ && notice && notice->hwndFrom == editor_->handle()) {
            status_.on_editor_notification(*notice);
            mirror_split_edit(*notice);
            switch (editor_->on_notification(*notice)) {
            case editor::EditorEvent::save_point:
                sync_editor_modified();
                schedule_draft();
                break;
            case editor::EditorEvent::content_changed:
                ++edit_revision_;
                cancel_formatting();
                schedule_find(SearchMove::keep_position);
                schedule_split_refresh();
                schedule_draft();
                break;
            case editor::EditorEvent::trim_undo:
                ++edit_revision_;
                cancel_formatting();
                schedule_find(SearchMove::keep_position);
                schedule_split_refresh();
                schedule_draft();
                PostMessageW(window_, deferred_undo_trim, 0, reinterpret_cast<LPARAM>(notice->hwndFrom));
                break;
            case editor::EditorEvent::edit_requested:
                PostMessageW(window_, reader::edit_requested, 0, reinterpret_cast<LPARAM>(notice->hwndFrom));
                break;
            case editor::EditorEvent::scrolled:
                if (split_active() && split_sync_) {
                    PostMessageW(window_, editor_scrolled, 0, reinterpret_cast<LPARAM>(notice->hwndFrom));
                }
                break;
            case editor::EditorEvent::none: break;
            }
        } else if (source_preview_ && notice && notice->hwndFrom == source_preview_->handle()) {
            if (source_preview_->on_notification(*notice) == editor::EditorEvent::scrolled && split_sync_) {
                PostMessageW(window_, editor_scrolled, 0, reinterpret_cast<LPARAM>(notice->hwndFrom));
            }
        }
        return 0;
    }
    case reader::active_block_changed:
        if (reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam)) {
            sync_outline();
        }
        return 0;
    case reader::reader_structure_changed:
        if (reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam)) {
            rebuild_outline();
            configure_dividers();
            layout();
            sync_outline();
            schedule_find(SearchMove::keep_position);
            update_menu();
        }
        return 0;
    case reader::edit_requested:
        if (document_view() == reinterpret_cast<HWND>(lparam) ||
            (reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam))) {
            command(WindowCommand::request_edit);
        }
        return 0;
    case editor::composition_ended:
        finish_markdown_action(reinterpret_cast<HWND>(lparam), wparam);
        return 0;
    case reader::reader_scrolled:
        if (reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam)) {
            sync_split_from_reader();
        }
        return 0;
    case reader::document_link_requested:
        if (!operation_in_progress_ && reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam)) {
            open_document_link(reader_->take_document_link());
        }
        return 0;
    case reader::selection_changed_message:
        if (reader_ && reader_->handle() == reinterpret_cast<HWND>(lparam) &&
            (!split_active() || GetFocus() == reader_->handle())) {
            status_.show_rendered_selection(reader_->selected_text());
        }
        return 0;
    case document_status_refresh:
        status_.refresh_editor();
        return 0;
    case document_tabs_changed:
        layout();
        update_menu();
        return 0;
    case editor_scrolled:
        if (editor_ && editor_->handle() == reinterpret_cast<HWND>(lparam)) {
            sync_split_from_editor();
        } else if (source_preview_ && source_preview_->handle() == reinterpret_cast<HWND>(lparam)) {
            sync_split_from_source_preview();
        }
        return 0;
    case deferred_undo_trim:
        if (editor_ && editor_->handle() == reinterpret_cast<HWND>(lparam)) {
            editor_->trim_undo();
            sync_editor_modified();
        }
        return 0;
    case deferred_editor_update:
        if (editor_) {
            editor_->update_margin();
        }
        return 0;
    }
    return DefWindowProcW(window_, message, wparam, lparam);
}

void MainWindow::dispatch_command(WPARAM wparam, LPARAM lparam) {
    if (application_.choosing_exit() || (lparam == 0 && recent_command(LOWORD(wparam)))) {
        return;
    }
    if (apply_editing_action(LOWORD(wparam))) {
        return;
    }
    if (lparam == 0) {
        command(static_cast<WindowCommand>(LOWORD(wparam)));
        return;
    }
    const HWND control = reinterpret_cast<HWND>(lparam);
    if (HIWORD(wparam) == BN_CLICKED) {
        if (const auto action = workspace_toolbar_.command(control, LOWORD(wparam))) {
            const bool had_focus = GetFocus() == control;
            if (*action == WindowCommand::find && find_visible_) {
                command(WindowCommand::close_find);
            } else {
                command(*action);
            }
            if (had_focus && !IsWindowEnabled(control) && (!GetFocus() || GetFocus() == control)) {
                SetFocus(document_view());
            }
            return;
        }
    }
    if (control == outline_ && HIWORD(wparam) == LBN_SELCHANGE) {
        activate_heading();
    } else if ((control == find_input_ || control == replace_input_) && HIWORD(wparam) == EN_CHANGE) {
        edit_field_changed(control);
        if (control == find_input_) {
            schedule_find(SearchMove::first);
        }
    } else if (HIWORD(wparam) == BN_CLICKED) {
        if (!session_ && LOWORD(wparam) >= first_welcome_recent_id &&
            LOWORD(wparam) - first_welcome_recent_id < static_cast<int>(welcome_recent_buttons_.size())) {
            static_cast<void>(recent_command(first_recent_id + LOWORD(wparam) - first_welcome_recent_id));
            return;
        }
        switch (LOWORD(wparam)) {
        case open_button_id: command(WindowCommand::open); break;
        case reload_button_id: command(WindowCommand::reload); break;
        case external_version_id: command(WindowCommand::external_version); break;
        case external_save_as_id: command(WindowCommand::save_as); break;
        case find_previous_id: command(WindowCommand::find_previous); break;
        case find_next_id: command(WindowCommand::find_next); break;
        case find_close_id: command(WindowCommand::close_find); break;
        case find_replace_id: command(WindowCommand::find_replace); break;
        case replace_one_id: command(WindowCommand::replace_one); break;
        case replace_all_id: command(WindowCommand::replace_all); break;
        }
    }
}

bool MainWindow::apply_editing_action(UINT command, bool focus_editor) {
    if (!session_ || !editor_ || !is_editable(session_->mode) || operation_in_progress_) {
        return false;
    }
    if (const auto action = markdown_action(command); action && session_->markdown) {
        if (editor_->composing()) {
            pending_markdown_action_ = PendingMarkdownAction{editor_->handle(), reload_binding_, editor_->composition_generation(), command};
            editor_->request_composition_completion();
            return true;
        }
        pending_markdown_action_.reset();
        static_cast<void>(editor::apply_markdown(editor_->handle(), action->command, action->heading_level,
                session_->format.line_ending, editing_language(application_.language())));
    } else if (command == format_document_id) {
        const auto kind = document::formatting_kind(session_->path);
        if (!kind) {
            return false;
        }
        start_formatting(*kind);
        return true;
    } else {
        return false;
    }
    if (focus_editor) SetFocus(editor_->handle());
    return true;
}

void MainWindow::finish_markdown_action(HWND editor, std::uint64_t composition) {
    if (!pending_markdown_action_ || pending_markdown_action_->editor != editor ||
        composition < pending_markdown_action_->composition) return;
    const auto pending = *std::exchange(pending_markdown_action_, std::nullopt);
    if (pending.document != reload_binding_ || pending.composition != composition ||
        !editor_ || editor_->handle() != editor || editor_->composition_generation() != composition ||
        editor_->composing() || !IsWindowVisible(window_) || !IsWindowEnabled(window_) || application_.choosing_exit()) return;
    static_cast<void>(apply_editing_action(pending.command, false));
}

void MainWindow::refresh_editing_toolbar() {
    if (pending_formatting_ && !formatting_still_current(pending_formatting_->target, formatting_target())) {
        cancel_formatting();
    }
    if (!session_ || !is_editable(session_->mode)) {
        show_editing_toolbar(editing_toolbar_, false, false);
        return;
    }
    const bool markdown = session_->markdown;
    const bool can_format = document::formatting_kind(session_->path).has_value();
    if ((markdown || can_format) && !editing_toolbar_) {
        editing_toolbar_ = create_editing_toolbar(window_, instance_);
    }
    show_editing_toolbar(editing_toolbar_, markdown, can_format);
}

bool MainWindow::refresh_workspace_toolbar() noexcept {
    return workspace_toolbar_.update(window_, instance_, {
        .document = session_.has_value(),
        .markdown = session_ && session_->markdown,
        .outline_available = reader_ && !headings_.empty(),
        .outline_visible = outline_visible(),
        .find_visible = find_visible_,
        .editing = session_ && is_editable(session_->mode),
        .split = split_active(),
        .split_available = split_preview_view() != nullptr,
        .synchronize = split_sync_,
        .modified = session_ && session_->modified,
    }, font_);
}

HWND MainWindow::add_control(PCWSTR type, PCWSTR title, DWORD style, UINT_PTR id, DWORD exstyle) const noexcept {
    const auto control = CreateWindowExW(exstyle, type, title, WS_CHILD | style, 0, 0, 0, 0, window_,
        reinterpret_cast<HMENU>(id), instance_, nullptr);
    platform::apply_control_theme(control);
    return control;
}

bool MainWindow::create_contents() noexcept {
    open_button_ = add_control(L"BUTTON", tr(L"打开文件…"), WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        open_button_id);
    if (!open_button_ || !create_menu()) {
        return false;
    }
    ACCEL entries[]{
        {FVIRTKEY | FCONTROL, 'O', command_id(WindowCommand::open)},
        {FVIRTKEY | FCONTROL, 'N', command_id(WindowCommand::welcome)},
        {FVIRTKEY | FCONTROL, 'S', command_id(WindowCommand::save)},
        {FVIRTKEY | FCONTROL | FSHIFT, 'S', command_id(WindowCommand::save_as)},
        {FVIRTKEY | FCONTROL, 'W', command_id(WindowCommand::close_document)},
        {FVIRTKEY | FCONTROL, 'E', command_id(WindowCommand::toggle_edit)},
        {FVIRTKEY | FCONTROL | FSHIFT, 'E', command_id(WindowCommand::toggle_split)},
        {FVIRTKEY | FCONTROL, 'R', command_id(WindowCommand::reload)},
        {FVIRTKEY | FCONTROL | FSHIFT, 'O', command_id(WindowCommand::toggle_outline)},
        {FVIRTKEY | FCONTROL, 'F', command_id(WindowCommand::find)},
        {FVIRTKEY | FCONTROL, 'H', command_id(WindowCommand::find_replace)},
        {FVIRTKEY, VK_F3, command_id(WindowCommand::find_next)},
        {FVIRTKEY | FSHIFT, VK_F3, command_id(WindowCommand::find_previous)},
        {FVIRTKEY | FCONTROL, VK_TAB, command_id(WindowCommand::next_tab)},
        {FVIRTKEY | FCONTROL | FSHIFT, VK_TAB, command_id(WindowCommand::previous_tab)},
        {FVIRTKEY | FCONTROL, VK_OEM_COMMA, command_id(WindowCommand::settings)},
    };
    accelerators_ = CreateAcceleratorTableW(entries, static_cast<int>(std::size(entries)));
    if (!accelerators_) {
        return false;
    }
    DragAcceptFiles(window_, TRUE);
    update_font();
    apply_preferences(application_.preferences());
    update_menu();
    layout();
    return true;
}

bool MainWindow::create_menu() noexcept {
    using Menu = std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&DestroyMenu)>;
    Menu root(CreateMenu(), &DestroyMenu);
    Menu file(CreatePopupMenu(), &DestroyMenu);
    Menu edit(CreatePopupMenu(), &DestroyMenu);
    Menu recent(CreatePopupMenu(), &DestroyMenu);
    Menu document(CreatePopupMenu(), &DestroyMenu);
    Menu windows(CreatePopupMenu(), &DestroyMenu);
    if (!root || !file || !edit || !recent || !document || !windows ||
        !add_command(file.get(), WindowCommand::open, L"打开…(&O)\tCtrl+O") ||
        !add_command(file.get(), WindowCommand::new_tab, L"新建标签…")) {
        return false;
    }
    if (history_) {
        if (!AppendMenuW(recent.get(), MF_STRING | MF_GRAYED, 0, tr(L"无最近文件")) ||
            !AppendMenuW(file.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(recent.get()), tr(L"最近打开"))) {
            return false;
        }
        recent_menu_ = recent.release();
    }
    if (!add_command(file.get(), WindowCommand::save, L"保存(&S)\tCtrl+S") ||
        !add_command(file.get(), WindowCommand::save_as, L"另存为…(&A)\tCtrl+Shift+S") ||
        !add_command(file.get(), WindowCommand::close_document, L"关闭文档(&W)\tCtrl+W") ||
        !add_command(file.get(), WindowCommand::welcome, L"起始窗口\tCtrl+N") ||
        !AppendMenuW(file.get(), MF_SEPARATOR, 0, nullptr) ||
        !add_command(file.get(), WindowCommand::settings, L"设置…\tCtrl+,") ||
        !add_command(file.get(), WindowCommand::default_editor, L"默认编辑器…") ||
        !add_command(file.get(), WindowCommand::check_updates, L"检查更新…") ||
        !add_command(file.get(), WindowCommand::about, L"关于 EasyMarkdown") ||
        !add_command(file.get(), WindowCommand::exit_all, L"退出(&X)") ||
        !add_command(edit.get(), WindowCommand::undo, L"撤销\tCtrl+Z") ||
        !add_command(edit.get(), WindowCommand::redo, L"重做\tCtrl+Y") ||
        !AppendMenuW(edit.get(), MF_SEPARATOR, 0, nullptr) ||
        !add_command(edit.get(), WindowCommand::cut, L"剪切\tCtrl+X") ||
        !add_command(edit.get(), WindowCommand::copy, L"复制\tCtrl+C") ||
        !add_command(edit.get(), WindowCommand::paste, L"粘贴\tCtrl+V") ||
        !add_command(edit.get(), WindowCommand::select_all, L"全选\tCtrl+A") ||
        !AppendMenuW(edit.get(), MF_SEPARATOR, 0, nullptr) ||
        !add_command(edit.get(), WindowCommand::find, L"查找(&F)\tCtrl+F") ||
        !add_command(edit.get(), WindowCommand::find_next, L"下一个\tF3") ||
        !add_command(edit.get(), WindowCommand::find_previous, L"上一个\tShift+F3") ||
        !add_command(edit.get(), WindowCommand::find_replace, L"查找并替换\tCtrl+H") ||
        !add_command(document.get(), WindowCommand::read, L"阅读") ||
        !add_command(document.get(), WindowCommand::full, L"完整排版") ||
        !add_command(document.get(), WindowCommand::source, L"原文") ||
        !add_command(document.get(), WindowCommand::toggle_edit, L"进入编辑(&E)\tCtrl+E") ||
        !add_command(document.get(), WindowCommand::toggle_split, L"分栏预览\tCtrl+Shift+E") ||
        !add_command(document.get(), WindowCommand::synchronize_split, L"同步滚动") ||
        !AppendMenuW(document.get(), MF_SEPARATOR, 0, nullptr) ||
        !add_command(document.get(), WindowCommand::toggle_outline, L"文档大纲\tCtrl+Shift+O") ||
        !AppendMenuW(document.get(), MF_SEPARATOR, 0, nullptr) ||
        !add_command(document.get(), WindowCommand::external_version, L"查看外部版本") ||
        !add_command(document.get(), WindowCommand::reload, L"重新加载(&R)\tCtrl+R") ||
        !add_command(windows.get(), WindowCommand::next_tab, L"下一个标签\tCtrl+Tab") ||
        !add_command(windows.get(), WindowCommand::previous_tab, L"上一个标签\tCtrl+Shift+Tab") ||
        !add_command(windows.get(), WindowCommand::detach_tab, L"将标签移到新窗口")) {
        return false;
    }
    if (!AppendMenuW(root.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(file.get()), tr(L"文件(&F)"))) {
        return false;
    }
    file_menu_ = file.release();
    if (!AppendMenuW(root.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(edit.get()), tr(L"编辑(&E)"))) {
        return false;
    }
    edit_menu_ = edit.release();
    if (!AppendMenuW(root.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(document.get()), tr(L"文档(&D)"))) {
        return false;
    }
    document_menu_ = document.release();
    if (!AppendMenuW(root.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(windows.get()), tr(L"窗口(&W)"))) {
        return false;
    }
    window_menu_ = windows.release();
    if (!SetMenu(window_, root.get())) {
        return false;
    }
    static_cast<void>(root.release());
    return true;
}

void MainWindow::update_menu() noexcept {
    const bool has_document = session_.has_value();
    set_enabled(file_menu_, WindowCommand::new_tab, application_.tabs().enabled());
    set_enabled(file_menu_, WindowCommand::save, has_document && session_->modified);
    set_enabled(file_menu_, WindowCommand::save_as, has_document);
    set_enabled(file_menu_, WindowCommand::close_document, has_document);
    set_enabled(document_menu_, WindowCommand::toggle_edit, has_document);
    set_enabled(document_menu_, WindowCommand::reload, has_document);
    set_enabled(document_menu_, WindowCommand::external_version, has_document && session_->disk_state == DiskState::changed);
    set_enabled(document_menu_, WindowCommand::read, has_document && session_->markdown);
    set_enabled(document_menu_, WindowCommand::full, has_document && session_->markdown);
    set_enabled(document_menu_, WindowCommand::source, has_document);
    set_enabled(document_menu_, WindowCommand::toggle_outline, reader_ && !headings_.empty());
    set_enabled(document_menu_, WindowCommand::toggle_split, has_document);
    set_enabled(document_menu_, WindowCommand::synchronize_split, split_active() && split_preview_view());
    const bool multiple_tabs = application_.tabs().has_multiple_tabs(window_);
    set_enabled(window_menu_, WindowCommand::next_tab, multiple_tabs);
    set_enabled(window_menu_, WindowCommand::previous_tab, multiple_tabs);
    set_enabled(window_menu_, WindowCommand::detach_tab, multiple_tabs);

    const auto mode = session_ ? session_->mode : ViewMode::edit;
    const auto checked = [this](WindowCommand item, bool is_checked) {
        CheckMenuItem(document_menu_, command_id(item), MF_BYCOMMAND | (is_checked ? MF_CHECKED : MF_UNCHECKED));
    };
    checked(WindowCommand::read, mode == ViewMode::read);
    checked(WindowCommand::full, mode == ViewMode::full);
    checked(WindowCommand::source, mode == ViewMode::source);
    checked(WindowCommand::toggle_split, split_active());
    checked(WindowCommand::synchronize_split, split_active() && split_sync_);
    checked(WindowCommand::toggle_outline, outline_visible());

    MENUITEMINFOW item{};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_STRING;
    const auto label = !session_ || !is_editable(mode) ? L"进入编辑(&E)\tCtrl+E" : L"完成(&E)\tCtrl+E";
    item.dwTypeData = const_cast<PWSTR>(tr(label));
    SetMenuItemInfoW(document_menu_, command_id(WindowCommand::toggle_edit), FALSE, &item);
    DrawMenuBar(window_);
    if (refresh_workspace_toolbar()) {
        layout();
    }
}

void MainWindow::update_title() const {
    if (!session_) {
        SetWindowTextW(window_, application_name);
        return;
    }
    std::wstring title = session_->modified ? L"* " : L"";
    title.append(session_->path.filename().native()).append(L" — ").append(application_name);
    SetWindowTextW(window_, title.c_str());
}

void MainWindow::update_font() noexcept {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, GetDpiForWindow(window_))) {
        return;
    }
    const HFONT next_font = CreateFontIndirectW(&metrics.lfMessageFont);
    if (!next_font) {
        return;
    }
    for (const HWND control : {open_button_, change_notice_, reload_button_, external_version_button_, external_save_as_button_,
            outline_, preview_notice_, find_input_, find_previous_,
            find_next_, find_count_, find_close_, find_replace_, replace_input_, replace_one_, replace_all_}) {
        if (control) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(next_font), TRUE);
        }
    }
    status_.set_font(next_font);
    workspace_toolbar_.set_font(next_font);
    for (const HWND button : welcome_recent_buttons_) if (button) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(next_font), TRUE);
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
    if (!session_) {
        layout_welcome(client, dpi);
        return;
    }
    for (const HWND button : welcome_recent_buttons_) if (button) ShowWindow(button, SW_HIDE);
    const int status_height = status_.layout(client, dpi);
    client.bottom = std::max<LONG>(0, client.bottom - status_height);
    int top = tab_attached_ ? application_.tabs().layout(window_, client, 0, dpi) : 0;
    top = workspace_toolbar_.layout(client, top, dpi);
    if (session_->disk_state != DiskState::current && change_notice_) {
        const int inset = scale(10, dpi);
        const int button_width = scale(application_.language() == platform::AppLanguage::english ? 124 : 104, dpi);
        const int button_height = scale(27, dpi);
        const bool changed = session_->disk_state == DiskState::changed;
        const int available = static_cast<int>(client.right);
        const int buttons_width = changed ? 3 * button_width + 2 * inset : button_width;
        const bool stacked = available < buttons_width + scale(180, dpi);
        const int notice_height = scale(stacked ? 28 : 42, dpi);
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
    layout_panes(client, top, dpi);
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
