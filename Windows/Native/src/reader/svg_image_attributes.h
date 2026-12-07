#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::reader::svg {

inline constexpr wchar_t svg_namespace[] = L"http://www.w3.org/2000/svg";
inline constexpr wchar_t xlink_namespace[] = L"http://www.w3.org/1999/xlink";

struct Dimensions {
    float width{}, height{};
};

enum class ElementKind { container, definition, geometry, gradient, stop, clip, reuse, annotation, text, tspan };

struct ElementRule {
    std::wstring_view name;
    std::wstring_view attributes;
    ElementKind kind;
};

using Attributes = std::map<std::wstring, std::wstring, std::less<>>;

struct StyleDeclarations {
    Attributes normal;
    Attributes important;
};

[[nodiscard]] const ElementRule* element(std::wstring_view name) noexcept;
[[nodiscard]] bool extended_property(std::wstring_view name) noexcept;
[[nodiscard]] bool presentation_attribute(std::wstring_view name) noexcept;
[[nodiscard]] bool text_attribute(std::wstring_view name) noexcept;
[[nodiscard]] bool text_position_attribute(std::wstring_view name) noexcept;
[[nodiscard]] bool regular_attribute(const ElementRule& rule, std::wstring_view name) noexcept;
[[nodiscard]] std::optional<std::wstring> normalized_attribute(std::wstring_view name, std::wstring_view value);
[[nodiscard]] std::optional<StyleDeclarations> parse_style_declarations(std::wstring_view style,
    bool allow_unknown_properties = false);
[[nodiscard]] std::optional<Dimensions> viewport(const Attributes& root) noexcept;
[[nodiscard]] std::optional<float> text_length(std::wstring_view value, float relative_to) noexcept;
[[nodiscard]] Dimensions user_viewport(const Attributes& root, Dimensions dimensions) noexcept;
[[nodiscard]] std::wstring_view trim(std::wstring_view text) noexcept;

} // namespace easymarkdown::reader::svg
