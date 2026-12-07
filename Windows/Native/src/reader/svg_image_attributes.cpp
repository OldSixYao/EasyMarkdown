#include "reader/svg_image_attributes.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <utility>

namespace easymarkdown::reader::svg {
namespace {

using namespace std::literals;

constexpr wchar_t whitespace[] = L" \t\r\n";
constexpr double maximum_coordinate = 1'000'000;
constexpr double maximum_source_edge = 16'384;
constexpr double maximum_source_pixels = 12'000'000;
constexpr std::size_t maximum_simple_attribute = 4096;
constexpr std::size_t maximum_geometry_attribute = 64 * 1024;

constexpr ElementRule elements[]{
    {L"svg", L"x y width height viewBox preserveAspectRatio", ElementKind::container},
    {L"g", L"transform", ElementKind::container},
    {L"defs", L"transform", ElementKind::definition},
    {L"circle", L"transform cx cy r", ElementKind::geometry},
    {L"ellipse", L"transform cx cy rx ry", ElementKind::geometry},
    {L"line", L"transform x1 y1 x2 y2", ElementKind::geometry},
    {L"path", L"transform d", ElementKind::geometry},
    {L"polygon", L"transform points", ElementKind::geometry},
    {L"polyline", L"transform points", ElementKind::geometry},
    {L"rect", L"transform x y width height rx ry", ElementKind::geometry},
    {L"linearGradient", L"x1 y1 x2 y2 gradientUnits gradientTransform spreadMethod href", ElementKind::gradient},
    {L"radialGradient", L"cx cy r fx fy gradientUnits gradientTransform spreadMethod href", ElementKind::gradient},
    {L"stop", L"offset", ElementKind::stop},
    {L"clipPath", L"transform clipPathUnits", ElementKind::clip},
    {L"use", L"transform x y width height href", ElementKind::reuse},
    {L"text", L"transform x y dx dy", ElementKind::text},
    {L"tspan", L"", ElementKind::tspan},
    {L"style", L"", ElementKind::annotation},
    {L"desc", L"", ElementKind::annotation},
    {L"metadata", L"", ElementKind::annotation},
    {L"title", L"", ElementKind::annotation},
};

constexpr bool is_space(wchar_t value) noexcept {
    return value == L' ' || value == L'\t' || value == L'\r' || value == L'\n';
}

constexpr bool digit(wchar_t value) noexcept { return value >= L'0' && value <= L'9'; }

constexpr bool alpha(wchar_t value) noexcept {
    return (value >= L'a' && value <= L'z') || (value >= L'A' && value <= L'Z');
}

constexpr wchar_t lowercase(wchar_t value) noexcept {
    return value >= L'A' && value <= L'Z' ? value + (L'a' - L'A') : value;
}

bool word_exists(std::wstring_view words, std::wstring_view name) noexcept {
    if (name.empty()) return false;
    for (auto at = words.find(name); at != words.npos; at = words.find(name, at + name.size())) {
        const auto end = at + name.size();
        if ((at == 0 || words[at - 1] == L' ') && (end == words.size() || words[end] == L' ')) return true;
    }
    return false;
}

bool valid_id(std::wstring_view name) noexcept {
    return !name.empty() && name.size() <= 128 && std::ranges::all_of(name, [](wchar_t value) {
        return alpha(value) || digit(value) || L"_-."sv.contains(value);
    });
}

bool valid_font_families(std::wstring_view text) noexcept {
    unsigned count = 0;
    while (!text.empty()) {
        const auto comma = text.find(L',');
        auto name = trim(text.substr(0, comma));
        if (name.size() >= 2 && L"\"'"sv.contains(name.front()) && name.back() == name.front()) {
            name = trim(name.substr(1, name.size() - 2));
        }
        if (++count > 8 || name.empty() || name.size() > 64 || !std::ranges::all_of(name, [](wchar_t unit) {
                return alpha(unit) || digit(unit) || unit >= 0x80 || L" -_."sv.contains(unit);
            })) return false;
        if (comma == text.npos) return true;
        text = text.substr(comma + 1);
    }
    return false;
}

struct Number {
    double value;
    std::size_t length;
};

std::optional<Number> number(std::wstring_view text) noexcept {
    const bool plus = text.starts_with(L'+');
    std::size_t end = plus || text.starts_with(L'-') ? 1 : 0;
    const auto whole_start = end;
    while (end < text.size() && digit(text[end])) ++end;
    auto digits = end - whole_start;
    if (end < text.size() && text[end] == L'.') {
        const auto fractional_start = ++end;
        while (end < text.size() && digit(text[end])) ++end;
        digits += end - fractional_start;
    }
    if (digits == 0) return std::nullopt;
    if (end < text.size() && lowercase(text[end]) == L'e') {
        auto exponent_end = end + 1;
        if (exponent_end < text.size() && L"+-"sv.contains(text[exponent_end])) ++exponent_end;
        const auto exponent_start = exponent_end;
        while (exponent_end < text.size() && digit(text[exponent_end])) ++exponent_end;
        if (exponent_end != exponent_start) end = exponent_end;
    }
    std::array<char, 64> ascii{};
    if (end > ascii.size()) return std::nullopt;
    std::ranges::transform(text.substr(0, end), ascii.begin(), [](wchar_t value) { return static_cast<char>(value); });
    double value{};
    const auto converted = std::from_chars(ascii.data() + plus, ascii.data() + end, value);
    if (converted.ec != std::errc{} || converted.ptr != ascii.data() + end || std::abs(value) > maximum_coordinate) {
        return std::nullopt;
    }
    return Number{value, end};
}

bool geometry_value(std::wstring_view value, bool allow_functions = false) noexcept {
    bool in_function = false;
    for (std::size_t at = 0; at < value.size();) {
        const auto character = value[at];
        const bool starts_number = digit(character) || character == L'.' || character == L'+' ||
            (character == L'-' && at + 1 < value.size() && !alpha(value[at + 1]));
        if (starts_number) {
            const auto parsed = number(value.substr(at));
            if (!parsed) return false;
            at += parsed->length;
        } else {
            if (character == L'(' || character == L')') {
                if (!allow_functions || (character == L'(') == in_function) return false;
                in_function = character == L'(';
            } else if (!alpha(character) && !is_space(character) && !L"-_,%"sv.contains(character)) {
                return false;
            }
            ++at;
        }
    }
    return !value.empty() && !in_function;
}

std::optional<std::wstring_view> url_fragment(std::wstring_view value) noexcept {
    if (value.size() < 6 || lowercase(value[0]) != L'u' || lowercase(value[1]) != L'r' ||
        lowercase(value[2]) != L'l') return std::nullopt;
    value = trim(value.substr(3));
    if (value.size() < 3 || value.front() != L'(' || value.back() != L')') return std::nullopt;
    value = trim(value.substr(1, value.size() - 2));
    if (value.size() >= 2 && L"\"'"sv.contains(value.front()) && value.front() == value.back()) {
        value = value.substr(1, value.size() - 2);
    }
    if (!value.starts_with(L'#') || !valid_id(value.substr(1))) return std::nullopt;
    return value;
}

bool is_color(std::wstring_view value) noexcept {
    if (value.empty()) return false;
    if (value.front() == L'#') {
        const auto hex = value.substr(1);
        return (hex.size() == 3 || hex.size() == 4 || hex.size() == 6 || hex.size() == 8) &&
            std::ranges::all_of(hex, [](wchar_t ch) { return digit(ch) || L"abcdef"sv.contains(lowercase(ch)); });
    }
    const auto paren = value.find(L'(');
    if (paren == value.npos) return std::ranges::all_of(value, alpha);
    const auto function = trim(value.substr(0, paren));
    if (!word_exists(L"rgb rgba hsl hsla", function) || value.back() != L')') return false;
    const auto args = value.substr(paren + 1, value.size() - paren - 2);
    return geometry_value(args) && std::ranges::none_of(args, [](wchar_t ch) {
        return alpha(ch) && lowercase(ch) != L'e';
    });
}

std::optional<std::array<double, 4>> view_box(std::wstring_view value) noexcept {
    std::array<double, 4> result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto parsed = number(value);
        if (!parsed) return std::nullopt;
        result[index] = parsed->value;
        value.remove_prefix(parsed->length);
        if (index + 1 < result.size()) {
            if (value.empty() || (!is_space(value.front()) && value.front() != L',')) return std::nullopt;
            value = trim(value);
            if (value.starts_with(L',')) value = trim(value.substr(1));
        }
    }
    if (!trim(value).empty() || result[2] <= 0 || result[3] <= 0) return std::nullopt;
    return result;
}

std::optional<double> length_value(std::wstring_view value, double relative_to) noexcept {
    const auto parsed = number(value);
    if (!parsed) return std::nullopt;
    const auto unit = value.substr(parsed->length);
    constexpr std::pair<std::wstring_view, double> units[]{
        {L"", 1}, {L"px", 1}, {L"pt", 96.0 / 72.0}, {L"pc", 16},
        {L"in", 96}, {L"cm", 96.0 / 2.54}, {L"mm", 96.0 / 25.4},
    };
    if (unit == L"%") return parsed->value * relative_to / 100.0;
    const auto found = std::ranges::find(units, unit, &std::pair<std::wstring_view, double>::first);
    return found == std::end(units) ? std::nullopt : std::optional(parsed->value * found->second);
}

std::optional<double> absolute_length(std::wstring_view value, double font_size) noexcept {
    const auto parsed = number(value);
    if (!parsed || parsed->value <= 0) return std::nullopt;
    const auto unit = value.substr(parsed->length);
    if (unit == L"em" || unit == L"rem") return parsed->value * font_size;
    if (unit == L"ex") return parsed->value * font_size / 2;
    return length_value(value, 0);
}

} // namespace

std::wstring_view trim(std::wstring_view text) noexcept {
    const auto begin = text.find_first_not_of(whitespace);
    if (begin == text.npos) return {};
    return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

const ElementRule* element(std::wstring_view name) noexcept {
    const auto found = std::ranges::find(elements, name, &ElementRule::name);
    return found == std::end(elements) ? nullptr : found;
}

bool extended_property(std::wstring_view name) noexcept {
    return word_exists(L"filter mask marker marker-start marker-mid marker-end paint-order mix-blend-mode", name);
}

bool presentation_attribute(std::wstring_view name) noexcept {
    return word_exists(L"clip-path clip-rule color display fill fill-opacity fill-rule opacity overflow "
        L"stop-color stop-opacity stroke stroke-dasharray stroke-dashoffset stroke-linecap stroke-linejoin "
        L"stroke-miterlimit stroke-opacity stroke-width visibility", name);
}

bool text_attribute(std::wstring_view name) noexcept {
    return word_exists(L"font-family font-size font-style font-weight text-anchor direction", name);
}

bool text_position_attribute(std::wstring_view name) noexcept {
    return word_exists(L"x y dx dy", name);
}

bool regular_attribute(const ElementRule& rule, std::wstring_view name) noexcept {
    return name == L"id" || word_exists(rule.attributes, name);
}

std::optional<std::wstring> normalized_attribute(std::wstring_view name, std::wstring_view value) {
    value = trim(value);
    if (value.size() > (name == L"d" || name == L"points" ? maximum_geometry_attribute : maximum_simple_attribute)) {
        return std::nullopt;
    }
    if (name == L"id") return valid_id(value) ? std::optional(std::wstring(value)) : std::nullopt;
    if (name == L"font-family") return valid_font_families(value) ? std::optional(std::wstring(value)) : std::nullopt;
    if (name == L"font-style" || name == L"font-weight" || name == L"text-anchor" || name == L"direction") {
        auto keyword = std::wstring(value);
        std::ranges::transform(keyword, keyword.begin(), lowercase);
        const auto allowed = name == L"font-style" ? L"normal italic oblique inherit"sv :
            name == L"font-weight" ? L"normal bold bolder lighter 100 200 300 400 500 600 700 800 900 inherit"sv :
            name == L"text-anchor" ? L"start middle end inherit"sv : L"ltr rtl inherit"sv;
        return word_exists(allowed, keyword) ? std::optional(std::move(keyword)) : std::nullopt;
    }
    if (name == L"font-size" || name == L"dx" || name == L"dy") {
        const auto length = text_length(value, 100.0f);
        return (name == L"font-size" && value == L"inherit") || (length && (name != L"font-size" || *length > 0)) ?
            std::optional(std::wstring(value)) : std::nullopt;
    }
    if (name == L"href") {
        return value.starts_with(L'#') && valid_id(value.substr(1)) ? std::optional(std::wstring(value)) : std::nullopt;
    }
    if (name == L"clip-path" || name == L"fill" || name == L"stroke") {
        if (const auto fragment = url_fragment(value)) {
            auto result = std::wstring(L"url(");
            return result.append(*fragment).append(L")");
        }
        if (name == L"clip-path" && value != L"none" && value != L"inherit") return std::nullopt;
        return is_color(value) ? std::optional(std::wstring(value)) : std::nullopt;
    }
    if (name == L"color" || name == L"stop-color") {
        return is_color(value) ? std::optional(std::wstring(value)) : std::nullopt;
    }
    const bool allows_functions = name == L"transform" || name == L"gradientTransform";
    return geometry_value(value, allows_functions) ? std::optional(std::wstring(value)) : std::nullopt;
}

std::optional<StyleDeclarations> parse_style_declarations(std::wstring_view style, bool allow_unknown_properties) {
    if (style.size() > maximum_simple_attribute || style.find_first_of(L"\\{}@/") != style.npos) return std::nullopt;
    StyleDeclarations declarations;
    std::size_t count = 0;
    while (!style.empty()) {
        const auto separator = style.find(L';');
        const auto declaration = trim(style.substr(0, separator));
        style.remove_prefix(separator == style.npos ? style.size() : separator + 1);
        if (declaration.empty()) continue;
        const auto colon = declaration.find(L':');
        if (colon == declaration.npos || ++count > 64) return std::nullopt;
        auto key = std::wstring(trim(declaration.substr(0, colon)));
        std::ranges::transform(key, key.begin(), lowercase);
        auto value = trim(declaration.substr(colon + 1));
        if (value.contains(L':')) return std::nullopt;
        if (extended_property(key) && value != L"none") return std::nullopt;
        if (!presentation_attribute(key) && !text_attribute(key)) {
            // Unsupported declarations are never forwarded, even if their values look harmless.
            if (allow_unknown_properties) continue;
            return std::nullopt;
        }
        const auto priority = value.find(L'!');
        if (priority != value.npos) {
            auto text = std::wstring(trim(value.substr(priority + 1)));
            std::ranges::transform(text, text.begin(), lowercase);
            if (text != L"important") return std::nullopt;
            value = trim(value.substr(0, priority));
        }
        auto normalized = normalized_attribute(key, value);
        if (!normalized) return std::nullopt;
        auto& target = priority == value.npos ? declarations.normal : declarations.important;
        target.insert_or_assign(std::move(key), std::move(*normalized));
    }
    return declarations;
}

std::optional<Dimensions> viewport(const Attributes& root) noexcept {
    constexpr double default_width = 300;
    constexpr double default_height = 150;
    constexpr double default_font_size = 16;
    const auto font = root.find(L"font-size");
    const auto font_size = font == root.end() ? default_font_size : length_value(font->second, default_font_size).value_or(default_font_size);
    const auto from_attribute = [&](std::wstring_view name) {
        const auto found = root.find(name);
        return found == root.end() ? std::optional(0.0) : absolute_length(found->second, font_size);
    };
    const auto width_attribute = from_attribute(L"width");
    const auto height_attribute = from_attribute(L"height");
    if (!width_attribute || !height_attribute) return std::nullopt;
    auto width = *width_attribute;
    auto height = *height_attribute;
    if (const auto attribute = root.find(L"viewBox"); attribute != root.end()) {
        const auto box = view_box(attribute->second);
        if (!box) return std::nullopt;
        const auto ratio = (*box)[2] / (*box)[3];
        if (width == 0 && height == 0) {
            width = std::min(default_width, default_height * ratio);
            height = std::min(default_height, default_width / ratio);
        } else if (width == 0) {
            width = height * ratio;
        } else if (height == 0) {
            height = width / ratio;
        }
    }
    if (width == 0) width = default_width;
    if (height == 0) height = default_height;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
        width > maximum_source_edge || height > maximum_source_edge ||
        std::ceil(width) * std::ceil(height) > maximum_source_pixels) return std::nullopt;
    const auto result = Dimensions{static_cast<float>(width), static_cast<float>(height)};
    // Direct2D stores single-precision coordinates and matrices.
    if (result.width < 0.001f || result.height < 0.001f) return std::nullopt;
    return result;
}

std::optional<float> text_length(std::wstring_view value, float relative_to) noexcept {
    const auto length = length_value(value, relative_to);
    return length && std::isfinite(*length) && std::abs(*length) <= maximum_coordinate ?
        std::optional(static_cast<float>(*length)) : std::nullopt;
}

Dimensions user_viewport(const Attributes& root, Dimensions dimensions) noexcept {
    if (const auto attribute = root.find(L"viewBox"); attribute != root.end()) {
        if (const auto box = view_box(attribute->second)) {
            return {static_cast<float>((*box)[2]), static_cast<float>((*box)[3])};
        }
    }
    return dimensions;
}

} // namespace easymarkdown::reader::svg
