#include "platform/file_associations.h"
#include "platform/file_associations_registry.h"

#include <shellapi.h>
#include <shlobj_core.h>
#include <shlwapi.h>

#include <algorithm>
#include <utility>

namespace easymarkdown::platform {
namespace {

constexpr std::wstring_view whitespace = L" \t\n\r\f\v\u0085\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005"
    L"\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000";

const std::vector<EditorFileType>& built_in_file_types() {
    static const std::vector<EditorFileType> types{
        {L"Markdown (.md, .markdown, .mdown, .mkd)", {L"md", L"markdown", L"mdown", L"mkd"}},
        {L"TXT (.txt)", {L"txt"}},
        {L"JSON (.json)", {L"json"}},
        {L"XML (.xml)", {L"xml"}},
        {L"YAML (.yaml, .yml)", {L"yaml", L"yml"}},
        {L"TOML (.toml)", {L"toml"}},
        {L"INI (.ini)", {L"ini"}},
        {L"CONF (.conf, .cfg, .cnf)", {L"conf", L"cfg", L"cnf"}},
        {L"ENV (.env)", {L"env"}},
        {L"Properties (.properties)", {L"properties"}},
        {L"JSONC (.jsonc)", {L"jsonc"}},
    };
    return types;
}

bool same_text(std::wstring_view left, std::wstring_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    return left.empty() || CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool same_executable(const std::filesystem::path& left, const std::filesystem::path& right) {
    if (!left.is_absolute() || !right.is_absolute()) {
        return false;
    }
    if (same_text(left.lexically_normal().native(), right.lexically_normal().native())) {
        return true;
    }
    std::error_code error;
    return std::filesystem::equivalent(left, right, error);
}

bool has_runnable_executable(const std::filesystem::path& path) noexcept {
    DWORD binary_type{};
    return path.is_absolute() && GetBinaryTypeW(path.c_str(), &binary_type) != FALSE;
}

bool same_handler(const DefaultFileHandler& left, const DefaultFileHandler& right) {
    return (!left.prog_id.empty() && same_text(left.prog_id, right.prog_id)) ||
        same_executable(left.executable, right.executable);
}

std::expected<std::wstring, HRESULT> query_association(ASSOCSTR property, const std::wstring& extension) {
    DWORD characters{};
    const auto required = AssocQueryStringW(ASSOCF_NOTRUNCATE, property, extension.c_str(), nullptr, nullptr, &characters);
    if (required != S_FALSE) return std::unexpected(required);
    if (characters == 0 || characters > 32'768) return std::unexpected(HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    std::wstring value(characters, L'\0');
    const auto read = AssocQueryStringW(ASSOCF_NOTRUNCATE, property, extension.c_str(), nullptr, value.data(), &characters);
    if (read != S_OK) return std::unexpected(read);
    value.resize(std::char_traits<wchar_t>::length(value.c_str()));
    return value;
}

bool shell_reports_unassigned(std::wstring_view extension) {
    const auto program = query_association(ASSOCSTR_PROGID, L"." + std::wstring(extension));
    return program ? same_text(*program, L"Unknown") : program.error() == HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
}

bool can_link_to_registered_app() noexcept {
    OSVERSIONINFOEXW minimum{};
    minimum.dwOSVersionInfoSize = sizeof(minimum);
    minimum.dwBuildNumber = 22'000;
    const DWORDLONG condition = VerSetConditionMask(0, VER_BUILDNUMBER, VER_GREATER_EQUAL);
    return VerifyVersionInfoW(&minimum, VER_BUILDNUMBER, condition) != FALSE;
}

AssociationResult open_settings_uri(HWND owner, PCWSTR uri) {
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_FLAG_NO_UI;
    request.hwnd = owner;
    request.lpVerb = L"open";
    request.lpFile = uri;
    request.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&request)) {
        return {};
    }
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
}

} // namespace

std::optional<std::wstring> normalize_editor_extension(std::wstring_view input) {
    const auto first = input.find_first_not_of(whitespace);
    if (first == std::wstring_view::npos) {
        return std::nullopt;
    }
    input = input.substr(first, input.find_last_not_of(whitespace) - first + 1);
    if (input.starts_with(L'.')) {
        input.remove_prefix(1);
    }
    if (input.empty() || input.size() > 32) {
        return std::nullopt;
    }

    std::wstring clean;
    clean.reserve(input.size());
    for (const wchar_t character : input) {
        const auto lower = character >= L'A' && character <= L'Z'
            ? static_cast<wchar_t>(character - L'A' + L'a') : character;
        if ((lower < L'a' || lower > L'z') && (lower < L'0' || lower > L'9')
            && lower != L'_' && lower != L'+' && lower != L'-') {
            return std::nullopt;
        }
        clean.push_back(lower);
    }
    return clean;
}

std::vector<std::wstring> normalize_custom_editor_extensions(std::span<const std::wstring> input) {
    const auto built_in = editor_extensions(built_in_file_types());
    std::vector<std::wstring> result;
    for (const auto& raw : input) {
        auto extension = normalize_editor_extension(raw);
        if (extension && !std::ranges::contains(built_in, *extension) && !std::ranges::contains(result, *extension)) {
            result.push_back(std::move(*extension));
        }
    }
    return result;
}

std::vector<EditorFileType> editor_file_types(std::span<const std::wstring> custom) {
    const auto normalized = normalize_custom_editor_extensions(custom);
    const auto& built_in = built_in_file_types();
    std::vector<EditorFileType> result;
    result.reserve(normalized.size() + built_in.size());
    for (auto extension = normalized.rbegin(); extension != normalized.rend(); ++extension) {
        result.push_back({L"." + *extension, {*extension}, true});
    }
    result.insert(result.end(), built_in.begin(), built_in.end());
    return result;
}

std::vector<std::wstring> editor_extensions(std::span<const EditorFileType> types) {
    std::vector<std::wstring> result;
    for (const auto& type : types) {
        for (const auto& raw : type.extensions) {
            if (auto extension = normalize_editor_extension(raw); extension && !std::ranges::contains(result, *extension)) {
                result.push_back(std::move(*extension));
            }
        }
    }
    return result;
}

std::optional<DefaultFileHandler> query_default_file_handler(std::wstring_view extension) {
    const auto normalized = normalize_editor_extension(extension);
    if (!normalized) {
        return std::nullopt;
    }
    const auto dotted = L"." + *normalized;
    auto program = query_association(ASSOCSTR_PROGID, dotted).value_or(L"");
    if (same_text(program, L"Unknown")) {
        return std::nullopt;
    }
    auto executable = std::filesystem::path(query_association(ASSOCSTR_EXECUTABLE, dotted).value_or(L""));
    auto name = query_association(ASSOCSTR_FRIENDLYAPPNAME, dotted).value_or(L"");
    if (program.empty() && executable.empty() && name.empty()) {
        return std::nullopt;
    }
    if (name.empty()) {
        name = executable.empty() ? program : executable.filename().native();
    }
    return DefaultFileHandler{std::move(program), std::move(executable), std::move(name)};
}

EditorAssociation editor_association(const EditorFileType& type, const std::filesystem::path& executable,
    const DefaultHandlerQuery& query) {
    EditorAssociation result;
    std::optional<DefaultFileHandler> first_handler;
    bool first_is_own{};
    bool previous_copy{};
    const auto extensions = editor_extensions(std::span{&type, 1});
    for (const auto& extension : extensions) {
        auto handler = query(extension);
        const bool own_registration = handler && same_text(handler->prog_id, editor_file_prog_id);
        if (own_registration && !has_runnable_executable(handler->executable)) {
            handler.reset();
        }
        const bool is_own = handler && same_executable(handler->executable, executable);
        if (!is_own) {
            result.pending_extensions.push_back(extension);
        }
        if (!handler) {
            continue;
        }
        previous_copy |= own_registration && !is_own;
        if (!first_handler) {
            result.application_name = is_own ? L"EasyMarkdown" : handler->name;
            first_handler = std::move(handler);
            first_is_own = is_own;
        } else if (!(is_own && first_is_own) && !same_handler(*first_handler, *handler)) {
            result.application_name.clear();
            result.multiple_applications = true;
        }
    }
    if (result.pending_extensions.size() < extensions.size()) {
        result.state = result.pending_extensions.empty() ? AssociationState::current : AssociationState::partial;
    } else if (first_handler) {
        result.state = previous_copy && !result.multiple_applications ? AssociationState::other_copy : AssociationState::other;
    }
    return result;
}

EditorExtensionsResult load_custom_editor_extensions() {
    return file_associations_detail::load_extensions(HKEY_CURRENT_USER);
}

AssociationResult save_custom_editor_extensions(std::span<const std::wstring> custom) {
    return file_associations_detail::save_extensions(HKEY_CURRENT_USER, custom);
}

AssociationResult register_default_editor_candidate(const std::filesystem::path& executable) {
    auto registered = file_associations_detail::register_candidate(HKEY_CURRENT_USER, executable);
    if (registered) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
    }
    return registered;
}

AssociationResult update_installed_editor_registration(EditorRegistrationAction action) {
    std::wstring executable(32'768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) {
        return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    executable.resize(length);
    auto result = action == EditorRegistrationAction::refresh
        ? file_associations_detail::retarget_registered_candidate(HKEY_CURRENT_USER, executable)
        : file_associations_detail::restore_previous_candidate(HKEY_CURRENT_USER, executable);
    if (result) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, nullptr, nullptr);
    return result;
}

AssociationResult apply_unassigned_editor_defaults(std::span<const std::wstring> requested) {
    if (requested.empty()) return {};
    auto applied = file_associations_detail::apply_unassigned_defaults(HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, requested, shell_reports_unassigned);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
    return applied;
}

AssociationResult open_default_editor_settings(HWND owner) {
    if (can_link_to_registered_app()) {
        const std::wstring page = std::wstring(L"ms-settings:defaultapps?registeredAppUser=")
            + file_associations_detail::registered_application_name;
        if (const auto opened = open_settings_uri(owner, page.c_str()); opened) {
            return {};
        }
    }
    return open_settings_uri(owner, L"ms-settings:defaultapps");
}

} // namespace easymarkdown::platform
