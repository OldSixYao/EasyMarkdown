#include "app/main_window.h"

#include <Scintilla.h>

namespace easymarkdown::app {
namespace {

using enum WindowCommand;

constexpr UINT_PTR history_subclass = 1;
constexpr WindowCommand text_commands[]{undo, redo, cut, copy, paste, select_all};
constexpr WindowCommand find_commands[]{find, find_next, find_previous, find_replace};

LRESULT send(HWND control, UINT message, WPARAM first = 0, LPARAM second = 0) noexcept {
    return SendMessageW(control, message, first, second);
}

void enable_command(HMENU menu, WindowCommand command, bool enabled) noexcept {
    EnableMenuItem(menu, static_cast<UINT>(command), MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
}

bool scintilla_allows(WindowCommand command, HWND control) noexcept {
    const bool writable = !send(control, SCI_GETREADONLY);
    switch (command) {
    case undo: return writable && send(control, SCI_CANUNDO);
    case redo: return writable && send(control, SCI_CANREDO);
    case cut: return writable && !send(control, SCI_GETSELECTIONEMPTY);
    case copy: return !send(control, SCI_GETSELECTIONEMPTY);
    case paste: return writable && send(control, SCI_CANPASTE);
    case select_all: return send(control, SCI_GETLENGTH) > 0;
    default: return false;
    }
}

bool input_allows(WindowCommand command, HWND control, bool can_replay) noexcept {
    const bool writable = (GetWindowLongPtrW(control, GWL_STYLE) & ES_READONLY) == 0;
    switch (command) {
    case undo: return writable && !can_replay && send(control, EM_CANUNDO);
    case redo: return writable && can_replay && send(control, EM_CANUNDO);
    case cut:
    case copy: {
        DWORD first{}, last{};
        send(control, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
        return first != last && (command == copy || writable);
    }
    case paste: return writable && IsClipboardFormatAvailable(CF_UNICODETEXT);
    case select_all: return GetWindowTextLengthW(control) > 0;
    default: return false;
    }
}

} // namespace

MainWindow::EditTarget MainWindow::edit_target() const noexcept {
    const auto identify = [this](HWND control) -> EditTarget {
        if (!control || !IsWindowVisible(control) || !IsWindowEnabled(control)) {
            return {};
        }
        if ((control == find_input_ && find_visible_) || (control == replace_input_ && replace_visible_)) {
            return {control, EditTargetKind::input};
        }
        if ((editor_ && control == editor_->handle()) || (source_preview_ && control == source_preview_->handle())) {
            return {control, EditTargetKind::scintilla};
        }
        if (reader_ && control == reader_->handle()) {
            return {control, EditTargetKind::reader};
        }
        return {};
    };
    const auto focused = GetFocus();
    if (const auto target = identify(focused); target.control) {
        return target;
    }
    if (focused && focused != window_ && !IsChild(window_, focused)) {
        return {};
    }
    return identify(document_view());
}

bool MainWindow::can_edit(WindowCommand command, EditTarget target) const noexcept {
    switch (target.kind) {
    case EditTargetKind::scintilla: return scintilla_allows(command, target.control);
    case EditTargetKind::input:
        return input_allows(command, target.control, (target.control == find_input_ ? find_edit_state_ : replace_edit_state_).redo);
    case EditTargetKind::reader:
        if (command == copy) {
            const auto selection = reader_->position();
            return selection.anchor != selection.caret;
        }
        return command == select_all && !reader_->model().blocks.empty();
    default: return false;
    }
}

void MainWindow::update_edit_menu() const noexcept {
    const auto target = edit_target();
    const bool available = !operation_in_progress_;
    const bool has_query = find_input_ && GetWindowTextLengthW(find_input_) > 0;
    for (auto command : text_commands) {
        enable_command(edit_menu_, command, available && can_edit(command, target));
    }
    for (auto command : find_commands) {
        const bool navigates = command == find_next || command == find_previous;
        enable_command(edit_menu_, command, available && session_ && (!navigates || has_query));
    }
}

void MainWindow::perform_edit_command(WindowCommand command) {
    const auto target = edit_target();
    if (!can_edit(command, target)) {
        return;
    }
    if (target.kind == EditTargetKind::reader) {
        if (command == copy) {
            reader_->copy_selection();
        } else {
            reader_->select_all();
        }
        return;
    }
    if (target.kind == EditTargetKind::scintilla) {
        switch (command) {
        case undo: send(target.control, SCI_UNDO); break;
        case redo: send(target.control, SCI_REDO); break;
        case cut: send(target.control, SCI_CUT); break;
        case copy: send(target.control, SCI_COPY); break;
        case paste: send(target.control, SCI_PASTE); break;
        case select_all: send(target.control, SCI_SELECTALL); break;
        default: break;
        }
        return;
    }
    switch (command) {
    case undo: case redo: send(target.control, EM_UNDO); break;
    case cut: send(target.control, WM_CUT); break;
    case copy: send(target.control, WM_COPY); break;
    case paste: send(target.control, WM_PASTE); break;
    case select_all: send(target.control, EM_SETSEL, 0, -1); break;
    default: break;
    }
}

void MainWindow::attach_edit_field(HWND input) noexcept {
    if (input) {
        auto& state = input == find_input_ ? find_edit_state_ : replace_edit_state_;
        state = {};
        SetWindowSubclass(input, &MainWindow::edit_field_proc, history_subclass, reinterpret_cast<DWORD_PTR>(&state));
    }
}

void MainWindow::edit_field_changed(HWND input) noexcept {
    auto& state = input == find_input_ ? find_edit_state_ : replace_edit_state_;
    if (!state.replaying) {
        state.redo = false;
    }
}

LRESULT CALLBACK MainWindow::edit_field_proc(HWND input, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR subclass,
    DWORD_PTR data) noexcept {
    auto& state = *reinterpret_cast<EditFieldState*>(data);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(input, &MainWindow::edit_field_proc, subclass);
    }
    if (message == WM_IME_STARTCOMPOSITION) {
        state.composing = true;
    } else if (message == WM_IME_ENDCOMPOSITION || message == WM_KILLFOCUS) {
        const auto result = DefSubclassProc(input, message, wparam, lparam);
        state.composing = false;
        return result;
    }
    // The standard Edit control retains one native undo record that reversible actions toggle.
    if ((message == EM_UNDO || message == WM_UNDO) && !state.replaying) {
        state.replaying = true;
        const auto result = DefSubclassProc(input, message, wparam, lparam);
        state.replaying = false;
        if (result) {
            state.redo = !state.redo;
        }
        return result;
    }
    if (message == WM_SETTEXT || message == EM_EMPTYUNDOBUFFER) {
        state.redo = false;
    }
    return DefSubclassProc(input, message, wparam, lparam);
}

} // namespace easymarkdown::app
