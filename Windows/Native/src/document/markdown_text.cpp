#include "document/markdown_text.h"

#include <windows.h>

extern "C" {
#include <entity.h>
}

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace easymarkdown::document::markdown_text {
namespace {

constexpr std::uint32_t replacement = 0xfffd;
constexpr std::uint32_t surrogate_start = 0xd800;
constexpr std::uint32_t surrogate_end = 0xdfff;
constexpr std::uint32_t basic_plane = 0x10000;

bool valid_scalar(std::uint32_t scalar) noexcept {
    return scalar > 0 && scalar <= 0x10ffff && (scalar < surrogate_start || scalar > surrogate_end);
}

std::uint32_t html_scalar(std::uint32_t value) {
    // HTML numeric character references remap Windows-1252 control values.
    constexpr std::array<std::uint32_t, 32> remapped{0x20ac, 0x81, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020,
        0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8d, 0x017d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c,
        0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x9d, 0x017e, 0x0178};
    return value >= 0x80 && value <= 0x9f ? remapped[value - 0x80] : value;
}

std::wstring lowercase(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const auto size = static_cast<int>(text.size());
    const int length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), size,
        nullptr, 0, nullptr, nullptr, 0);
    if (length == 0) {
        return std::wstring{text};
    }
    std::wstring lower(static_cast<std::size_t>(length), L'\0');
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), size, lower.data(), length,
            nullptr, nullptr, 0)) {
        return std::wstring{text};
    }
    return lower;
}

bool slug_space(wchar_t character, WORD type) noexcept {
    return ((type & C1_SPACE) != 0 && character != L'\u0085') || character == L'\ufeff';
}

bool supplementary_slug_character(const wchar_t* character) noexcept {
    // The supplementary-plane part of Han uses surrogate pairs on Windows.
    const auto value = basic_plane + ((static_cast<unsigned>(*character) - 0xd800) << 10)
        + static_cast<unsigned>(character[1]) - 0xdc00;
    return value >= 0x20000 && value <= 0x323af;
}

std::uint8_t stride(std::size_t amount) noexcept {
    return amount <= std::numeric_limits<std::uint8_t>::max() ? static_cast<std::uint8_t>(amount) : 0;
}

void append_segment(MarkdownBlock& block, SourceRange source, std::size_t display_start, std::size_t display_end) {
    const auto source_stride = stride(source.end - source.start);
    const auto display_stride = stride(display_end - display_start);
    auto& map = block.mapping;
    if (!map.empty() && source_stride != 0 && display_stride != 0) {
        auto& previous = map.back();
        if (previous.end == source.start && previous.display_end == display_start
            && previous.source_stride == source_stride && previous.display_stride == display_stride) {
            previous.end = static_cast<std::uint32_t>(source.end);
            previous.display_end = static_cast<std::uint32_t>(display_end);
            return;
        }
    }
    map.push_back({static_cast<std::uint32_t>(source.start), static_cast<std::uint32_t>(source.end),
        static_cast<std::uint32_t>(display_start), static_cast<std::uint32_t>(display_end), source_stride, display_stride});
}

} // namespace

Scalar utf8_scalar(std::string_view text) noexcept {
    const auto head = static_cast<unsigned char>(text.front());
    if (head < 0x80) {
        return {head, 1};
    }
    const std::size_t count = head < 0xe0 ? 2 : head < 0xf0 ? 3 : 4;
    if (text.size() < count) {
        return {replacement, 1};
    }
    std::uint32_t value = head & (0x7fU >> count);
    for (std::size_t index = 1; index < count; ++index) {
        value = (value << 6) | (static_cast<unsigned char>(text[index]) & 0x3fU);
    }
    return {value, count};
}

void append_scalar(std::wstring& output, std::uint32_t scalar) {
    if (!valid_scalar(scalar)) {
        output.push_back(static_cast<wchar_t>(replacement));
    } else if (scalar < basic_plane) {
        output.push_back(static_cast<wchar_t>(scalar));
    } else {
        const auto payload = scalar - basic_plane;
        output.push_back(static_cast<wchar_t>(0xd800 + (payload >> 10)));
        output.push_back(static_cast<wchar_t>(0xdc00 + (payload & 0x3ffU)));
    }
}

std::wstring decode(std::string_view text) {
    std::wstring result;
    result.reserve(text.size());
    while (!text.empty()) {
        const auto [scalar, count] = utf8_scalar(text);
        append_scalar(result, scalar);
        text.remove_prefix(count);
    }
    return result;
}

std::wstring decode_entity(std::string_view text) {
    std::wstring output;
    if (text.size() > 3 && text[1] == '#') {
        const bool hexadecimal = text[2] == 'x' || text[2] == 'X';
        const char* first = text.data() + (hexadecimal ? 3 : 2);
        const char* last = text.data() + text.size() - 1;
        std::uint32_t value{};
        const auto conversion = std::from_chars(first, last, value, hexadecimal ? 16 : 10);
        if (conversion.ptr == last && first != last) {
            append_scalar(output, conversion.ec == std::errc{} ? html_scalar(value) : replacement);
            return output;
        }
    } else if (const auto* entity = entity_lookup(text.data(), text.size())) {
        append_scalar(output, entity->codepoints[0]);
        if (entity->codepoints[1] != 0) {
            append_scalar(output, entity->codepoints[1]);
        }
        return output;
    }
    return decode(text);
}

std::wstring decode_attribute(const MD_ATTRIBUTE& attribute) {
    const std::string_view text(attribute.text ? attribute.text : "", attribute.size);
    std::wstring output;
    for (std::size_t index = 0; !text.empty() && attribute.substr_offsets[index] < text.size(); ++index) {
        const auto start = attribute.substr_offsets[index];
        const auto fragment = text.substr(start, attribute.substr_offsets[index + 1] - start);
        output += attribute.substr_types[index] == MD_TEXT_ENTITY ? decode_entity(fragment) : decode(fragment);
    }
    return output;
}

std::wstring slug(std::wstring_view title) {
    auto text = lowercase(title);
    if (text.empty()) {
        return L"section";
    }
    std::vector<WORD> types(text.size());
    if (!GetStringTypeW(CT_CTYPE1, text.data(), static_cast<int>(text.size()), types.data())) {
        return L"section";
    }
    std::size_t first = 0, end = text.size();
    while (first < end && slug_space(text[first], types[first])) {
        ++first;
    }
    while (end > first && slug_space(text[end - 1], types[end - 1])) {
        --end;
    }
    std::wstring result;
    bool in_space = false;
    for (auto index = first; index < end; ++index) {
        const auto ch = text[index];
        if (ch >= 0xd800 && ch <= 0xdbff && index + 1 < end) {
            if (supplementary_slug_character(text.data() + index)) {
                result.append(text, index, 2);
                in_space = false;
            }
            ++index;
        } else if (ch == L'_' || ch == L'-' || (types[index] & (C1_ALPHA | C1_DIGIT)) != 0) {
            result.push_back(ch);
            in_space = false;
        } else if (slug_space(ch, types[index]) && !in_space) {
            result.push_back(L'-');
            in_space = true;
        }
    }
    return result.empty() ? L"section" : result;
}

void append_mapping(MarkdownBlock& block, std::wstring_view text, SourceRange source) {
    if (!text.empty()) {
        const auto display_start = block.text.size();
        block.text.append(text);
        append_segment(block, source, display_start, block.text.size());
    }
}

void append_utf8(MarkdownBlock& block, std::string_view text, std::size_t source_offset) {
    while (!text.empty()) {
        const auto display_start = block.text.size();
        const auto [scalar, bytes] = utf8_scalar(text);
        append_scalar(block.text, scalar);
        append_segment(block, {source_offset, source_offset + bytes}, display_start, block.text.size());
        source_offset += bytes;
        text.remove_prefix(bytes);
    }
}

void trim_trailing_breaks(MarkdownBlock& block, std::size_t minimum) {
    while (block.text.size() > minimum && (block.text.back() == L' ' || block.text.back() == L'\n')) {
        block.text.pop_back();
    }
    while (!block.mapping.empty() && block.mapping.back().display_start >= block.text.size()) {
        block.mapping.pop_back();
    }
    if (!block.mapping.empty()) {
        auto& last = block.mapping.back();
        if (last.display_end > block.text.size() && last.display_stride != 0) {
            last.display_end = static_cast<std::uint32_t>(block.text.size());
            last.end = last.start + (last.display_end - last.display_start) / last.display_stride * last.source_stride;
        }
    }
}

} // namespace easymarkdown::document::markdown_text
