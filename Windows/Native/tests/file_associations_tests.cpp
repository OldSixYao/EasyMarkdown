#include "platform/file_associations.h"
#include "platform/file_associations_registry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {

namespace platform = easymarkdown::platform;
namespace registry = platform::file_associations_detail;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void registry_ok(LSTATUS status, const char* message) {
    if (status != ERROR_SUCCESS) {
        throw std::system_error(std::error_code(status, std::system_category()), message);
    }
}

class TestHive {
public:
    TestHive() : path_(L"Software\\EasyMarkdown.AssociationTests." + std::to_wstring(GetCurrentProcessId())
        + L"." + std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(sequence_++)) {
        DWORD created{};
        registry_ok(RegCreateKeyExW(HKEY_CURRENT_USER, path_.c_str(), 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &root_, &created), "create test registry");
        if (created != REG_CREATED_NEW_KEY) {
            RegCloseKey(root_);
            throw std::runtime_error("test registry already existed");
        }
    }

    ~TestHive() {
        RegCloseKey(root_);
        RegDeleteTreeW(HKEY_CURRENT_USER, path_.c_str());
    }

    TestHive(const TestHive&) = delete;
    TestHive& operator=(const TestHive&) = delete;

    [[nodiscard]] HKEY root() const noexcept { return root_; }

private:
    inline static std::atomic<unsigned> sequence_{};
    std::wstring path_;
    HKEY root_{};
};

class RegistryOverride {
public:
    RegistryOverride(HKEY predefined, HKEY test_key) : predefined_(predefined) {
        registry_ok(RegOverridePredefKey(predefined_, test_key), "redirect registry reads within the test process");
    }
    ~RegistryOverride() { RegOverridePredefKey(predefined_, nullptr); }
    RegistryOverride(const RegistryOverride&) = delete;
    RegistryOverride& operator=(const RegistryOverride&) = delete;

private:
    HKEY predefined_;
};

void set_string(HKEY root, const wchar_t* key, const wchar_t* name, const std::wstring& value) {
    HKEY opened{};
    registry_ok(RegCreateKeyExW(root, key, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &opened, nullptr),
        "create local registry test key");
    const LSTATUS status = RegSetValueExW(opened, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(opened);
    registry_ok(status, "set local registry test string");
}

std::wstring read_string(HKEY root, const wchar_t* key, const wchar_t* name) {
    std::array<wchar_t, 512> buffer{};
    DWORD bytes = static_cast<DWORD>(sizeof(buffer));
    registry_ok(RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buffer.data(), &bytes), "read registry test string");
    return buffer.data();
}

std::filesystem::path test_executable() {
    std::wstring path(32'768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    check(length > 0 && length < path.size(), "resolve test program path");
    path.resize(length);
    return path;
}

std::filesystem::path another_executable() {
    std::wstring directory(MAX_PATH, L'\0');
    const auto length = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
    check(length != 0 && length < directory.size(), "resolve a different existing executable");
    directory.resize(length);
    return std::filesystem::path(directory) / L"cmd.exe";
}

class TemporaryExecutable {
public:
    explicit TemporaryExecutable(const std::filesystem::path& source) : path_(std::filesystem::temp_directory_path() /
        (L"EasyMarkdown.AssociationTests." + std::to_wstring(GetCurrentProcessId()) + L"."
            + std::to_wstring(GetTickCount64()) + L".exe")) {
        check(std::filesystem::copy_file(source, path_), "create an isolated executable copy");
    }

    ~TemporaryExecutable() {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    TemporaryExecutable(const TemporaryExecutable&) = delete;
    TemporaryExecutable& operator=(const TemporaryExecutable&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void check_registered_location(HKEY root, const std::filesystem::path& executable) {
    const auto program_key = L"Software\\Classes\\" + std::wstring(platform::editor_file_prog_id);
    const auto quoted = L"\"" + executable.native() + L"\"";
    check(read_string(root, (program_key + L"\\shell\\open\\command").c_str(), nullptr) == quoted + L" \"%1\"",
        "open the file with the registered executable");
    check(read_string(root, (program_key + L"\\DefaultIcon").c_str(), nullptr) == quoted + L",0" &&
        read_string(root, registry::capabilities_key, L"ApplicationIcon") == quoted + L",0",
        "both icons refer to the registered executable");
    check(read_string(root, program_key.c_str(), L"EasyMarkdownExecutable") == executable.native(),
        "record the registered executable");
}

void extension_groups() {
    using namespace std::literals;
    check(platform::normalize_editor_extension(L"\u3000.YmL\r\n") == L"yml", "normalize mixed-case extension");
    check(platform::normalize_editor_extension(L".x_y+z-99") == L"x_y+z-99", "accept punctuation");
    check(platform::normalize_editor_extension(std::wstring(32, L'a')).has_value(), "accept length boundary");
    for (const auto input : {L""sv, L"..md"sv, L"foo.md"sv, L"*.md"sv, L"a/b"sv, L"a\\b"sv,
            L"a;b"sv, L"\u6d4b\u8bd5"sv, L"a\0b"sv, L". spaces"sv}) {
        check(!platform::normalize_editor_extension(input), "reject invalid extension");
    }
    check(!platform::normalize_editor_extension(std::wstring(33, L'a')), "reject length overflow");

    const std::vector<std::wstring> custom{L".Log", L"MDOWN", L"yaml", L"log", L".foo+", L"*"};
    const auto files = platform::editor_file_types(custom);
    check(files.size() == 13 && files[0].custom && files[0].extensions[0] == L"foo+", "newest custom is first");
    check(files[1].custom && files[1].extensions[0] == L"log", "remove duplicate custom extensions");
    check(files[2].extensions == std::vector<std::wstring>({L"md", L"markdown", L"mdown", L"mkd"}), "Markdown aliases");
    check(files[6].extensions == std::vector<std::wstring>({L"yaml", L"yml"}), "YAML aliases");
    const std::vector<platform::EditorFileType> overlapping{files[0], files[2], files[2]};
    check(platform::editor_extensions(overlapping).size() == 5, "deduplicate selected extensions");
}

void live_status_model() {
    const auto exe = test_executable();
    const platform::EditorFileType type{L"YAML", {L"yaml", L"yml"}};
    const auto owned = platform::DefaultFileHandler{std::wstring(platform::editor_file_prog_id), exe,
        L"EasyMarkdown"};
    const auto same = platform::DefaultFileHandler{L"Applications\\EasyMarkdown.exe", exe, L"EasyMarkdown"};
    const auto foreign = platform::DefaultFileHandler{L"Example.Editor", exe.parent_path() / L"Other" / exe.filename(),
        L"Test editor"};
    using platform::AssociationState;
    using Result = std::optional<platform::DefaultFileHandler>;

    const auto unset = platform::editor_association(type, exe, [](std::wstring_view) -> Result { return {}; });
    check(unset.state == AssociationState::unset && unset.application_name.empty(), "missing handlers are unset");
    check(unset.pending_extensions == type.extensions, "include every unset extension in the pending list");
    const auto other = platform::editor_association(type, exe, [&](std::wstring_view) -> Result { return foreign; });
    check(other.state == AssociationState::other && other.application_name == L"Test editor"
        && !other.multiple_applications, "same filename alone cannot identify the current application");
    const auto partial = platform::editor_association(type, exe, [&](std::wstring_view extension) -> Result {
        return extension == L"yaml" ? owned : foreign;
    });
    check(partial.state == AssociationState::partial && partial.multiple_applications, "detect partially set aliases");
    check(partial.pending_extensions == std::vector<std::wstring>{L"yml"}, "skip an alias already using EasyMarkdown");
    const auto partial_unset = platform::editor_association(type, exe, [&](std::wstring_view extension) -> Result {
        return extension == L"yaml" ? Result(owned) : std::nullopt;
    });
    check(partial_unset.state == AssociationState::partial && !partial_unset.multiple_applications,
        "do not label an unset alias as an additional application");
    check(partial_unset.pending_extensions == partial.pending_extensions, "include unset aliases in partial associations");
    const auto current = platform::editor_association(type, exe, [&](std::wstring_view extension) -> Result {
        return extension == L"yaml" ? owned : same;
    });
    check(current.state == AssociationState::current && current.application_name == L"EasyMarkdown"
        && !current.multiple_applications, "recognize owned ProgID and actual executable path");
    check(current.pending_extensions.empty(), "no pending extensions once every alias uses EasyMarkdown");

    const platform::EditorFileType duplicate_aliases{L"YAML", {L".YAML", L"yaml", L"yml", L".YML"}};
    const auto duplicate = platform::editor_association(duplicate_aliases, exe,
        [&](std::wstring_view) -> Result { return foreign; });
    check(duplicate.pending_extensions == type.extensions, "normalize and deduplicate pending extensions");
}

void stale_registration_status() {
    const auto executable = test_executable();
    const platform::EditorFileType type{L"Markdown", {L"md"}};
    const auto missing = executable.parent_path() / L"missing-test-program.exe";
    for (const auto& target : {std::filesystem::path{}, missing}) {
        const auto association = platform::editor_association(type, executable, [&](std::wstring_view) {
            return platform::DefaultFileHandler{std::wstring(platform::editor_file_prog_id), target, L"EasyMarkdown"};
        });
        check(association.state == platform::AssociationState::unset && association.pending_extensions == type.extensions,
            "an owned association with no runnable program needs repair");
    }
    const auto previous = platform::editor_association(type, executable, [](std::wstring_view) {
        return platform::DefaultFileHandler{std::wstring(platform::editor_file_prog_id), another_executable(), L"EasyMarkdown"};
    });
    check(previous.state == platform::AssociationState::other_copy && previous.pending_extensions == type.extensions,
        "offer to switch when the registered executable still exists at a different path");
}

void persistence_and_registration() {
    const TestHive hive;
    const HKEY root = hive.root();
    check(registry::load_extensions(root).value().empty(), "new workspace has no custom extensions");
    const std::vector<std::wstring> supplied{L".lOg", L"log", L"Md", L"a+b", L"a\\b"};
    check(registry::save_extensions(root, supplied).has_value(), "save custom extensions");
    check(registry::load_extensions(root).value() == std::vector<std::wstring>({L"log", L"a+b"}), "persist validated custom extensions");

    const auto exe = test_executable();
    constexpr wchar_t markdown_class[] = L"Software\\Classes\\.md";
    constexpr wchar_t markdown_user_choice[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.md\\UserChoice";
    constexpr wchar_t markdown_open_with[] = L"Software\\Classes\\.md\\OpenWithProgids";
    constexpr wchar_t log_open_with[] = L"Software\\Classes\\.log\\OpenWithProgids";
    constexpr wchar_t file_claims[] = L"Software\\EasyMarkdown\\Capabilities\\FileAssociations";
    const std::wstring program_key = L"Software\\Classes\\" + std::wstring(platform::editor_file_prog_id);
    set_string(root, markdown_class, nullptr, L"Existing.Markdown");
    set_string(root, markdown_user_choice, L"ProgId", L"Chosen.Markdown");
    set_string(root, markdown_open_with, L"Existing.Markdown", L"");
    set_string(root, log_open_with, L"Existing.Log", L"");

    const auto registration = registry::register_candidate(root, exe);
    check(registration.has_value(), "register candidate in isolated hive");
    check(read_string(root, registry::registered_applications_key, registry::registered_application_name)
        == registry::capabilities_key, "default app capabilities are discoverable");
    check(read_string(root, (program_key + L"\\shell\\open\\command").c_str(), nullptr)
        == L"\"" + exe.native() + L"\" \"%1\"", "quote executable and opened filename separately");
    check(read_string(root, file_claims, L".md") == platform::editor_file_prog_id, "register built-in file type");
    check(read_string(root, file_claims, L".log") == platform::editor_file_prog_id, "register custom file type");
    check(read_string(root, markdown_class, nullptr) == L"Existing.Markdown", "keep existing class default");
    check(read_string(root, markdown_user_choice, L"ProgId") == L"Chosen.Markdown", "keep the user choice");
    check(read_string(root, markdown_open_with, L"Existing.Markdown").empty(), "keep other Open With entries");
    check(RegGetValueW(root, markdown_open_with, platform::editor_file_prog_id.data(), RRF_RT_ANY,
        nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND, "do not write into extension keys");

    check(registry::save_extensions(root, {}).has_value(), "remove saved custom extensions");
    check(registry::load_extensions(root).value().empty(), "empty custom extensions round trip");
    check(registry::register_candidate(root, exe).has_value(), "update candidate registrations");
    check(RegGetValueW(root, file_claims, L".log", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND,
        "remove obsolete capability");
    check(read_string(root, log_open_with, L"Existing.Log").empty(), "keep other candidates after removal");
    check(read_string(root, markdown_user_choice, L"ProgId") == L"Chosen.Markdown", "refresh does not alter selection");

    const auto previous = another_executable();
    const auto open_command = program_key + L"\\shell\\open\\command";
    const auto previous_command = L"\"" + previous.native() + L"\" \"%1\"";
    set_string(root, program_key.c_str(), L"EasyMarkdownExecutable", previous.native());
    set_string(root, open_command.c_str(), nullptr, previous_command);
    const std::vector<std::wstring> latest{L"newcustom"};
    check(registry::save_extensions(root, latest).has_value(), "save a custom extension after another copy opened settings");
    set_string(root, file_claims, L".md", L"Foreign.Markdown");
    const auto conflict = registry::register_candidate(root, exe);
    check(!conflict && conflict.error().value() == ERROR_ALREADY_EXISTS && read_string(root, open_command.c_str(), nullptr) == previous_command,
        "leave the prior launch command active when a foreign capability conflicts with registration");
    check(read_string(root, file_claims, L".md") == L"Foreign.Markdown" &&
        RegGetValueW(root, file_claims, L".newcustom", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND,
        "check all existing claims before adding a new claim");
    set_string(root, file_claims, L".md", std::wstring(platform::editor_file_prog_id));
    check(registry::register_candidate(root, exe).has_value(), "explicit registration switches the owned class even if the old path still exists");
    check(read_string(root, file_claims, L".newcustom") == platform::editor_file_prog_id, "register the currently saved custom extensions");
    check(read_string(root, open_command.c_str(), nullptr) == L"\"" + exe.native() + L"\" \"%1\"",
        "open documents associated with the class in the current copy");
    check(read_string(root, (program_key + L"\\DefaultIcon").c_str(), nullptr) == L"\"" + exe.native() + L"\",0",
        "switch the registered icon along with the open command");
    check(read_string(root, program_key.c_str(), L"EasyMarkdownExecutable") == exe.native(), "record the new installation path");
    check(read_string(root, markdown_user_choice, L"ProgId") == L"Chosen.Markdown", "switching copies does not alter a user choice");
    set_string(root, program_key.c_str(), L"EasyMarkdownExecutable", (exe.parent_path() / L"previous.exe").native());
    check(registry::register_candidate(root, exe).has_value(), "repair an obsolete installation path");
    check(read_string(root, program_key.c_str(), L"EasyMarkdownExecutable") == exe.native(), "remember the repaired path");
    check(read_string(root, markdown_user_choice, L"ProgId") == L"Chosen.Markdown", "repair preserves the user choice");
}

void direct_defaults_preserve_existing_associations() {
    const TestHive user;
    const TestHive machine;
    const auto root = user.root();
    const auto no_default = [](std::wstring_view extension) { return extension != L"cfg"; };
    const std::vector<std::wstring> custom{L"samplelog", L"emptyclass", L"unselected"};
    check(registry::save_extensions(root, custom).has_value(), "save the custom file types for the direct action");
    check(registry::register_candidate(root, test_executable()).has_value(), "register the app for the direct action");

    constexpr wchar_t md_class[] = L"Software\\Classes\\.md";
    constexpr wchar_t md_choice[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.md\\UserChoice";
    constexpr wchar_t xml_class[] = L"Software\\Classes\\.xml";
    constexpr wchar_t txt_class[] = L"Software\\Classes\\.txt";
    constexpr wchar_t cfg_class[] = L"Software\\Classes\\.cfg";
    constexpr wchar_t ini_class[] = L"Software\\Classes\\.ini";
    constexpr wchar_t toml_shell[] = L"Software\\Classes\\.toml\\shell\\open\\command";
    constexpr wchar_t empty_class[] = L"Software\\Classes\\.emptyclass";
    set_string(root, md_choice, L"ProgId", L"Chosen.Markdown");
    set_string(root, xml_class, nullptr, L"Another.XML");
    set_string(machine.root(), txt_class, nullptr, L"System.Text");
    set_string(machine.root(), ini_class, L"PerceivedType", L"text");
    set_string(root, toml_shell, nullptr, L"Existing command");
    set_string(root, empty_class, nullptr, L"");
    set_string(root, empty_class, L"PerceivedType", L"text");
    set_string(root, L"Software\\Classes\\.emptyclass\\OpenWithProgids", L"Other.Editor", L"");

    const std::vector<std::wstring> requested{L".MARKDOWN", L"samplelog", L"emptyclass", L"md", L"xml", L"txt", L"ini", L"toml", L"cfg",
        L"unknownext", L"\\invalid"};
    check(registry::apply_unassigned_defaults(root, machine.root(), requested, no_default).has_value(),
        "apply eligible types without editing an existing association");
    for (const wchar_t* key : {L"Software\\Classes\\.markdown", L"Software\\Classes\\.samplelog", empty_class}) {
        check(read_string(root, key, nullptr) == platform::editor_file_prog_id, "assign a claimed extension with no default");
    }
    check(read_string(root, empty_class, L"PerceivedType") == L"text", "preserve existing extension metadata");
    check(read_string(root, L"Software\\Classes\\.emptyclass\\OpenWithProgids", L"Other.Editor").empty(), "preserve other candidates");
    check(read_string(root, L"Software\\Classes\\.emptyclass\\OpenWithProgids", platform::editor_file_prog_id.data()).empty(),
        "publish the direct association in the Open With list");
    check(read_string(root, md_choice, L"ProgId") == L"Chosen.Markdown", "preserve the user's protected choice");
    check(read_string(root, xml_class, nullptr) == L"Another.XML", "preserve an existing class default");
    check(read_string(machine.root(), txt_class, nullptr) == L"System.Text", "keep the machine default intact");
    check(read_string(root, toml_shell, nullptr) == L"Existing command", "preserve a legacy direct open command");
    for (const auto* key : {md_class, txt_class, cfg_class, ini_class, L"Software\\Classes\\.toml", L"Software\\Classes\\.unselected",
            L"Software\\Classes\\.unknownext", L"Software\\Classes\\.invalid"}) {
        const auto status = RegGetValueW(root, key, nullptr, RRF_RT_ANY, nullptr, nullptr, nullptr);
        check(status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND, "skip selected, unclaimed and out-of-scope defaults");
    }
    check(registry::apply_unassigned_defaults(root, machine.root(), requested, no_default).has_value(), "repeat the same request safely");
}

void shell_resolves_direct_default() {
    const TestHive user;
    const TestHive machine;
    const auto exe = test_executable();
    const auto old_exe = another_executable();
    const std::vector<std::wstring> requested{L"em-association-test-" + std::to_wstring(GetCurrentProcessId())};
    check(registry::save_extensions(user.root(), requested).has_value(), "save the test extension");
    check(registry::register_candidate(user.root(), old_exe).has_value(), "register a previous executable in the test hive");
    HKEY raw{};
    registry_ok(RegOpenKeyExW(user.root(), L"Software\\Classes", 0, KEY_READ, &raw), "open isolated file classes");
    const std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> classes(raw, &RegCloseKey);
    const RegistryOverride isolated_classes(HKEY_CLASSES_ROOT, classes.get());
    const RegistryOverride isolated_user(HKEY_CURRENT_USER, user.root());

    const auto unassigned = [](std::wstring_view extension) { return !platform::query_default_file_handler(extension); };
    check(unassigned(requested.front()), "the shell reports no default before applying the association");
    check(registry::apply_unassigned_defaults(user.root(), machine.root(), requested, unassigned).has_value(),
        "write a direct file class association using the isolated registry");
    const auto previous = platform::query_default_file_handler(requested.front());
    check(previous && previous->prog_id == platform::editor_file_prog_id && std::filesystem::equivalent(previous->executable, old_exe),
        "the shell resolves the previously registered executable");
    check(registry::retarget_registered_candidate(user.root(), exe).has_value(),
        "switch the installed launch path while keeping the same ProgID");
    const auto handler = platform::query_default_file_handler(requested.front());
    check(handler && handler->prog_id == platform::editor_file_prog_id && std::filesystem::equivalent(handler->executable, exe),
        "the existing extension opens the current executable after registration is refreshed");
    check(registry::restore_previous_candidate(user.root(), exe).has_value(), "restore the previous launch path during uninstall");
    const auto restored = platform::query_default_file_handler(requested.front());
    check(restored && restored->prog_id == platform::editor_file_prog_id && std::filesystem::equivalent(restored->executable, old_exe),
        "the same shell association opens the previous executable after uninstall");
}

void retargeting_keeps_custom_claims_and_defaults() {
    const TestHive hive;
    const auto root = hive.root();
    const auto previous = another_executable();
    const auto executable = test_executable();
    constexpr wchar_t file_claims[] = L"Software\\EasyMarkdown\\Capabilities\\FileAssociations";
    constexpr wchar_t markdown_class[] = L"Software\\Classes\\.md";
    constexpr wchar_t text_choice[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.txt\\UserChoice";
    constexpr wchar_t text_open_with[] = L"Software\\Classes\\.txt\\OpenWithProgids";
    const std::vector<std::wstring> registered{L"oldcustom"};
    const std::vector<std::wstring> saved{L"newcustom"};
    check(std::filesystem::exists(previous), "the previous installed path is still available");
    check(registry::save_extensions(root, registered).has_value(), "save the registered custom type");
    check(registry::register_candidate(root, previous).has_value(), "register the previous executable");
    check(registry::save_extensions(root, saved).has_value(), "save a different list for the next explicit registration");
    set_string(root, markdown_class, nullptr, std::wstring(platform::editor_file_prog_id));
    set_string(root, text_choice, L"ProgId", L"Other.TextEditor");
    set_string(root, text_choice, L"Hash", L"Unchanged test selection");
    set_string(root, text_open_with, L"Other.TextEditor", L"");

    check(registry::retarget_registered_candidate(root, executable).has_value(), "retarget existing registration");
    check_registered_location(root, executable);
    const auto check_choices = [&] {
        check(read_string(root, registry::registered_applications_key, registry::registered_application_name) == registry::capabilities_key,
            "preserve the application registration");
        check(read_string(root, file_claims, L".oldcustom") == platform::editor_file_prog_id &&
            RegGetValueW(root, file_claims, L".newcustom", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND &&
            registry::load_extensions(root).value() == saved, "preserve existing claims and pending custom types independently");
        check(read_string(root, markdown_class, nullptr) == platform::editor_file_prog_id &&
            read_string(root, text_choice, L"ProgId") == L"Other.TextEditor" &&
            read_string(root, text_choice, L"Hash") == L"Unchanged test selection" &&
            read_string(root, text_open_with, L"Other.TextEditor").empty(), "keep default selections and other Open With entries");
    };
    check_choices();
    check(registry::retarget_registered_candidate(root, executable).has_value(), "reinstall into the same path");
    check(registry::restore_previous_candidate(root, executable).has_value(), "restore the older runnable executable after reinstall");
    check_registered_location(root, previous);
    check_choices();
}

void retargeting_skips_absent_and_foreign_registrations() {
    const TestHive hive;
    const auto root = hive.root();
    const auto executable = test_executable();
    check(registry::retarget_registered_candidate(root, executable).has_value(), "skip when no registration exists");
    DWORD subkeys{}, values{};
    registry_ok(RegQueryInfoKeyW(root, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr,
        &values, nullptr, nullptr, nullptr, nullptr), "inspect the empty test registry");
    check(subkeys == 0 && values == 0, "retargeting does not create a registration");

    const auto previous = another_executable();
    const auto quoted = L"\"" + previous.native() + L"\"";
    const auto program_key = L"Software\\Classes\\" + std::wstring(platform::editor_file_prog_id);
    const auto command = program_key + L"\\shell\\open\\command";
    set_string(root, registry::registered_applications_key, registry::registered_application_name, registry::capabilities_key);
    set_string(root, registry::capabilities_key, L"ApplicationIcon", quoted + L",0");
    set_string(root, L"Software\\EasyMarkdown\\Capabilities\\FileAssociations", L".txt", std::wstring(platform::editor_file_prog_id));
    set_string(root, program_key.c_str(), nullptr, L"Foreign program class");
    set_string(root, program_key.c_str(), L"EasyMarkdownExecutable", previous.native());
    set_string(root, (program_key + L"\\DefaultIcon").c_str(), nullptr, quoted + L",0");
    set_string(root, command.c_str(), nullptr, quoted + L" \"%1\"");
    check(registry::retarget_registered_candidate(root, executable).has_value(), "skip an unmarked program class");
    check_registered_location(root, previous);
    check(RegGetValueW(root, program_key.c_str(), L"EasyMarkdownOwner", RRF_RT_ANY,
            nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND, "leave the unmarked class unchanged");
    set_string(root, program_key.c_str(), L"EasyMarkdownOwner", L"Other program owner");
    check(registry::retarget_registered_candidate(root, executable).has_value(), "skip a differently marked program class");
    check_registered_location(root, previous);
    check(read_string(root, program_key.c_str(), L"EasyMarkdownOwner") == L"Other program owner", "preserve foreign ownership");
}

void restoration_preserves_a_different_current_registration() {
    const TestHive hive;
    const auto root = hive.root();
    const auto installed = test_executable();
    const auto previous = another_executable();
    const auto other_copy = previous.parent_path() / L"where.exe";
    constexpr wchar_t file_claims[] = L"Software\\EasyMarkdown\\Capabilities\\FileAssociations";
    constexpr wchar_t user_choice[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.txt\\UserChoice";
    const std::vector<std::wstring> custom{L"manualchoice"};
    set_string(root, user_choice, L"ProgId", L"Other.TextEditor");
    set_string(root, user_choice, L"Hash", L"Unchanged test selection");
    check(registry::save_extensions(root, custom).has_value(), "save another custom type");
    check(registry::register_candidate(root, previous).has_value(), "register the previous executable");
    check(registry::restore_previous_candidate(root, previous).has_value(), "skip restoration without a prior migration");
    check(registry::restore_previous_candidate(root, installed).has_value(), "leave an installation that was never taken over alone");
    check_registered_location(root, previous);

    check(registry::retarget_registered_candidate(root, installed).has_value(), "migrate to the installed path");
    check(registry::restore_previous_candidate(root, other_copy).has_value(), "skip uninstall of a different path");
    check_registered_location(root, installed);

    check(registry::register_candidate(root, other_copy).has_value(), "explicitly register a different current executable");
    check(registry::restore_previous_candidate(root, installed).has_value(), "skip uninstall after the association switched copies");
    check_registered_location(root, other_copy);
    check(read_string(root, file_claims, L".manualchoice") == platform::editor_file_prog_id &&
        read_string(root, user_choice, L"ProgId") == L"Other.TextEditor" &&
        read_string(root, user_choice, L"Hash") == L"Unchanged test selection", "preserve custom claims and protected defaults");
}

void restoration_skips_a_missing_previous_executable() {
    const TestHive hive;
    const auto root = hive.root();
    const auto installed = test_executable();
    const TemporaryExecutable previous(another_executable());
    check(registry::register_candidate(root, previous.path()).has_value(), "register a disposable executable");
    check(registry::retarget_registered_candidate(root, installed).has_value(), "migrate while the older copy is still runnable");
    check(std::filesystem::remove(previous.path()), "remove the older copy before uninstalling");
    check(registry::restore_previous_candidate(root, installed).has_value(), "skip the vanished previous executable");
    check_registered_location(root, installed);
}

void restoration_preserves_overridden_open_command() {
    const TestHive hive;
    const auto root = hive.root();
    const auto installed = test_executable();
    const auto previous = another_executable();
    const auto alternate = L"\"" + (previous.parent_path() / L"where.exe").native() + L"\" \"%1\"";
    const auto program_key = L"Software\\Classes\\" + std::wstring(platform::editor_file_prog_id);
    const auto open_command = program_key + L"\\shell\\open\\command";
    check(registry::register_candidate(root, previous).has_value(), "register the previous executable");
    check(registry::retarget_registered_candidate(root, installed).has_value(), "migrate to the installed path");
    set_string(root, open_command.c_str(), nullptr, alternate);

    check(registry::restore_previous_candidate(root, installed).has_value(), "skip when the open command changed independently");
    check(read_string(root, open_command.c_str(), nullptr) == alternate, "keep the actual open command chosen by the user");
    check(read_string(root, program_key.c_str(), L"EasyMarkdownExecutable") == installed.native(),
        "do not alter the separate registered path when the open command overrides it");
}

void registration_guards() {
    const TestHive hive;
    const HKEY root = hive.root();
    check(!registry::register_candidate(root, std::filesystem::path(L"relative.exe")), "reject relative app path");
    check(!registry::register_candidate(root, test_executable().parent_path() / L"missing-test-program.exe"),
        "reject missing application");
    set_string(root, registry::registered_applications_key, registry::registered_application_name, L"Software\\Other\\Capabilities");
    const auto conflict = registry::register_candidate(root, test_executable());
    check(!conflict && conflict.error().value() == ERROR_ALREADY_EXISTS, "guard existing foreign registrations");
    check(read_string(root, registry::registered_applications_key, registry::registered_application_name)
        == L"Software\\Other\\Capabilities", "do not overwrite foreign registration");

    const TestHive program_hive;
    const std::wstring program_key = L"Software\\Classes\\" + std::wstring(platform::editor_file_prog_id);
    set_string(program_hive.root(), program_key.c_str(), nullptr, L"Foreign program class");
    const auto foreign_program = registry::register_candidate(program_hive.root(), test_executable());
    check(!foreign_program && foreign_program.error().value() == ERROR_ALREADY_EXISTS, "guard existing foreign program class");
    check(read_string(program_hive.root(), program_key.c_str(), nullptr) == L"Foreign program class",
        "preserve the foreign description");
}

void readonly_shell_query() {
    check(!platform::query_default_file_handler(L"sample.md"), "reject filename before invoking shell lookup");
    const auto unknown = platform::query_default_file_handler(L".easymarkdown-check-" + std::to_wstring(GetCurrentProcessId()));
    check(!unknown, "unknown extension does not inherit the shell's Unknown handler");
    if (const auto handler = platform::query_default_file_handler(L".txt")) {
        check(!handler->name.empty() || !handler->executable.empty() || !handler->prog_id.empty(), "lookup returns an identifiable handler");
    }
}

} // namespace

int main() {
    const std::pair<const char*, void (*)()> tests[]{
        {"extension groups", extension_groups}, {"association state", live_status_model},
        {"stale registration status", stale_registration_status},
        {"isolated registration and persistence", persistence_and_registration},
        {"direct defaults preserve existing associations", direct_defaults_preserve_existing_associations},
        {"shell resolves direct default", shell_resolves_direct_default},
        {"retargeting keeps custom claims and defaults", retargeting_keeps_custom_claims_and_defaults},
        {"retargeting skips absent and foreign registrations", retargeting_skips_absent_and_foreign_registrations},
        {"restoration preserves a different current registration", restoration_preserves_a_different_current_registration},
        {"restoration skips a missing previous executable", restoration_skips_a_missing_previous_executable},
        {"restoration preserves an overridden open command", restoration_preserves_overridden_open_command},
        {"registration guards", registration_guards}, {"read-only shell query", readonly_shell_query},
    };
    try {
        for (const auto& [name, run] : tests) {
            run();
            std::cout << "PASS " << name << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
