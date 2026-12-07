#include "reader/document_link.h"

#include <windows.h>

#include <algorithm>
#include <utility>

namespace easymarkdown::reader {
namespace {

constexpr std::wstring_view file_scheme = L"file:";
constexpr std::wstring_view host_prefix = L"//localhost/";
constexpr std::size_t maximum_link_units = 8192;

bool starts_with(std::wstring_view text, std::wstring_view prefix) noexcept {
    return text.size() >= prefix.size() && CompareStringOrdinal(text.data(), static_cast<int>(prefix.size()),
        prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

bool drive_letter(wchar_t value) noexcept {
    return (value >= L'A' && value <= L'Z') || (value >= L'a' && value <= L'z');
}

bool drive_path(std::wstring_view text) noexcept {
    return text.size() > 2 && drive_letter(text[0]) && text[1] == L':' && (text[2] == L'/' || text[2] == L'\\');
}

struct LinkPath {
    std::wstring_view text;
    bool file_url;
};

std::optional<LinkPath> link_path(std::wstring_view target) noexcept {
    if (target.empty() || target.size() > maximum_link_units || target.starts_with(L'#') ||
        std::ranges::any_of(target, [](wchar_t ch) { return ch < L' ' || ch == L'\x7f' || ch == L'\\'; })) {
        return std::nullopt;
    }
    auto path = target.substr(0, target.find_first_of(L"?#"));
    if (!starts_with(path, file_scheme)) {
        return path.empty() || path.starts_with(L"//") || path.contains(L':') ? std::nullopt
            : std::optional(LinkPath{path, false});
    }
    path.remove_prefix(file_scheme.size());
    if (path.starts_with(L"///")) path.remove_prefix(3);
    else if (starts_with(path, host_prefix)) path.remove_prefix(host_prefix.size());
    else if (path.starts_with(L'/') && !path.starts_with(L"//")) path.remove_prefix(1);
    else return std::nullopt;
    return drive_path(path) ? std::optional(LinkPath{path, true}) : std::nullopt;
}

int hex(wchar_t value) noexcept {
    if (value >= L'0' && value <= L'9') return value - L'0';
    if (value >= L'A' && value <= L'F') return value - L'A' + 10;
    if (value >= L'a' && value <= L'f') return value - L'a' + 10;
    return -1;
}

std::optional<std::wstring> decode_path(std::wstring_view text) {
    std::wstring result;
    std::string bytes;
    result.reserve(text.size());
    while (!text.empty()) {
        if (text.front() != L'%') {
            result.push_back(text.front());
            text.remove_prefix(1);
            continue;
        }
        bytes.clear();
        while (text.starts_with(L'%')) {
            if (text.size() < 3) return std::nullopt;
            const int high = hex(text[1]), low = hex(text[2]);
            if (high < 0 || low < 0) return std::nullopt;
            const auto byte = static_cast<char>(high * 16 + low);
            if (byte == '/' || byte == '\\') return std::nullopt;
            bytes.push_back(byte);
            text.remove_prefix(3);
        }
        const auto size = static_cast<int>(bytes.size());
        const auto units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
        if (units <= 0) return std::nullopt;
        const auto written = result.size();
        result.resize(written + static_cast<std::size_t>(units));
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, result.data() + written, units) != units) {
            return std::nullopt;
        }
    }
    return result;
}

bool local_drive(const std::filesystem::path& path) {
    if (!drive_path(path.native())) return false;
    const auto root = path.root_path().make_preferred();
    const auto kind = GetDriveTypeW(root.c_str());
    return kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE || kind == DRIVE_CDROM || kind == DRIVE_RAMDISK;
}

bool regular_component(std::wstring_view part) noexcept {
    if (part.empty() || part.back() == L' ' || part.back() == L'.') return false;
    auto name = part.substr(0, part.find(L'.'));
    while (name.ends_with(L' ')) name.remove_suffix(1);
    constexpr std::wstring_view devices[]{L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"};
    if (std::ranges::any_of(devices, [name](auto value) { return name.size() == value.size() && starts_with(name, value); })) {
        return false;
    }
    return name.size() != 4 || (!starts_with(name, L"COM") && !starts_with(name, L"LPT")) ||
        std::wstring_view(L"0123456789¹²³").find(name.back()) == std::wstring_view::npos;
}

} // namespace

bool is_document_link(std::wstring_view target) noexcept {
    return link_path(target).has_value();
}

std::optional<DocumentLink> resolve_document_link(const std::filesystem::path& source, std::wstring_view target) {
    const auto link = link_path(target);
    if (!link || (!link->file_url && !local_drive(source))) return std::nullopt;
    const auto decoded = decode_path(link->text);
    if (!decoded) return std::nullopt;
    const auto text = std::wstring_view(*decoded).substr(link->file_url ? 2 : 0);
    if (text.find_first_of(L"<>:\"|?*\\") != text.npos ||
        std::ranges::any_of(text, [](auto ch) { return ch < L' ' || ch == L'\x7f'; })) return std::nullopt;

    auto path = std::filesystem::path(*decoded).make_preferred();
    if (!link->file_url) {
        path = path.has_root_directory() ? source.root_path() / path.relative_path() : source.parent_path() / path;
    }
    path = path.lexically_normal();
    const auto relative = path.relative_path();
    if (!local_drive(path) || path.filename().empty() || !std::ranges::all_of(relative, [](const auto& part) {
            return regular_component(part.native());
        })) return std::nullopt;

    const auto fragment = target.find(L'#');
    return DocumentLink{std::move(path), fragment == target.npos ? std::wstring{} : std::wstring(target.substr(fragment))};
}

} // namespace easymarkdown::reader
