#include "document/markdown_html.h"
#include "document/markdown_text.h"

#include <algorithm>
#include <array>
#include <charconv>

namespace easymarkdown::document::markdown_html {
namespace {

constexpr std::string_view blanks = " \t\n\r\f";

char ascii_lower(char ch) noexcept {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 'a' - 'A') : ch;
}

bool tag_letter(char ch) noexcept {
    const auto lower = ascii_lower(ch);
    return lower >= 'a' && lower <= 'z';
}

bool tag_character(char ch) noexcept {
    return tag_letter(ch) || (ch >= '0' && ch <= '9') || ch == '-';
}

bool equals_ascii(std::string_view left, std::string_view right) noexcept {
    return std::ranges::equal(left, right, {}, ascii_lower);
}

void skip_blanks(std::string_view text, std::size_t& cursor) noexcept {
    const auto found = text.find_first_not_of(blanks, cursor);
    cursor = found == text.npos ? text.size() : found;
}

std::wstring decode_value(std::string_view value) {
    std::wstring result;
    while (!value.empty()) {
        const auto delimiter = value.find('&');
        if (delimiter == value.npos) {
            result += markdown_text::decode(value);
            break;
        }
        result += markdown_text::decode(value.substr(0, delimiter));
        value.remove_prefix(delimiter);
        if (const auto length = entity_size(value)) {
            result += markdown_text::decode_entity(value.substr(0, length));
            value.remove_prefix(length);
        } else {
            result.push_back(L'&');
            value.remove_prefix(1);
        }
    }
    return result;
}

} // namespace

std::optional<Tag> first_tag(std::string_view text) {
    if (!text.starts_with('<') || text.size() < 3) {
        return std::nullopt;
    }
    if (text.starts_with("<!--")) {
        const auto end = text.find("-->", 4);
        return end != text.npos ? std::optional<Tag>{Tag{end + 3, {}, {}, false, true}} : std::nullopt;
    }
    const bool closing = text[1] == '/';
    const bool declaration = text[1] == '!' || text[1] == '?';
    const std::size_t start = 1 + static_cast<std::size_t>(closing || declaration);
    if (!tag_letter(text[start]) && !declaration) {
        return std::nullopt;
    }
    auto end_name = start;
    while (end_name < text.size() && tag_character(text[end_name])) {
        ++end_name;
    }
    if (end_name == text.size() || (!declaration && blanks.find(text[end_name]) == text.npos
        && text[end_name] != '/' && text[end_name] != '>')) {
        return std::nullopt;
    }
    char quote = '\0';
    for (auto end = end_name; end < text.size(); ++end) {
        const auto ch = text[end];
        if (quote != '\0') {
            if (ch == quote) {
                quote = '\0';
            }
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (ch == '<') {
            return std::nullopt;
        } else if (ch == '>') {
            auto name = declaration ? std::string{} : std::string{text.substr(start, end_name - start)};
            std::ranges::transform(name, name.begin(), ascii_lower);
            return Tag{end + 1, std::move(name), text.substr(end_name, end - end_name), closing, text[end - 1] == '/'};
        }
    }
    return std::nullopt;
}

bool unfinished_tag(std::string_view text) noexcept {
    if (!text.starts_with('<') || text.size() < 2) return false;
    if (text.starts_with("<!--")) return text.find("-->", 4) == text.npos;
    std::size_t name = 1;
    if (text[name] == '/') ++name;
    if (name == text.size() || !tag_letter(text[name])) return false;
    while (name < text.size() && tag_character(text[name])) ++name;
    if (name < text.size() && blanks.find(text[name]) == text.npos && text[name] != '/') return false;
    char quote{};
    for (const auto character : text.substr(name)) {
        if (quote) {
            if (character == quote) quote = 0;
        } else if (character == '\'' || character == '"') {
            quote = character;
        } else if (character == '>' || character == '<') {
            return false;
        }
    }
    return true;
}

static std::optional<std::string_view> raw_attribute(std::string_view attributes, std::string_view name) {
    std::size_t cursor = 0;
    while (cursor < attributes.size()) {
        skip_blanks(attributes, cursor);
        const auto start = cursor;
        auto end = attributes.find_first_of(" =\t\n\r\f/", start);
        if (end == attributes.npos) {
            end = attributes.size();
        }
        if (start == end) {
            ++cursor;
            continue;
        }
        const auto key = attributes.substr(start, end - start);
        cursor = end;
        skip_blanks(attributes, cursor);
        if (cursor == attributes.size() || attributes[cursor] != '=') {
            if (equals_ascii(key, name)) {
                return std::string_view{};
            }
            continue;
        }
        ++cursor;
        skip_blanks(attributes, cursor);
        if (cursor == attributes.size()) {
            return equals_ascii(key, name) ? std::optional{std::string_view{}} : std::nullopt;
        }
        const auto quote = attributes[cursor];
        const auto value_start = cursor + static_cast<std::size_t>(quote == '"' || quote == '\'');
        const auto delimiter = value_start != cursor ? attributes.find(quote, value_start)
            : attributes.find_first_of(blanks, value_start);
        const auto value_end = delimiter == attributes.npos ? attributes.size() : delimiter;
        if (equals_ascii(key, name)) {
            return attributes.substr(value_start, value_end - value_start);
        }
        cursor = value_end + static_cast<std::size_t>(value_start != cursor);
    }
    return std::nullopt;
}

std::wstring attribute(std::string_view attributes, std::string_view name) {
    const auto value = raw_attribute(attributes, name);
    return value ? decode_value(*value) : std::wstring{};
}

bool has_attribute(std::string_view attributes, std::string_view name) noexcept {
    return raw_attribute(attributes, name).has_value();
}

std::optional<std::int32_t> integer_attribute(std::string_view attributes, std::string_view name) noexcept {
    const auto value = raw_attribute(attributes, name);
    if (!value) return std::nullopt;
    const auto first = value->find_first_not_of(blanks);
    if (first == value->npos) return std::nullopt;
    auto digits = value->substr(first);
    if (digits.starts_with('+')) digits.remove_prefix(1);
    std::int32_t number{};
    const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), number);
    return result.ec == std::errc{} ? std::optional(number) : std::nullopt;
}

std::size_t entity_size(std::string_view text) noexcept {
    if (!text.starts_with('&')) {
        return 0;
    }
    const auto end = text.substr(0, 50).find(';');
    if (end == text.npos || end < 2) {
        return 0;
    }
    const auto body = text.substr(1, end - 1);
    if (!std::ranges::all_of(body, [](char ch) { return tag_letter(ch) || (ch >= '0' && ch <= '9') || ch == '#'; })) {
        return 0;
    }
    return end + 1;
}

InlineStyle style(std::string_view name) noexcept {
    if (name == "strong" || name == "b") return InlineStyle::strong;
    if (name == "em" || name == "i" || name == "cite" || name == "dfn" || name == "var") return InlineStyle::emphasis;
    if (name == "del" || name == "s" || name == "strike") return InlineStyle::strikethrough;
    if (name == "u" || name == "ins") return InlineStyle::underline;
    if (name == "code" || name == "kbd" || name == "samp") return InlineStyle::code;
    if (name == "sup") return InlineStyle::superscript;
    if (name == "sub") return InlineStyle::subscript;
    if (name == "small") return InlineStyle::small_text;
    if (name == "mark") return InlineStyle::highlight;
    if (name == "a") return InlineStyle::link;
    return InlineStyle::none;
}

bool suppress_contents(const Tag& tag) noexcept {
    constexpr std::array<std::string_view, 11> names{
        "script", "style", "iframe", "object", "textarea", "svg", "math", "video", "audio", "template", "head"};
    return std::ranges::find(names, tag.name) != names.end()
        || raw_attribute(tag.attributes, "hidden").has_value();
}

bool raw_text_element(std::string_view name) noexcept {
    return name == "script" || name == "style" || name == "textarea";
}

bool void_element(std::string_view name) noexcept {
    constexpr std::array<std::string_view, 14> names{
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"};
    return std::ranges::contains(names, name);
}

bool block_boundary(std::string_view name) noexcept {
    constexpr std::string_view names[]{"section", "div", "p", "article", "pre", "blockquote", "details", "summary",
        "ul", "ol", "li", "table", "tr", "th", "td", "caption", "h1", "h2", "h3", "h4", "h5", "h6",
        "main", "aside", "figure", "figcaption", "dl", "dt", "dd", "header", "footer", "nav", "address"};
    return std::ranges::contains(names, name);
}

} // namespace easymarkdown::document::markdown_html
