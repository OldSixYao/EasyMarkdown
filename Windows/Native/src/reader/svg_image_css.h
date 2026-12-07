#pragma once

#include "reader/svg_image_attributes.h"

#include <array>
#include <span>
#include <vector>

namespace easymarkdown::reader::svg {

inline constexpr std::size_t maximum_style_units = 64 * 1024;

using Classes = std::vector<std::wstring>;

struct StyleElement {
    std::wstring_view tag;
    std::wstring id;
    Classes classes;
};

[[nodiscard]] Classes read_class_names(std::wstring_view text);

class Stylesheet {
public:
    [[nodiscard]] bool append(std::wstring_view source);
    [[nodiscard]] bool apply(const StyleElement& element, std::span<const StyleElement> ancestors,
        std::wstring_view inline_style, Attributes& attributes) const;

private:
    using Rank = std::array<unsigned, 3>;

    struct CompoundSelector {
        std::wstring element;
        std::wstring id;
        Classes classes;

        [[nodiscard]] Rank rank() const noexcept;
        [[nodiscard]] static std::optional<CompoundSelector> parse(std::wstring_view source);
        [[nodiscard]] bool matches(const StyleElement& candidate) const noexcept;
    };

    struct Selector {
        enum class Relation { none, descendant, child };
        struct Part {
            CompoundSelector compound;
            Relation relation_to_previous{};
        };

        std::vector<Part> parts;
        Rank rank{};

        [[nodiscard]] static std::optional<Selector> parse(std::wstring_view source);
        [[nodiscard]] bool matches(const StyleElement& element, std::span<const StyleElement> ancestors) const noexcept;
    };

    struct Rule {
        std::vector<Selector> selectors;
        StyleDeclarations declarations;
    };

    [[nodiscard]] bool add_rule(std::wstring_view selectors, std::wstring_view source);

    std::size_t source_units_{};
    std::size_t selector_count_{};
    std::vector<Rule> rules_;
};

} // namespace easymarkdown::reader::svg
