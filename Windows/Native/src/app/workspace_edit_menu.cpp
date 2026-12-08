#include "app/main_window.h"
#include "platform/localization.h"

#include <Scintilla.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <wrl/implements.h>

namespace easymarkdown::app {
namespace {

using enum WindowCommand;

constexpr UINT_PTR history_subclass = 1;
constexpr UINT_PTR automation_subclass = 1;
constexpr WindowCommand text_commands[]{undo, redo, cut, copy, paste, select_all};
constexpr WindowCommand find_commands[]{find, find_next, find_previous, find_replace};

class SearchFieldAccessibility final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IRawElementProviderSimple, IValueProvider> {
public:
    SearchFieldAccessibility(HWND field, PCWSTR name) noexcept : field_(field), name_(name) {}

    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* options) noexcept override {
        *options = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_OverrideProvider |
            ProviderOptions_UseComThreading);
        return S_OK;
    }

    IFACEMETHODIMP GetPatternProvider(PATTERNID id, IUnknown** provider) noexcept override {
        *provider = id == UIA_ValuePatternId ? static_cast<IValueProvider*>(this) : nullptr;
        if (*provider) AddRef();
        return S_OK;
    }

    IFACEMETHODIMP GetPropertyValue(PROPERTYID id, VARIANT* value) noexcept override {
        VariantInit(value);
        if (id == UIA_ControlTypePropertyId) {
            value->vt = VT_I4;
            value->lVal = UIA_EditControlTypeId;
        } else if (id == UIA_NamePropertyId) {
            const auto name = SysAllocString(name_);
            if (!name) return E_OUTOFMEMORY;
            value->vt = VT_BSTR;
            value->bstrVal = name;
        }
        return S_OK;
    }

    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** provider) noexcept override {
        if (field_) return UiaHostProviderFromHwnd(field_, provider);
        *provider = nullptr;
        return UIA_E_ELEMENTNOTAVAILABLE;
    }

    IFACEMETHODIMP SetValue(LPCWSTR text) noexcept override {
        if (!field_) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!IsWindowEnabled(field_)) return UIA_E_ELEMENTNOTENABLED;
        if (GetWindowLongPtrW(field_, GWL_STYLE) & ES_READONLY) return E_ACCESSDENIED;
        const auto limit = static_cast<std::size_t>(SendMessageW(field_, EM_GETLIMITTEXT, 0, 0));
        if (!text || wcsnlen_s(text, limit + 1) > limit) return E_INVALIDARG;
        return SetWindowTextW(field_, text) ? S_OK : E_FAIL;
    }

    IFACEMETHODIMP get_Value(BSTR* text) noexcept override {
        *text = nullptr;
        if (!field_) return UIA_E_ELEMENTNOTAVAILABLE;
        const int length = GetWindowTextLengthW(field_);
        const auto buffer = SysAllocStringLen(nullptr, static_cast<UINT>(length));
        if (!buffer) return E_OUTOFMEMORY;
        GetWindowTextW(field_, buffer, length + 1);
        *text = buffer;
        return S_OK;
    }

    IFACEMETHODIMP get_IsReadOnly(BOOL* readonly) noexcept override {
        if (!field_) return UIA_E_ELEMENTNOTAVAILABLE;
        *readonly = (GetWindowLongPtrW(field_, GWL_STYLE) & ES_READONLY) != 0;
        return S_OK;
    }

    void disconnect() noexcept {
        field_ = nullptr;
        UiaDisconnectProvider(this);
    }

private:
    HWND field_;
    PCWSTR name_;
};

LRESULT CALLBACK search_accessibility_proc(HWND field, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id,
    DWORD_PTR context) noexcept {
    const auto provider = reinterpret_cast<SearchFieldAccessibility*>(context);
    if (message == WM_GETOBJECT && static_cast<LONG>(lparam) == UiaRootObjectId) {
        return UiaReturnRawElementProvider(field, wparam, lparam, provider);
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(field, search_accessibility_proc, id);
        provider->disconnect();
        provider->Release();
    }
    return DefSubclassProc(field, message, wparam, lparam);
}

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
        const auto name = platform::tr(input == find_input_ ? L"在文档中查找" : L"替换为");
        auto provider = Microsoft::WRL::Make<SearchFieldAccessibility>(input, name);
        if (provider && SetWindowSubclass(input, search_accessibility_proc, automation_subclass,
                reinterpret_cast<DWORD_PTR>(provider.Get()))) {
            static_cast<void>(provider.Detach());
        }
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
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        RECT bounds{};
        if (GetWindowRect(input, &bounds)) {
            const auto parent = GetParent(input);
            MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&bounds), 2);
            const auto dpi = GetDpiForWindow(input);
            InflateRect(&bounds, platform::workspace_scale(32, dpi), platform::workspace_scale(8, dpi));
            InvalidateRect(parent, &bounds, FALSE);
        }
    }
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
