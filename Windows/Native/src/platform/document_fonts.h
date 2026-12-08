#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace easymarkdown::platform {

inline constexpr std::size_t maximum_document_font_family = 128;
inline constexpr wchar_t default_document_font_family[] = L"Segoe UI";

struct DocumentFontFamily {
    std::wstring name;
    std::wstring label;
};

[[nodiscard]] constexpr bool valid_document_font_family(std::wstring_view family) noexcept {
    return family.size() <= maximum_document_font_family && std::ranges::none_of(family, [](wchar_t unit) {
        return unit < L' ' || (unit >= 0x7f && unit <= 0x9f);
    });
}

[[nodiscard]] std::vector<DocumentFontFamily> system_document_fonts(const wchar_t* locale);
[[nodiscard]] bool document_font_available(const std::wstring& family) noexcept;

} // namespace easymarkdown::platform
