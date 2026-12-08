#include "platform/file_associations_registry.h"

#include <algorithm>
#include <array>
#include <memory>
#include <type_traits>
#include <utility>

namespace easymarkdown::platform::file_associations_detail {
namespace {

constexpr wchar_t settings_key[] = L"Software\\EasyMarkdown";
constexpr wchar_t custom_extensions_value[] = L"CustomEditorExtensions";
constexpr wchar_t file_associations_subkey[] = L"FileAssociations";
constexpr wchar_t file_choices_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\";
constexpr wchar_t classes_key[] = L"Software\\Classes\\";
constexpr wchar_t owner_value[] = L"EasyMarkdownOwner";
constexpr wchar_t owner_identity[] = L"EasyMarkdown.Native";
constexpr wchar_t executable_value[] = L"EasyMarkdownExecutable";
constexpr wchar_t previous_executable_value[] = L"EasyMarkdownPreviousExecutable";
constexpr wchar_t managed_executable_value[] = L"EasyMarkdownManagedExecutable";
constexpr wchar_t open_command_key[] = L"shell\\open\\command";
constexpr DWORD maximum_value_bytes = 64 * 1024;

struct CloseKey {
    void operator()(HKEY key) const noexcept { RegCloseKey(key); }
};

using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, CloseKey>;

class RegistrationLock {
public:
    RegistrationLock() noexcept {
        mutex_ = CreateMutexExW(nullptr, L"Local\\EasyMarkdown.Native.FileAssociations", 0, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        if (!mutex_) {
            error_ = GetLastError();
            return;
        }
        const auto status = WaitForSingleObject(mutex_, 2'000);
        if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED) {
            error_ = status == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError();
            CloseHandle(std::exchange(mutex_, nullptr));
        }
    }
    ~RegistrationLock() {
        if (mutex_) {
            ReleaseMutex(mutex_);
            CloseHandle(mutex_);
        }
    }
    RegistrationLock(const RegistrationLock&) = delete;
    RegistrationLock& operator=(const RegistrationLock&) = delete;

    [[nodiscard]] DWORD error() const noexcept { return error_; }

private:
    HANDLE mutex_{};
    DWORD error_{};
};

std::unexpected<std::error_code> failed(LSTATUS status) {
    return std::unexpected(std::error_code(status, std::system_category()));
}

bool missing(LSTATUS status) noexcept {
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

std::expected<Key, std::error_code> open_key(HKEY root, PCWSTR subkey, REGSAM access = KEY_READ) {
    HKEY key{};
    const auto status = RegOpenKeyExW(root, subkey, 0, access, &key);
    if (missing(status)) {
        return Key{};
    }
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    return Key{key};
}

std::expected<Key, std::error_code> create_key(HKEY root, PCWSTR subkey) {
    HKEY key{};
    const auto status = RegCreateKeyExW(root, subkey, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_READ | KEY_WRITE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    return Key{key};
}

std::expected<std::optional<std::wstring>, std::error_code> read_value(HKEY key, PCWSTR name, DWORD type) {
    DWORD bytes{};
    auto status = RegGetValueW(key, nullptr, name, type, nullptr, nullptr, &bytes);
    if (missing(status)) {
        return std::nullopt;
    }
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    if (bytes > maximum_value_bytes || bytes % sizeof(wchar_t) != 0) {
        return failed(ERROR_INVALID_DATA);
    }

    // RegGetValue may supply a missing terminator from an older value.
    std::wstring data(bytes / sizeof(wchar_t) + 2, L'\0');
    bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
    status = RegGetValueW(key, nullptr, name, type, nullptr, data.data(), &bytes);
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    if (bytes == 0 || bytes % sizeof(wchar_t) != 0 || data[bytes / sizeof(wchar_t) - 1] != L'\0') {
        return failed(ERROR_INVALID_DATA);
    }
    data.resize(bytes / sizeof(wchar_t) - 1);
    return data;
}

AssociationResult write_value(HKEY key, PCWSTR name, const std::wstring& value, DWORD type = REG_SZ) {
    if (value.size() >= maximum_value_bytes / sizeof(wchar_t)) {
        return failed(ERROR_BUFFER_OVERFLOW);
    }
    const auto status = RegSetValueExW(key, name, 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    return {};
}

AssociationResult write_subkey(HKEY root, PCWSTR subkey, const std::wstring& value) {
    const auto key = create_key(root, subkey);
    if (!key) {
        return std::unexpected(key.error());
    }
    return write_value(key->get(), nullptr, value);
}

std::expected<std::optional<std::wstring>, std::error_code> registered_capabilities(HKEY root) {
    const auto key = open_key(root, registered_applications_key);
    if (!key) {
        return std::unexpected(key.error());
    }
    if (!*key) {
        return std::nullopt;
    }
    return read_value(key->get(), registered_application_name, RRF_RT_REG_SZ);
}

AssociationResult check_registered_application(HKEY root) {
    const auto capability = registered_capabilities(root);
    if (!capability) {
        return std::unexpected(capability.error());
    }
    if (*capability && **capability != capabilities_key) {
        return failed(ERROR_ALREADY_EXISTS);
    }
    return {};
}

std::expected<bool, std::error_code> application_class_is_owned(HKEY key) {
    const auto owner = read_value(key, owner_value, RRF_RT_REG_SZ);
    if (!owner) {
        if (owner.error().value() == ERROR_UNSUPPORTED_TYPE) return false;
        return std::unexpected(owner.error());
    }
    return *owner && **owner == owner_identity;
}

std::expected<Key, std::error_code> application_class(HKEY root) {
    const auto name = classes_key + std::wstring(editor_file_prog_id);
    HKEY handle{};
    DWORD disposition{};
    const auto status = RegCreateKeyExW(root, name.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_READ | KEY_WRITE, nullptr, &handle, &disposition);
    if (status != ERROR_SUCCESS) {
        return failed(status);
    }
    Key key{handle};
    if (disposition == REG_CREATED_NEW_KEY) {
        if (const auto marked = write_value(key.get(), owner_value, owner_identity); !marked) {
            return std::unexpected(marked.error());
        }
    } else {
        const auto owned = application_class_is_owned(key.get());
        if (!owned) {
            return std::unexpected(owned.error());
        }
        if (!*owned) {
            return failed(ERROR_ALREADY_EXISTS);
        }
    }
    return key;
}

AssociationResult write_application_location(HKEY key, const std::filesystem::path& executable, const std::wstring& quoted) {
    if (const auto icon = write_subkey(key, L"DefaultIcon", quoted + L",0"); !icon) {
        return icon;
    }
    if (const auto command = write_subkey(key, open_command_key, quoted + L" \"%1\""); !command) {
        return command;
    }
    return write_value(key, executable_value, executable.native());
}

EditorExtensionsResult owned_claims(HKEY file_claims) {
    std::vector<std::wstring> result;
    for (DWORD index = 0; ; ++index) {
        std::array<wchar_t, 34> name{};
        DWORD characters = static_cast<DWORD>(name.size());
        const auto status = RegEnumValueW(file_claims, index, name.data(), &characters, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) {
            return result;
        }
        if (status == ERROR_MORE_DATA) {
            continue;
        }
        if (status != ERROR_SUCCESS) {
            return failed(status);
        }
        const std::wstring_view candidate(name.data(), characters);
        auto extension = normalize_editor_extension(candidate);
        if (!candidate.starts_with(L'.') || !extension) {
            continue;
        }
        const auto claim = read_value(file_claims, name.data(), RRF_RT_REG_SZ);
        if (!claim) {
            if (claim.error().value() != ERROR_UNSUPPORTED_TYPE) {
                return std::unexpected(claim.error());
            }
            continue;
        }
        if (*claim && **claim == editor_file_prog_id) {
            result.push_back(std::move(*extension));
        }
    }
}

AssociationResult write_file_claims(HKEY key, std::span<const std::wstring> extensions) {
    const auto previous = owned_claims(key);
    if (!previous) {
        return std::unexpected(previous.error());
    }
    std::vector<std::wstring> missing_claims;
    for (const auto& extension : extensions) {
        auto name = L"." + extension;
        const auto existing = read_value(key, name.c_str(), RRF_RT_REG_SZ);
        if (!existing) {
            return std::unexpected(existing.error());
        }
        if (*existing && **existing != editor_file_prog_id) {
            return failed(ERROR_ALREADY_EXISTS);
        }
        if (!*existing) {
            missing_claims.push_back(std::move(name));
        }
    }
    for (const auto& name : missing_claims) {
        if (const auto set = write_value(key, name.c_str(), std::wstring(editor_file_prog_id)); !set) {
            return set;
        }
    }
    for (const auto& extension : *previous) {
        if (!std::ranges::contains(extensions, extension)) {
            const auto status = RegDeleteValueW(key, (L"." + extension).c_str());
            if (status != ERROR_SUCCESS && !missing(status)) {
                return failed(status);
            }
        }
    }
    return {};
}

AssociationResult write_capabilities(HKEY root, const std::wstring& quoted_executable, std::span<const std::wstring> custom) {
    const auto capabilities = create_key(root, capabilities_key);
    if (!capabilities) {
        return std::unexpected(capabilities.error());
    }
    const auto claims = create_key(capabilities->get(), file_associations_subkey);
    if (!claims) {
        return std::unexpected(claims.error());
    }
    const auto extensions = editor_extensions(editor_file_types(custom));
    if (const auto set = write_file_claims(claims->get(), extensions); !set) {
        return set;
    }
    const std::pair<PCWSTR, std::wstring> metadata[]{
        {L"ApplicationName", registered_application_name}, {L"ApplicationIcon", quoted_executable + L",0"},
        {L"ApplicationDescription", L"Markdown 和纯文本文档编辑器"},
    };
    for (const auto& [name, value] : metadata) {
        if (const auto set = write_value(capabilities->get(), name, value); !set) {
            return set;
        }
    }
    return {};
}

bool unassigned_class(HKEY key) {
    if (!key) return true;
    const auto program = read_value(key, nullptr, RRF_RT_REG_SZ);
    if (!program || (*program && !(**program).empty())) return false;
    const auto commands = open_key(key, L"shell");
    return commands && !*commands;
}

AssociationResult set_unassigned_default(HKEY user_hive, HKEY machine_hive, const std::wstring& extension,
    const std::function<bool(std::wstring_view)>& is_unassigned) {
    const auto dotted = L"." + extension;
    const auto choice = open_key(user_hive, (file_choices_key + dotted + L"\\UserChoice").c_str());
    if (!choice || *choice || !is_unassigned(extension)) return {};

    const auto path = classes_key + dotted;
    const auto user = open_key(user_hive, path.c_str());
    const auto machine = open_key(machine_hive, path.c_str());
    // A new per-user key could hide a machine class and its shell metadata.
    if (!user || !machine || (!*user && *machine) || !unassigned_class(user->get()) || !unassigned_class(machine->get())) return {};

    const auto target = create_key(user_hive, path.c_str());
    if (!target) return std::unexpected(target.error());
    if (!unassigned_class(target->get())) return {};
    const auto applied = write_value(target->get(), nullptr, std::wstring(editor_file_prog_id));
    if (!applied) return applied;
    const auto open_with = create_key(target->get(), L"OpenWithProgids");
    if (!open_with) return std::unexpected(open_with.error());
    return write_value(open_with->get(), editor_file_prog_id.data(), L"");
}

std::optional<std::wstring> quote_path(const std::filesystem::path& path) {
    const auto& text = path.native();
    // Windows interprets percent placeholders when invoking a registry shell command.
    if (!path.is_absolute() || text.find(L'\0') != std::wstring::npos
        || text.find_first_of(L"\"%") != std::wstring::npos) {
        return std::nullopt;
    }
    return L"\"" + text + L"\"";
}

std::expected<std::wstring, std::error_code> quote_application(const std::filesystem::path& path) {
    auto quoted = quote_path(path);
    if (!quoted) return failed(ERROR_INVALID_NAME);
    DWORD binary_type{};
    if (!GetBinaryTypeW(path.c_str(), &binary_type)) {
        return failed(static_cast<LSTATUS>(GetLastError()));
    }
    return std::move(*quoted);
}

bool same_text(std::wstring_view left, std::wstring_view right) noexcept {
    return left.size() == right.size() && CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

struct RegisteredCandidate {
    Key application;
    Key capabilities;
    std::filesystem::path executable;
};

std::expected<std::optional<RegisteredCandidate>, std::error_code> registered_candidate(HKEY user_hive) {
    const auto registered = registered_capabilities(user_hive);
    if (!registered) {
        if (registered.error().value() == ERROR_UNSUPPORTED_TYPE) return std::nullopt;
        return std::unexpected(registered.error());
    }
    if (!*registered || **registered != capabilities_key) return std::nullopt;

    const auto path = classes_key + std::wstring(editor_file_prog_id);
    auto application = open_key(user_hive, path.c_str(), KEY_READ | KEY_WRITE);
    if (!application) return std::unexpected(application.error());
    if (!*application) return std::nullopt;
    const auto owned = application_class_is_owned(application->get());
    if (!owned) return std::unexpected(owned.error());
    if (!*owned) return std::nullopt;

    auto capabilities = open_key(user_hive, capabilities_key, KEY_SET_VALUE);
    if (!capabilities) return std::unexpected(capabilities.error());
    if (!*capabilities) return std::nullopt;
    const auto executable = read_value(application->get(), executable_value, RRF_RT_REG_SZ);
    if (!executable) return std::unexpected(executable.error());
    if (!*executable) return std::nullopt;
    return RegisteredCandidate{std::move(*application), std::move(*capabilities), **executable};
}

std::expected<bool, std::error_code> registered_command_matches(const RegisteredCandidate& registration) {
    const auto quoted = quote_path(registration.executable);
    if (!quoted) return false;
    const auto command_key = open_key(registration.application.get(), open_command_key);
    if (!command_key) return std::unexpected(command_key.error());
    if (!*command_key) return false;
    const auto command = read_value(command_key->get(), nullptr, RRF_RT_REG_SZ);
    if (!command) return std::unexpected(command.error());
    return *command && same_text(**command, *quoted + L" \"%1\"");
}

AssociationResult save_previous_candidate(HKEY application, const std::filesystem::path& previous,
    const std::filesystem::path& managed) {
    const std::wstring_view original = quote_application(previous) ? std::wstring_view(previous.native()) : std::wstring_view{};
    if (const auto saved = write_value(application, previous_executable_value, std::wstring(original)); !saved) return saved;
    return write_value(application, managed_executable_value, managed.native());
}

AssociationResult write_candidate_location(const RegisteredCandidate& registration, const std::filesystem::path& target,
    const std::wstring& quoted) {
    if (const auto icon = write_value(registration.capabilities.get(), L"ApplicationIcon", quoted + L",0"); !icon) return icon;
    return write_application_location(registration.application.get(), target, quoted);
}

} // namespace

EditorExtensionsResult load_extensions(HKEY user_hive) {
    const auto key = open_key(user_hive, settings_key);
    if (!key) {
        return std::unexpected(key.error());
    }
    if (!*key) {
        return std::vector<std::wstring>{};
    }
    const auto packed = read_value(key->get(), custom_extensions_value, RRF_RT_REG_MULTI_SZ);
    if (!packed) {
        return std::unexpected(packed.error());
    }
    if (!*packed) {
        return std::vector<std::wstring>{};
    }
    std::vector<std::wstring> extensions;
    std::size_t start = 0;
    const auto& data = **packed;
    while (start < data.size() && data[start] != L'\0') {
        const auto end = data.find(L'\0', start);
        if (end == std::wstring::npos) {
            return failed(ERROR_INVALID_DATA);
        }
        extensions.push_back(data.substr(start, end - start));
        start = end + 1;
    }
    return normalize_custom_editor_extensions(extensions);
}

AssociationResult save_extensions(HKEY user_hive, std::span<const std::wstring> custom) {
    std::wstring packed;
    for (const auto& extension : normalize_custom_editor_extensions(custom)) {
        packed.append(extension).push_back(L'\0');
    }
    if (packed.empty()) {
        packed.push_back(L'\0');
    }
    const RegistrationLock lock;
    if (lock.error() != ERROR_SUCCESS) {
        return failed(lock.error());
    }
    const auto key = create_key(user_hive, settings_key);
    if (!key) {
        return std::unexpected(key.error());
    }
    return write_value(key->get(), custom_extensions_value, packed, REG_MULTI_SZ);
}

AssociationResult register_candidate(HKEY user_hive, const std::filesystem::path& executable) {
    const auto normalized_executable = executable.lexically_normal();
    const auto command = quote_application(normalized_executable);
    if (!command) {
        return std::unexpected(command.error());
    }
    const RegistrationLock lock;
    if (lock.error() != ERROR_SUCCESS) {
        return failed(lock.error());
    }
    if (const auto available = check_registered_application(user_hive); !available) {
        return available;
    }
    const auto custom = load_extensions(user_hive);
    if (!custom) {
        return std::unexpected(custom.error());
    }
    const auto application = application_class(user_hive);
    if (!application) {
        return std::unexpected(application.error());
    }
    if (const auto set = write_capabilities(user_hive, *command, *custom); !set) {
        return set;
    }
    const auto applications = create_key(user_hive, registered_applications_key);
    if (!applications) {
        return std::unexpected(applications.error());
    }
    if (const auto title = write_value(application->get(), nullptr, L"EasyMarkdown 文档"); !title) {
        return title;
    }
    if (const auto set = write_application_location(application->get(), normalized_executable, *command); !set) {
        return set;
    }
    return write_value(applications->get(), registered_application_name, capabilities_key);
}

AssociationResult retarget_registered_candidate(HKEY user_hive, const std::filesystem::path& executable) {
    const RegistrationLock lock;
    if (lock.error() != ERROR_SUCCESS) return failed(lock.error());
    const auto registration = registered_candidate(user_hive);
    if (!registration) return std::unexpected(registration.error());
    if (!*registration) return {};
    const auto& current = **registration;
    const auto matches = registered_command_matches(current);
    if (!matches) return std::unexpected(matches.error());
    if (!*matches) return {};
    const auto target = executable.lexically_normal();
    const auto quoted = quote_application(target);
    if (!quoted) return std::unexpected(quoted.error());
    if (!same_text(current.executable.native(), target.native())) {
        if (const auto saved = save_previous_candidate(current.application.get(), current.executable, target); !saved) return saved;
    }
    return write_candidate_location(current, target, *quoted);
}

AssociationResult restore_previous_candidate(HKEY user_hive, const std::filesystem::path& executable) {
    const RegistrationLock lock;
    if (lock.error() != ERROR_SUCCESS) return failed(lock.error());
    const auto registration = registered_candidate(user_hive);
    if (!registration) return std::unexpected(registration.error());
    if (!*registration) return {};
    const auto& current = **registration;
    const auto installed = executable.lexically_normal();
    if (!same_text(current.executable.native(), installed.native())) return {};
    const auto managed = read_value(current.application.get(), managed_executable_value, RRF_RT_REG_SZ);
    if (!managed) return std::unexpected(managed.error());
    if (!*managed || !same_text(**managed, installed.native())) return {};
    const auto matches = registered_command_matches(current);
    if (!matches) return std::unexpected(matches.error());
    if (!*matches) return {};

    const auto previous = read_value(current.application.get(), previous_executable_value, RRF_RT_REG_SZ);
    if (!previous) return std::unexpected(previous.error());
    if (!*previous) return {};
    const auto quoted = quote_application(**previous);
    if (!quoted) return {};
    if (const auto restored = write_candidate_location(current, **previous, *quoted); !restored) return restored;
    for (const auto* value : {managed_executable_value, previous_executable_value}) {
        const auto status = RegDeleteValueW(current.application.get(), value);
        if (status != ERROR_SUCCESS && !missing(status)) return failed(status);
    }
    return {};
}

AssociationResult apply_unassigned_defaults(HKEY user_hive, HKEY machine_hive, std::span<const std::wstring> requested,
    const std::function<bool(std::wstring_view)>& is_unassigned) {
    const auto claims_path = std::wstring(capabilities_key) + L"\\" + file_associations_subkey;
    const auto claims = open_key(user_hive, claims_path.c_str());
    if (!claims) return std::unexpected(claims.error());
    if (!*claims) return failed(ERROR_FILE_NOT_FOUND);
    const auto extensions = owned_claims(claims->get());
    if (!extensions) return std::unexpected(extensions.error());

    AssociationResult result;
    for (const auto& input : requested) {
        const auto extension = normalize_editor_extension(input);
        if (!extension || !std::ranges::contains(*extensions, *extension)) continue;
        const auto applied = set_unassigned_default(user_hive, machine_hive, *extension, is_unassigned);
        if (!applied && result) result = std::unexpected(applied.error());
    }
    return result;
}

} // namespace easymarkdown::platform::file_associations_detail
