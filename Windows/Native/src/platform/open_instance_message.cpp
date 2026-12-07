#include "platform/open_instance_message.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace easymarkdown::platform::instance_detail {
namespace {

namespace fs = std::filesystem;

constexpr wchar_t message_magic = 0x4D45;
constexpr wchar_t message_version = 1;
constexpr std::size_t header_units = 3;
constexpr std::size_t maximum_path_units = 32766;

bool is_dos_drive(std::wstring_view path) noexcept {
    if (path.size() <= 3 || path[1] != L':' || path[2] != L'\\') {
        return false;
    }
    const auto letter = path[0];
    return (letter >= L'a' && letter <= L'z') || (letter >= L'A' && letter <= L'Z');
}

bool local_drive(std::wstring_view path) noexcept {
    const wchar_t root[]{path[0], L':', L'\\', L'\0'};
    switch (GetDriveTypeW(root)) {
    case DRIVE_FIXED:
    case DRIVE_REMOVABLE:
    case DRIVE_CDROM:
    case DRIVE_RAMDISK:
        return true;
    default:
        return false;
    }
}

bool equal_ordinal_i(std::wstring_view left, std::wstring_view right) noexcept {
    return left.size() == right.size() && CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool reserved_component(std::wstring_view name) noexcept {
    const auto dot = name.find(L'.');
    auto base = name.substr(0, dot);
    while (!base.empty() && base.back() == L' ') {
        base.remove_suffix(1);
    }
    constexpr std::wstring_view devices[]{L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$", L"CLOCK$"};
    if (std::ranges::any_of(devices, [base](auto device) { return equal_ordinal_i(base, device); })) {
        return true;
    }
    return base.size() == 4 && (equal_ordinal_i(base.substr(0, 3), L"COM") || equal_ordinal_i(base.substr(0, 3), L"LPT")) &&
        std::wstring_view(L"0123456789¹²³").find(base.back()) != std::wstring_view::npos;
}

bool valid_component(std::wstring_view name) noexcept {
    if (name.empty() || name.back() == L'.' || name.back() == L' ' || reserved_component(name)) {
        return false;
    }
    bool expect_low = false;
    for (const auto character : name) {
        if (character < 0x20 || std::wstring_view(L"<>:\"/|?*").find(character) != std::wstring_view::npos) {
            return false;
        }
        const bool low = character >= 0xDC00 && character <= 0xDFFF;
        if (low != expect_low) {
            return false;
        }
        expect_low = character >= 0xD800 && character <= 0xDBFF;
    }
    return !expect_low;
}

bool valid_local_path(std::wstring_view path) noexcept {
    if (path.size() > maximum_path_units || !is_dos_drive(path) || !local_drive(path)) {
        return false;
    }
    path.remove_prefix(3);
    for (;;) {
        const auto boundary = path.find(L'\\');
        if (!valid_component(path.substr(0, boundary))) {
            return false;
        }
        if (boundary == std::wstring_view::npos) {
            return true;
        }
        path.remove_prefix(boundary + 1);
    }
}

std::optional<fs::path> normalize_path(const fs::path& path) {
    if (path.empty() || path.native().size() > maximum_path_units || path.native().find(L'\0') != std::wstring::npos) {
        return std::nullopt;
    }
    // Validate the original components before Win32 can trim trailing dots and spaces.
    for (const auto& component : path.relative_path()) {
        const auto& name = component.native();
        if (name != L"." && name != L".." && !valid_component(name)) {
            return std::nullopt;
        }
    }
    std::error_code error;
    auto normalized = fs::absolute(path, error).lexically_normal().make_preferred();
    if (error || !valid_local_path(normalized.native())) {
        return std::nullopt;
    }
    return normalized;
}

} // namespace

std::optional<std::vector<wchar_t>> encode_open_message(std::span<const fs::path> paths) {
    if (paths.empty() || paths.size() > maximum_paths) {
        return std::nullopt;
    }
    std::vector<wchar_t> text{message_magic, message_version, static_cast<wchar_t>(paths.size())};
    for (const auto& path : paths) {
        const auto normalized = normalize_path(path);
        if (!normalized || normalized->native().size() + 1 > maximum_message_units - text.size()) {
            return std::nullopt;
        }
        const auto& units = normalized->native();
        text.push_back(static_cast<wchar_t>(units.size()));
        text.insert(text.end(), units.begin(), units.end());
    }
    return text;
}

std::optional<std::vector<fs::path>> decode_open_message(std::span<const wchar_t> message) {
    if (message.size() < header_units || message.size() > maximum_message_units || message[0] != message_magic ||
        message[1] != message_version || message[2] == 0 || message[2] > maximum_paths) {
        return std::nullopt;
    }
    const auto count = static_cast<std::size_t>(message[2]);
    message = message.subspan(header_units);
    std::vector<fs::path> paths;
    paths.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        if (message.empty() || message.front() > message.size() - 1) {
            return std::nullopt;
        }
        const auto units = static_cast<std::size_t>(message.front());
        const auto name = std::wstring_view(message.data() + 1, units);
        if (!valid_local_path(name)) {
            return std::nullopt;
        }
        paths.emplace_back(name);
        message = message.subspan(1 + units);
    }
    return message.empty() ? std::optional(std::move(paths)) : std::nullopt;
}

} // namespace easymarkdown::platform::instance_detail
