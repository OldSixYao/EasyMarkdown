#include "platform/preferences.h"
#include "platform/document_fonts.h"
#include "platform/draft_store_io.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace easymarkdown::platform {
namespace {

constexpr std::array<std::string_view, 3> appearance_names{"system", "light", "dark"};
constexpr std::array<std::string_view, 4> language_names{"system", "zh-Hans", "zh-Hant", "en"};
constexpr std::string_view file_header = "version=1";
constexpr std::string_view font_family_key = "font-family";
constexpr std::size_t maximum_file_bytes = 4096;
constexpr std::size_t maximum_path_units = 32767;

struct CloseFile {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using FileHandle = std::unique_ptr<void, CloseFile>;

struct StagedFile {
    const std::filesystem::path& path;
    bool owned{false};
    ~StagedFile() {
        if (owned) {
            DeleteFileW(path.c_str());
        }
    }
};

std::unexpected<std::error_code> os_error(DWORD code = GetLastError()) noexcept {
    return std::unexpected(std::error_code(static_cast<int>(code), std::system_category()));
}

template <typename Option, std::size_t Size>
Option parsed_option(std::string_view value, const std::array<std::string_view, Size>& names, Option fallback) {
    const auto match = std::ranges::find(names, value);
    return match == names.end() ? fallback : static_cast<Option>(match - names.begin());
}

int parsed_int(std::string_view value, int fallback) noexcept {
    int number{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
    return error == std::errc{} && end == value.data() + value.size() ? number : fallback;
}

bool parsed_bool(std::string_view value, bool fallback) noexcept {
    return value == "1" || (value != "0" && fallback);
}

bool valid_width(int width) noexcept {
    return width == static_cast<int>(ReaderWidth::full) || width == static_cast<int>(ReaderWidth::compact) ||
        width == static_cast<int>(ReaderWidth::standard) || width == static_cast<int>(ReaderWidth::wide);
}

bool valid_reader_size(int size) noexcept {
    return size >= minimum_reader_font_size && size <= maximum_reader_font_size;
}

bool valid_editor_size(int size) noexcept {
    return size >= minimum_editor_font_size && size <= maximum_editor_font_size;
}

void read_font_family(std::optional<std::wstring>& target, std::string_view value) {
    if (value.size() > maximum_document_font_family * 3) return;
    auto family = workspace_storage::decode_utf8(value);
    if (family && valid_document_font_family(*family)) target = std::move(*family);
}

struct SavedFontFamily {
    std::optional<std::wstring> shared;
    std::optional<std::wstring> reader;
    std::optional<std::wstring> editor;

    void read(std::string_view key, std::string_view value) {
        if (key == font_family_key) read_font_family(shared, value);
        else if (key == "reader-font-family") read_font_family(reader, value);
        else if (key == "editor-font-family") read_font_family(editor, value);
    }

    std::wstring take() && {
        if (shared) return std::move(*shared);
        if (reader && !reader->empty()) return std::move(*reader);
        return std::move(editor).value_or(std::wstring{});
    }
};

void read_field(Preferences& result, SavedFontFamily& font, std::string_view name, std::string_view value) {
    if (name == "appearance") {
        result.appearance = parsed_option(value, appearance_names, result.appearance);
    } else if (name == "language") {
        result.language = parsed_option(value, language_names, result.language);
    } else if (name == "reader-width") {
        const int width = parsed_int(value, -1);
        if (valid_width(width)) {
            result.reader_width = static_cast<ReaderWidth>(width);
        }
    } else if (name == "reader-font-size") {
        const int size = parsed_int(value, -1);
        if (valid_reader_size(size)) {
            result.reader_font_size = size;
        }
    } else if (name == "editor-font-size") {
        const int size = parsed_int(value, -1);
        if (valid_editor_size(size)) {
            result.editor_font_size = size;
        }
    } else if (name == "show-line-numbers") {
        result.show_line_numbers = parsed_bool(value, result.show_line_numbers);
    } else if (name == "document-tabs") {
        result.document_tabs_enabled = parsed_bool(value, result.document_tabs_enabled);
    } else if (name == "remote-images") {
        result.remote_images = parsed_bool(value, result.remote_images);
    } else if (name == "automatic-updates") {
        result.automatic_updates = parsed_bool(value, result.automatic_updates);
    } else {
        font.read(name, value);
    }
}

std::string_view next_line(std::string_view& text) noexcept {
    const auto newline = text.find('\n');
    auto line = text.substr(0, newline);
    if (line.ends_with('\r')) {
        line.remove_suffix(1);
    }
    text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
    return line;
}

Preferences deserialize(std::string_view text) {
    if (next_line(text) != file_header) {
        return {};
    }
    Preferences result;
    SavedFontFamily font;
    while (!text.empty()) {
        const auto line = next_line(text);
        const auto split = line.find('=');
        if (split != std::string_view::npos) {
            read_field(result, font, line.substr(0, split), line.substr(split + 1));
        }
    }
    result.font_family = std::move(font).take();
    return result;
}

std::expected<std::string, std::error_code> serialize(const Preferences& settings) {
    const auto appearance = static_cast<std::size_t>(settings.appearance);
    const auto language = static_cast<std::size_t>(settings.language);
    const auto width = static_cast<int>(settings.reader_width);
    if (appearance >= appearance_names.size() || language >= language_names.size() || !valid_width(width) ||
        !valid_reader_size(settings.reader_font_size) || !valid_editor_size(settings.editor_font_size) ||
        !valid_document_font_family(settings.font_family)) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    const auto family = workspace_storage::encode_utf8(settings.font_family);
    if (!family) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    std::string text(file_header);
    const auto append = [&](std::string_view key, std::string_view value) {
        text.append("\n").append(key).append("=").append(value);
    };
    append("appearance", appearance_names[appearance]);
    append("language", language_names[language]);
    append("reader-width", std::to_string(width));
    append("reader-font-size", std::to_string(settings.reader_font_size));
    append("editor-font-size", std::to_string(settings.editor_font_size));
    append(font_family_key, *family);
    append("show-line-numbers", settings.show_line_numbers ? "1" : "0");
    append("document-tabs", settings.document_tabs_enabled ? "1" : "0");
    append("remote-images", settings.remote_images ? "1" : "0");
    append("automatic-updates", settings.automatic_updates ? "1" : "0");
    text.push_back('\n');
    return text;
}

std::expected<FileHandle, std::error_code> write_staged_file(StagedFile& staging, std::string_view contents) {
    const auto handle = CreateFileW(staging.path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return os_error();
    }
    FileHandle file(handle);
    staging.owned = true;
    DWORD written{};
    if (!WriteFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr)) {
        return os_error();
    }
    if (written != contents.size()) {
        return os_error(ERROR_WRITE_FAULT);
    }
    if (!FlushFileBuffers(file.get())) {
        return os_error();
    }
    return file;
}

std::expected<void, std::error_code> install_staged_file(FileHandle file, StagedFile& staging,
    const std::filesystem::path& destination) {
    const auto& name = destination.native();
    const auto bytes = name.size() * sizeof(wchar_t);
    const auto space = offsetof(FILE_RENAME_INFO, FileName) + bytes + sizeof(wchar_t);
    auto buffer = std::make_unique<std::byte[]>(space);
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(buffer.get());
    rename->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    rename->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(buffer.get() + offsetof(FILE_RENAME_INFO, FileName), name.c_str(), bytes + sizeof(wchar_t));
    if (!SetFileInformationByHandle(file.get(), FileRenameInfoEx, rename, static_cast<DWORD>(space))) {
        const auto error = GetLastError();
        if (error != ERROR_INVALID_PARAMETER && error != ERROR_NOT_SUPPORTED && error != ERROR_INVALID_FUNCTION) {
            return os_error(error);
        }
        file.reset();
        if (!MoveFileExW(staging.path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return os_error();
        }
    }
    staging.owned = false;
    return {};
}

bool same_tag(std::wstring_view tag, std::wstring_view expected) noexcept {
    return tag.size() == expected.size() && CompareStringOrdinal(tag.data(), static_cast<int>(tag.size()),
        expected.data(), static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
}

std::optional<AppLanguage> language_for_tag(std::wstring_view tag) noexcept {
    const auto first_separator = tag.find_first_of(L"-_");
    const auto primary = tag.substr(0, first_separator);
    if (same_tag(primary, L"en")) {
        return AppLanguage::english;
    }
    const bool cantonese = same_tag(primary, L"yue");
    if (!cantonese && !same_tag(primary, L"zh")) {
        return std::nullopt;
    }
    auto result = cantonese ? AppLanguage::traditional_chinese : AppLanguage::simplified_chinese;
    while (tag.find_first_of(L"-_") != std::wstring_view::npos) {
        tag.remove_prefix(tag.find_first_of(L"-_") + 1);
        const auto part = tag.substr(0, tag.find_first_of(L"-_"));
        if (same_tag(part, L"Hans") || same_tag(part, L"CHS")) {
            return AppLanguage::simplified_chinese;
        }
        if (same_tag(part, L"Hant") || same_tag(part, L"CHT")) {
            return AppLanguage::traditional_chinese;
        }
        if (same_tag(part, L"TW") || same_tag(part, L"HK") || same_tag(part, L"MO")) {
            result = AppLanguage::traditional_chinese;
        }
    }
    return result;
}

} // namespace

std::filesystem::path preferences_file() {
    PWSTR folder{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &folder))) {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned_folder(folder, &CoTaskMemFree);
    return std::filesystem::path(owned_folder.get()) / L"EasyMarkdown" / L"preferences.ini";
}

Preferences load_preferences(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return {};
    }
    const FileHandle file(raw);
    std::array<char, maximum_file_bytes + 1> data;
    DWORD read{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK ||
        !ReadFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &read, nullptr) || read > maximum_file_bytes) {
        return {};
    }
    return deserialize({data.data(), read});
}

std::expected<void, std::error_code> save_preferences(const std::filesystem::path& path, const Preferences& settings) {
    if (path.empty() || !path.has_filename()) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    const auto contents = serialize(settings);
    if (!contents) {
        return std::unexpected(contents.error());
    }
    std::error_code error;
    auto destination = std::filesystem::absolute(path, error);
    if (error || destination.native().size() >= maximum_path_units) {
        return std::unexpected(error ? error : std::make_error_code(std::errc::filename_too_long));
    }
    destination.make_preferred();
    const auto parent = destination.parent_path();
    std::filesystem::create_directories(parent, error);
    if (error) {
        return std::unexpected(error);
    }
    GUID id{};
    wchar_t name[39]{};
    if (const auto result = CoCreateGuid(&id); FAILED(result)) {
        return os_error(static_cast<DWORD>(result));
    }
    if (StringFromGUID2(id, name, static_cast<int>(std::size(name))) == 0) {
        return os_error(ERROR_INVALID_NAME);
    }
    const auto temporary = parent / (std::wstring(L".preferences-") + name + L".tmp");
    StagedFile staging{temporary};
    auto result = write_staged_file(staging, *contents);
    if (!result) {
        return std::unexpected(result.error());
    }
    return install_staged_file(std::move(*result), staging, destination);
}

AppLanguage select_ui_language(AppLanguage preference, std::span<const std::wstring_view> system_languages) noexcept {
    if (preference != AppLanguage::system) {
        return preference;
    }
    for (const auto candidate : system_languages) {
        if (const auto language = language_for_tag(candidate)) {
            return *language;
        }
    }
    return AppLanguage::english;
}

AppLanguage resolve_app_language(AppLanguage preference) noexcept {
    if (preference != AppLanguage::system) {
        return preference;
    }
    std::array<wchar_t, 1024> names{};
    ULONG count{};
    ULONG size = static_cast<ULONG>(names.size());
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, names.data(), &size)) {
        const auto end = std::min<std::size_t>(size, names.size());
        std::wstring_view remaining(names.data(), end);
        while (!remaining.empty() && remaining.front() != L'\0') {
            const auto separator = remaining.find(L'\0');
            if (const auto language = language_for_tag(remaining.substr(0, separator))) {
                return *language;
            }
            remaining.remove_prefix(separator == std::wstring_view::npos ? remaining.size() : separator + 1);
        }
    }
    return AppLanguage::english;
}

Appearance resolve_appearance(Appearance preference) noexcept {
    if (preference != Appearance::system) {
        return preference;
    }
    DWORD light{};
    DWORD size = sizeof(light);
    const auto result = RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return result == ERROR_SUCCESS && light == 0 ? Appearance::dark : Appearance::light;
}

int reader_width_dips(ReaderWidth width) noexcept {
    const int value = static_cast<int>(width);
    return valid_width(value) ? value : static_cast<int>(ReaderWidth::standard);
}

} // namespace easymarkdown::platform
