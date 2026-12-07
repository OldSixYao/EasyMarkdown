#pragma once

#include <string_view>

namespace easymarkdown::reader::image_reference {

constexpr wchar_t ascii_lower(wchar_t value) noexcept {
    return value >= L'A' && value <= L'Z' ? static_cast<wchar_t>(value + (L'a' - L'A')) : value;
}

constexpr bool equal_case_insensitive(std::wstring_view first, std::wstring_view second) noexcept {
    if (first.size() != second.size()) {
        return false;
    }
    for (std::size_t index = 0; index < first.size(); ++index) {
        if (ascii_lower(first[index]) != ascii_lower(second[index])) {
            return false;
        }
    }
    return true;
}

constexpr bool starts_with(std::wstring_view value, std::wstring_view prefix) noexcept {
    return equal_case_insensitive(value.substr(0, prefix.size()), prefix);
}

constexpr bool allows_remote_scheme(std::wstring_view target, bool require_tls = false) noexcept {
    return starts_with(target, L"https://") || (!require_tls && starts_with(target, L"http://"));
}

constexpr std::wstring_view trim_header_value(std::wstring_view value) noexcept {
    const auto first = value.find_first_not_of(L" \t");
    return first == value.npos ? std::wstring_view{} : value.substr(first, value.find_last_not_of(L" \t") - first + 1);
}

constexpr bool is_image_media_type(std::wstring_view type) noexcept {
    constexpr std::wstring_view prefix = L"image/";
    if (!starts_with(type, prefix) || type.size() == prefix.size()) {
        return false;
    }
    for (const auto byte : type.substr(prefix.size())) {
        const auto letter = ascii_lower(byte);
        if (!((letter >= L'a' && letter <= L'z') || (byte >= L'0' && byte <= L'9') ||
              std::wstring_view(L"+._-").find(byte) != std::wstring_view::npos)) {
            return false;
        }
    }
    return true;
}

} // namespace easymarkdown::reader::image_reference
