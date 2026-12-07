#include "reader/local_image_path.h"

#include <windows.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

namespace easymarkdown::reader {
namespace {

namespace fs = std::filesystem;
using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

constexpr std::size_t max_path_units = 32'767;
constexpr std::size_t max_path_components = 512;
constexpr DWORD dont_follow_links = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;

[[nodiscard]] constexpr bool is_letter(wchar_t letter) noexcept {
    return (letter >= L'a' && letter <= L'z') || (letter >= L'A' && letter <= L'Z');
}

[[nodiscard]] bool same_insensitive(std::wstring_view left, std::wstring_view right) noexcept {
    return left.size() == right.size() && CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

[[nodiscard]] bool starts_insensitive(std::wstring_view value, std::wstring_view prefix) noexcept {
    return value.size() >= prefix.size() && same_insensitive(value.substr(0, prefix.size()), prefix);
}

[[nodiscard]] bool is_absolute_local_drive(std::wstring_view value) noexcept {
    return value.size() >= 3 && is_letter(value[0]) && value[1] == L':' && value[2] == L'\\';
}

[[nodiscard]] bool is_local_drive(std::wstring_view root) noexcept {
    if (!is_absolute_local_drive(root)) return false;
    const wchar_t drive[]{root[0], L':', L'\\', L'\0'};
    const auto type = GetDriveTypeW(drive);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

[[nodiscard]] int hex_value(wchar_t value) noexcept {
    if (value >= L'0' && value <= L'9') return value - L'0';
    if (value >= L'a' && value <= L'f') return value - L'a' + 10;
    if (value >= L'A' && value <= L'F') return value - L'A' + 10;
    return -1;
}

[[nodiscard]] bool append_utf8(std::wstring& result, const std::string& octets) {
    const auto count = static_cast<int>(octets.size());
    const auto units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, octets.data(), count, nullptr, 0);
    if (units <= 0) return false;
    const auto start = result.size();
    result.resize(start + static_cast<std::size_t>(units));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, octets.data(), count, result.data() + start, units) == units;
}

[[nodiscard]] std::optional<std::wstring> percent_decode(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.size());
    std::string octets;
    for (std::size_t index = 0; index < value.size();) {
        if (value[index] != L'%') {
            result.push_back(value[index++]);
            continue;
        }
        octets.clear();
        while (index < value.size() && value[index] == L'%') {
            if (index + 2 >= value.size()) return std::nullopt;
            const auto high = hex_value(value[index + 1]);
            const auto low = hex_value(value[index + 2]);
            if (high < 0 || low < 0) return std::nullopt;
            octets.push_back(static_cast<char>((high << 4) | low));
            index += 3;
        }
        if (!append_utf8(result, octets)) return std::nullopt;
    }
    return result;
}

[[nodiscard]] std::optional<std::wstring> image_path_text(std::wstring_view value) {
    constexpr std::wstring_view ascii_whitespace = L" \r\n\t";
    const auto first = value.find_first_not_of(ascii_whitespace);
    if (first == std::wstring_view::npos || value.size() > max_path_units) return std::nullopt;
    const auto last = value.find_last_not_of(ascii_whitespace);
    value = value.substr(first, last - first + 1);
    value = value.substr(0, value.find_first_of(L"?#"));
    const bool file_uri = starts_insensitive(value, L"file:");
    if (file_uri) {
        if (starts_insensitive(value, L"file:///")) value.remove_prefix(8);
        else if (starts_insensitive(value, L"file://localhost/")) value.remove_prefix(17);
        else if (starts_insensitive(value, L"file:/") && !starts_insensitive(value, L"file://")) value.remove_prefix(6);
        else return std::nullopt;
    }
    auto result = percent_decode(value);
    if (!result || result->empty()) return std::nullopt;
    std::ranges::replace(*result, L'/', L'\\');
    const bool rooted = is_absolute_local_drive(*result);
    if ((!rooted && file_uri) || result->starts_with(L"\\\\")) return std::nullopt;

    const auto components = std::wstring_view(*result).substr(rooted ? 3 : 0);
    if (components.empty() || components.find_first_of(L"<>:\"|?*") != std::wstring_view::npos ||
        std::ranges::any_of(components, [](wchar_t unit) { return unit < 0x20; })) return std::nullopt;
    return result;
}

[[nodiscard]] bool image_extension(const fs::path& path) {
    const auto extension = path.extension().native();
    const std::wstring_view allowed[]{L".png", L".apng", L".jpg", L".jpeg", L".gif", L".bmp", L".tif", L".tiff", L".ico", L".webp",
        L".avif", L".avifs", L".heic", L".heics", L".heif", L".heifs", L".svg"};
    return std::ranges::any_of(allowed, [&](auto candidate) { return same_insensitive(extension, candidate); });
}

[[nodiscard]] bool valid_component(std::wstring_view name) noexcept {
    return !name.empty() && name.back() != L'.' && name.back() != L' ';
}

[[nodiscard]] std::optional<fs::path> local_relative_path(const fs::path& parent, std::wstring_view reference) {
    const auto text = image_path_text(reference);
    if (!text) return std::nullopt;
    const fs::path path{text->front() == L'\\' ? parent.root_name().native() + *text : *text};
    if (!image_extension(path)) return std::nullopt;
    const auto canonical = path.lexically_normal();
    auto component = canonical.begin();
    if (path.is_absolute()) {
        for (const auto& part : parent) {
            if (component == canonical.end() || !same_insensitive(component->native(), part.native())) return std::nullopt;
            ++component;
        }
    }
    fs::path relative;
    std::size_t count{};
    for (; component != canonical.end(); ++component) {
        if (!valid_component(component->native()) || ++count > max_path_components) return std::nullopt;
        relative /= *component;
    }
    return relative.empty() ? std::nullopt : std::optional(std::move(relative));
}

[[nodiscard]] std::optional<std::wstring> final_local_path(HANDLE handle) {
    std::wstring result(512, L'\0');
    for (;;) {
        const DWORD written = GetFinalPathNameByHandleW(handle, result.data(), static_cast<DWORD>(result.size()),
            FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written == 0 || written > max_path_units) return std::nullopt;
        if (written < result.size()) {
            result.resize(written);
            if (!result.starts_with(L"\\\\?\\") || !is_local_drive(std::wstring_view(result).substr(4))) return std::nullopt;
            return result;
        }
        result.resize(static_cast<std::size_t>(written) + 1);
    }
}

[[nodiscard]] std::optional<FileHandle> open_disk_path(const fs::path& path, DWORD access, DWORD flags) {
    const auto handle = CreateFileW(path.c_str(), access, FILE_SHARE_READ, nullptr, OPEN_EXISTING, flags, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return std::nullopt;
    FileHandle result(handle, CloseHandle);
    if (GetFileType(handle) != FILE_TYPE_DISK) return std::nullopt;
    return result;
}

[[nodiscard]] bool plain_directory_or_file(HANDLE handle, bool directory) noexcept {
    FILE_ATTRIBUTE_TAG_INFO info{};
    return GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)) &&
        (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
        ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory;
}

[[nodiscard]] std::optional<std::vector<FileHandle>> open_document_directories(const fs::path& parent, std::stop_token stop) {
    // Open a physical local directory from its drive root. A replaced ancestor must not trigger a network connection.
    fs::path path(L"\\\\?\\" + parent.root_path().native());
    auto root = open_disk_path(path, FILE_READ_ATTRIBUTES, dont_follow_links);
    if (!root || !plain_directory_or_file(root->get(), true)) return std::nullopt;
    std::vector<FileHandle> directories;
    directories.push_back(std::move(*root));
    for (const auto& component : parent.relative_path()) {
        if (stop.stop_requested() || !valid_component(component.native()) || directories.size() >= max_path_components) return std::nullopt;
        path /= component;
        auto directory = open_disk_path(path, FILE_READ_ATTRIBUTES, dont_follow_links);
        if (!directory || !plain_directory_or_file(directory->get(), true)) return std::nullopt;
        directories.push_back(std::move(*directory));
    }
    return directories;
}

[[nodiscard]] std::optional<FileHandle> open_child(const fs::path& parent, const fs::path& relative, std::stop_token stop) {
    auto directories = open_document_directories(parent, stop);
    if (!directories) return std::nullopt;
    auto prefix = final_local_path(directories->back().get());
    if (!prefix) return std::nullopt;
    if (prefix->back() != L'\\') prefix->push_back(L'\\');
    fs::path path(*prefix);
    for (auto entry = relative.begin(); entry != relative.end();) {
        if (stop.stop_requested()) return std::nullopt;
        path /= *entry++;
        const bool directory = entry != relative.end();
        auto child = open_disk_path(path, directory ? FILE_READ_ATTRIBUTES : GENERIC_READ, dont_follow_links);
        if (!child || !plain_directory_or_file(child->get(), directory)) return std::nullopt;
        if (directory) {
            directories->push_back(std::move(*child));
            continue;
        }
        const auto final_name = final_local_path(child->get());
        // The normalized names preserve on-disk spelling, including case-sensitive subdirectories.
        if (!final_name || !final_name->starts_with(*prefix)) return std::nullopt;
        return child;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::vector<std::uint8_t>> read_bytes(HANDLE file, std::stop_token stop) {
    if (stop.stop_requested()) return std::nullopt;
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0 ||
        static_cast<std::uint64_t>(length.QuadPart) > maximum_local_image_source_bytes) return std::nullopt;
    std::vector<std::uint8_t> result(static_cast<std::size_t>(length.QuadPart));
    for (std::size_t offset = 0; offset < result.size();) {
        if (stop.stop_requested()) return std::nullopt;
        DWORD received{};
        const auto request = static_cast<DWORD>(std::min<std::size_t>(result.size() - offset, 1u << 20));
        if (!ReadFile(file, result.data() + offset, request, &received, nullptr) || received == 0) return std::nullopt;
        offset += received;
    }
    return stop.stop_requested() ? std::nullopt : std::optional(std::move(result));
}

} // namespace

std::optional<std::vector<std::uint8_t>> read_local_image_file(const fs::path& document,
    std::wstring_view reference, std::stop_token stop) {
    const auto parent = document.parent_path().lexically_normal();
    if (stop.stop_requested() || !parent.is_absolute() || !is_local_drive(parent.root_path().native())) return std::nullopt;
    const auto relative = local_relative_path(parent, reference);
    if (!relative) return std::nullopt;
    const auto file = open_child(parent, *relative, stop);
    return file ? read_bytes(file->get(), stop) : std::nullopt;
}

} // namespace easymarkdown::reader
