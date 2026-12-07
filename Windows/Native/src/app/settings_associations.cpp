#include "app/settings_associations.h"

#include "app/settings_dialog.h"

#include <commctrl.h>

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace easymarkdown::app {
namespace {

using platform::AppLanguage;
using platform::AssociationState;
using platform::EditorAssociation;
using platform::EditorFileType;
using namespace settings_detail;

constexpr Localized title{L"默认编辑器", L"預設編輯器", L"Default editor"};
constexpr Localized file_types{L"文件类型(&F)", L"檔案類型(&F)", L"&File types"};
constexpr Localized extension_label{L"自定义后缀(&E)", L"自訂副檔名(&E)", L"Custom &extension"};
constexpr Localized extension_hint{L"例如 .log", L"例如 .log", L"For example, .log"};
constexpr Localized add_label{L"添加(&A)", L"新增(&A)", L"&Add"};
constexpr Localized remove_label{L"移除(&R)", L"移除(&R)", L"&Remove"};
constexpr Localized close_label{L"关闭", L"關閉", L"Close"};
constexpr Localized set_selected_label{L"设置所选类型(&S)", L"設定所選類型(&S)", L"&Set selected type"};
constexpr Localized set_all_label{L"设置全部类型(&T)", L"設定所有類型(&T)", L"Set all &types"};
constexpr Localized own_label{L"EasyMarkdown 已设为默认", L"EasyMarkdown 已設為預設", L"EasyMarkdown is the default"};
constexpr Localized partial_label{L"部分后缀使用 EasyMarkdown", L"部分副檔名使用 EasyMarkdown", L"EasyMarkdown is used for some extensions"};
constexpr Localized default_label{L"当前默认应用", L"目前預設應用程式", L"Current default"};
constexpr Localized no_default_label{L"未设置默认应用", L"未設定預設應用程式", L"No default app"};
constexpr Localized several_apps{L"多个应用", L"多個應用程式", L"Multiple apps"};
constexpr Localized other_app{L"其他应用", L"其他應用程式", L"Another app"};
constexpr Localized other_copy{L"已关联到另一处 EasyMarkdown", L"已關聯至另一處 EasyMarkdown", L"Opens in another EasyMarkdown copy"};
constexpr Localized invalid_extension{L"请输入 1–32 个字母、数字或符号（+、-、_）作为后缀。",
    L"請輸入 1–32 個英文字母、數字或符號（+、-、_）作為副檔名。",
    L"Use 1–32 letters, digits or these symbols: + - _"};
constexpr Localized save_failed{L"无法保存自定义后缀。", L"無法儲存自訂副檔名。", L"Couldn't save the custom extensions."};
constexpr Localized register_failed{L"无法将 EasyMarkdown 添加为候选应用。", L"無法將 EasyMarkdown 新增為候選應用程式。",
    L"Couldn't register EasyMarkdown as an available app."};
constexpr Localized registration_conflict{L"Windows 中存在同名的应用登记。", L"Windows 中已有同名的應用程式登記。",
    L"An app registration with the same name already exists in Windows."};
constexpr Localized open_failed{L"无法打开 Windows 默认应用。", L"無法開啟 Windows 預設應用程式。",
    L"Couldn't open Windows default apps."};
constexpr Localized choose_current_app{L"在 Windows 默认应用中按应用选择 EasyMarkdown，再设置以下后缀。",
    L"在 Windows 預設應用程式中依應用程式選取 EasyMarkdown，再設定下列副檔名。",
    L"In Windows Default apps, find EasyMarkdown and set the extensions below."};
constexpr Localized direct_apply_failed{L"部分后缀无法直接设置，请在 Windows 默认应用中确认。",
    L"部分副檔名無法直接設定，請在 Windows 預設應用程式中確認。",
    L"Some extensions couldn't be set directly. Confirm them in Windows Default apps."};
constexpr Localized pending_label{L"待设置", L"尚未設定", L"Still to set"};
constexpr Localized all_current_label{L"列表中的全部类型已设为默认。", L"清單中的所有類型均已設為預設。",
    L"All listed file types use EasyMarkdown."};

enum class SettingsScope { selected, all };

struct AssociationRow {
    EditorFileType type;
    EditorAssociation association;
    std::wstring status;
};

struct DialogState {
    const std::filesystem::path& executable;
    AppLanguage language;
    const AssociationServices& services;
    std::vector<std::wstring> extensions;
    std::vector<AssociationRow> rows;
    std::optional<SettingsScope> active_scope{};
    bool deactivated{};
    DWORD error{};
};

constexpr int control_id(AssociationsControl control) noexcept { return static_cast<int>(control); }

HWND get_control(HWND parent, AssociationsControl control) noexcept { return GetDlgItem(parent, control_id(control)); }

const DLGTEMPLATE* build_dialog(DialogTemplate& dialog, AppLanguage language) {
    const auto item = [&](WORD klass, DWORD style, WORD x, WORD y, WORD w, WORD h, auto id, PCWSTR text) {
        dialog.add_item(klass, style, x, y, w, h, static_cast<DWORD>(id), text);
    };
    item(window_static, SS_LEFT, 12, 12, 271, 10, static_id, file_types.for_language(language));
    item(window_list_box, WS_TABSTOP | WS_BORDER | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        12, 25, 271, 106, AssociationsControl::file_types, L"");
    item(window_static, SS_LEFT, 12, 139, 271, 10, static_id, extension_label.for_language(language));
    item(window_edit, WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 12, 151, 141, 15, AssociationsControl::new_extension, L"");
    item(window_button, WS_TABSTOP | BS_DEFPUSHBUTTON, 159, 151, 57, 16,
        AssociationsControl::add_extension, add_label.for_language(language));
    item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 222, 151, 61, 16,
        AssociationsControl::remove_extension, remove_label.for_language(language));
    item(window_edit, WS_TABSTOP | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        12, 175, 271, 40, AssociationsControl::current_handler, L"");
    item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 60, 223, 86, 16,
        AssociationsControl::set_selected, set_selected_label.for_language(language));
    item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 152, 223, 70, 16,
        AssociationsControl::set_all, set_all_label.for_language(language));
    item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 228, 223, 55, 16, IDCANCEL, close_label.for_language(language));
    return dialog.finish(title.for_language(language), 295, 251);
}

std::wstring describe_association(const EditorAssociation& association, AppLanguage language) {
    switch (association.state) {
    case AssociationState::current: return own_label.for_language(language);
    case AssociationState::partial: return partial_label.for_language(language);
    case AssociationState::other_copy: return other_copy.for_language(language);
    case AssociationState::unset: return no_default_label.for_language(language);
    case AssociationState::other:
        if (association.multiple_applications) {
            return several_apps.for_language(language);
        }
        if (association.application_name.empty()) {
            return other_app.for_language(language);
        }
        return association.application_name;
    }
    return {};
}

std::optional<std::size_t> selected_index(HWND dialog, const DialogState& state) noexcept {
    const auto row = SendMessageW(get_control(dialog, AssociationsControl::file_types), LB_GETCURSEL, 0, 0);
    if (row < 0 || static_cast<std::size_t>(row) >= state.rows.size()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(row);
}

void show_status(HWND dialog, const DialogState& state, const Localized& message) noexcept {
    SetWindowTextW(get_control(dialog, AssociationsControl::current_handler), message.for_language(state.language));
}

std::span<const AssociationRow> scope_rows(std::span<const AssociationRow> rows, SettingsScope scope,
    std::optional<std::size_t> selected) noexcept {
    if (scope == SettingsScope::all) {
        return rows;
    }
    return selected ? rows.subspan(*selected, 1) : std::span<const AssociationRow>{};
}

bool has_pending(std::span<const AssociationRow> rows) noexcept {
    return std::ranges::any_of(rows, [](const auto& row) { return !row.association.pending_extensions.empty(); });
}

std::vector<std::wstring> pending_extensions(std::span<const AssociationRow> rows) {
    std::vector<std::wstring> pending;
    std::unordered_set<std::wstring_view> seen;
    for (const auto& row : rows) {
        for (const auto& extension : row.association.pending_extensions) {
            if (seen.insert(extension).second) pending.push_back(extension);
        }
    }
    return pending;
}

std::wstring describe_scope(std::span<const AssociationRow> rows, SettingsScope scope, AppLanguage language,
    const Localized& instructions = choose_current_app) {
    const auto pending = pending_extensions(rows);
    if (pending.empty()) {
        return (scope == SettingsScope::all ? all_current_label : own_label).for_language(language);
    }
    std::wstring suffixes;
    for (const auto& extension : pending) {
        if (!suffixes.empty()) suffixes.append(L", ");
        suffixes.append(L".").append(extension);
    }
    return std::wstring(instructions.for_language(language)) + L"\r\n" + pending_label.for_language(language)
        + L" (" + std::to_wstring(pending.size()) + L") — " + suffixes;
}

void enable_action(HWND dialog, AssociationsControl control, bool enabled) noexcept {
    const auto button = get_control(dialog, control);
    if (!enabled && GetFocus() == button) {
        SetFocus(get_control(dialog, AssociationsControl::file_types));
    }
    EnableWindow(button, enabled);
}

void show_selection(HWND dialog, const DialogState& state) {
    const auto selected = selected_index(dialog, state);
    enable_action(dialog, AssociationsControl::remove_extension, selected && state.rows[*selected].type.custom);
    enable_action(dialog, AssociationsControl::set_selected,
        has_pending(scope_rows(state.rows, SettingsScope::selected, selected)));
    enable_action(dialog, AssociationsControl::set_all, has_pending(state.rows));
    const auto status_control = get_control(dialog, AssociationsControl::current_handler);
    if (state.active_scope) {
        const auto status = describe_scope(scope_rows(state.rows, *state.active_scope, selected),
            *state.active_scope, state.language);
        SetWindowTextW(status_control, status.c_str());
        return;
    }
    if (!selected) {
        SetWindowTextW(status_control, L"");
        return;
    }
    const auto& row = state.rows[*selected];
    auto status = row.status;
    if (row.association.state == AssociationState::other) {
        status.insert(0, L" — ").insert(0, default_label.for_language(state.language));
    }
    SetWindowTextW(status_control, status.c_str());
}

std::optional<std::size_t> find_extension(std::span<const AssociationRow> rows, std::wstring_view extension) noexcept {
    for (std::size_t index = 0; index < rows.size(); ++index) {
        if (std::ranges::find(rows[index].type.extensions, extension) != rows[index].type.extensions.end()) {
            return index;
        }
    }
    return std::nullopt;
}

void select_extension(HWND dialog, const DialogState& state, std::wstring_view extension) {
    const auto row = find_extension(state.rows, extension).value_or(0);
    SendMessageW(get_control(dialog, AssociationsControl::file_types), LB_SETCURSEL, row, 0);
    show_selection(dialog, state);
}

void set_scroll_extent(HWND list, std::span<const std::wstring> names) noexcept {
    const auto canvas = GetDC(list);
    if (!canvas) {
        return;
    }
    const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
    const auto old = font ? SelectObject(canvas, font) : nullptr;
    long widest{};
    for (const auto& name : names) {
        SIZE extent{};
        if (GetTextExtentPoint32W(canvas, name.data(), static_cast<int>(name.size()), &extent)) {
            widest = std::max(widest, extent.cx);
        }
    }
    if (old) {
        SelectObject(canvas, old);
    }
    ReleaseDC(list, canvas);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, static_cast<WPARAM>(widest + 10), 0);
}

void refresh_rows(HWND dialog, DialogState& state, std::wstring_view selection) {
    auto types = platform::editor_file_types(state.extensions);
    std::vector<AssociationRow> rows;
    std::vector<std::wstring> names;
    rows.reserve(types.size());
    names.reserve(types.size());
    for (auto& type : types) {
        auto association = platform::editor_association(type, state.executable, state.services.query_default);
        auto status = describe_association(association, state.language);
        names.push_back(type.title + L"  —  " + status);
        rows.push_back({std::move(type), std::move(association), std::move(status)});
    }
    const auto list = get_control(dialog, AssociationsControl::file_types);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const auto& name : names) {
        if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str())) < 0) {
            state.error = ERROR_NOT_ENOUGH_MEMORY;
            EndDialog(dialog, IDCANCEL);
            return;
        }
    }
    set_scroll_extent(list, names);
    state.rows = std::move(rows);
    select_extension(dialog, state, selection);
}

void refresh_current_rows(HWND dialog, DialogState& state) {
    const auto selected = selected_index(dialog, state);
    const auto extension = selected ? state.rows[*selected].type.extensions.front() : std::wstring(L"md");
    refresh_rows(dialog, state, extension);
}

bool persist_extensions(HWND dialog, DialogState& state, std::vector<std::wstring> next) {
    if (!state.services.save_extensions(next)) {
        show_status(dialog, state, save_failed);
        return false;
    }
    state.extensions = std::move(next);
    return true;
}

void add_extension(HWND dialog, DialogState& state) {
    const auto edit = get_control(dialog, AssociationsControl::new_extension);
    wchar_t raw[97]{};
    const int read = GetWindowTextW(edit, raw, static_cast<int>(std::size(raw)));
    const auto extension = platform::normalize_editor_extension({raw, static_cast<std::size_t>(read)});
    if (!extension || GetWindowTextLengthW(edit) != read) {
        show_status(dialog, state, invalid_extension);
        SetFocus(edit);
        return;
    }
    if (find_extension(state.rows, *extension)) {
        if (state.active_scope == SettingsScope::selected) {
            state.active_scope.reset();
        }
        select_extension(dialog, state, *extension);
    } else {
        auto next = state.extensions;
        next.push_back(*extension);
        if (!persist_extensions(dialog, state, std::move(next))) {
            return;
        }
        state.active_scope.reset();
        refresh_rows(dialog, state, *extension);
    }
    SetWindowTextW(edit, L"");
    SetFocus(edit);
}

void remove_extension(HWND dialog, DialogState& state) {
    const auto selected = selected_index(dialog, state);
    if (!selected || !state.rows[*selected].type.custom) {
        return;
    }
    auto next = state.extensions;
    std::erase(next, state.rows[*selected].type.extensions.front());
    if (!persist_extensions(dialog, state, std::move(next))) {
        return;
    }
    state.active_scope.reset();
    const auto adjacent = *selected + 1 < state.rows.size() ? *selected + 1 : *selected - 1;
    const auto selection = state.rows[adjacent].type.extensions.front();
    refresh_rows(dialog, state, selection);
    SetFocus(get_control(dialog, AssociationsControl::file_types));
}

void apply_scope(HWND dialog, DialogState& state, SettingsScope scope) {
    state.active_scope.reset();
    refresh_current_rows(dialog, state);
    if (state.error != ERROR_SUCCESS || !has_pending(scope_rows(state.rows, scope, selected_index(dialog, state)))) {
        return;
    }
    const auto registered = state.services.register_app(state.executable);
    if (!registered) {
        show_status(dialog, state, registered.error() == std::errc::file_exists ? registration_conflict : register_failed);
        return;
    }
    // Re-registering can restore associations whose previous executable was moved.
    state.active_scope = scope;
    refresh_current_rows(dialog, state);
    if (state.error != ERROR_SUCCESS) return;
    const auto remaining = [&] { return scope_rows(state.rows, scope, selected_index(dialog, state)); };
    const auto requested = pending_extensions(remaining());
    if (requested.empty()) return;

    const auto applied = state.services.apply_unassigned(requested);
    refresh_current_rows(dialog, state);
    if (state.error != ERROR_SUCCESS || !has_pending(remaining())) return;
    if (!applied) {
        const auto status = describe_scope(remaining(), scope, state.language, direct_apply_failed);
        SetWindowTextW(get_control(dialog, AssociationsControl::current_handler), status.c_str());
    }
    if (!state.services.open_system_settings(dialog)) {
        state.active_scope.reset();
        show_status(dialog, state, open_failed);
    }
}

void initialize_dialog(HWND dialog, DialogState& state) {
    const auto edit = get_control(dialog, AssociationsControl::new_extension);
    SendMessageW(edit, EM_SETLIMITTEXT, 96, 0);
    SendMessageW(edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(extension_hint.for_language(state.language)));
    EnableWindow(get_control(dialog, AssociationsControl::add_extension), FALSE);
    refresh_rows(dialog, state, L"md");
}

INT_PTR handle_command(HWND dialog, DialogState& state, WPARAM command) {
    const auto id = LOWORD(command);
    switch (static_cast<AssociationsControl>(id)) {
    case AssociationsControl::file_types:
        if (HIWORD(command) == LBN_SELCHANGE) {
            if (state.active_scope == SettingsScope::selected) {
                state.active_scope.reset();
            }
            show_selection(dialog, state);
        }
        return TRUE;
    case AssociationsControl::new_extension:
        if (HIWORD(command) == EN_CHANGE) {
            const int length = GetWindowTextLengthW(get_control(dialog, AssociationsControl::new_extension));
            EnableWindow(get_control(dialog, AssociationsControl::add_extension), length > 0);
        }
        return TRUE;
    case AssociationsControl::add_extension: add_extension(dialog, state); return TRUE;
    case AssociationsControl::remove_extension: remove_extension(dialog, state); return TRUE;
    case AssociationsControl::set_selected: apply_scope(dialog, state, SettingsScope::selected); return TRUE;
    case AssociationsControl::set_all: apply_scope(dialog, state, SettingsScope::all); return TRUE;
    }
    if (id == IDCANCEL || id == IDOK) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

INT_PTR handle_dialog(HWND dialog, DialogState& state, UINT message, WPARAM param) {
    switch (message) {
    case WM_INITDIALOG: initialize_dialog(dialog, state); return TRUE;
    case WM_CLOSE: EndDialog(dialog, IDCANCEL); return TRUE;
    case WM_COMMAND: return handle_command(dialog, state, param);
    case WM_ACTIVATE:
        if (LOWORD(param) == WA_INACTIVE) {
            state.deactivated = true;
        } else if (std::exchange(state.deactivated, false)) {
            refresh_current_rows(dialog, state);
        }
        break;
    }
    return FALSE;
}

INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM param, LPARAM argument) noexcept {
    auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<DialogState*>(argument);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
    }
    if (!state) {
        return FALSE;
    }
    try {
        return handle_dialog(dialog, *state, message, param);
    } catch (...) {
        state->error = ERROR_GEN_FAILURE;
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
}

} // namespace

std::expected<void, DWORD> show_file_associations_dialog(HWND owner, const std::filesystem::path& executable,
    AppLanguage ui_language, AssociationServices services, std::optional<platform::Appearance> appearance) {
    auto extensions = services.load_extensions();
    if (!extensions) {
        return std::unexpected(static_cast<DWORD>(extensions.error().value()));
    }
    const auto language = platform::resolve_app_language(ui_language);
    DialogState state{executable, language, services, platform::normalize_custom_editor_extensions(*extensions), {}};
    DialogTemplate dialog;
    const auto result = run_modal_dialog(owner, build_dialog(dialog, language), dialog_proc,
        reinterpret_cast<LPARAM>(&state), appearance);
    if (!result) {
        return std::unexpected(result.error());
    }
    if (state.error != ERROR_SUCCESS) {
        return std::unexpected(state.error);
    }
    return {};
}

} // namespace easymarkdown::app
