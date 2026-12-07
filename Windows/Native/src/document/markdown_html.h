#pragma once

#include "document/markdown.h"

namespace easymarkdown::document::markdown_html {

struct Tag {
    std::size_t length{};
    std::string name;
    std::string_view attributes;
    bool closing{}, self_closing{};
};

[[nodiscard]] std::optional<Tag> first_tag(std::string_view text);
[[nodiscard]] bool unfinished_tag(std::string_view text) noexcept;
[[nodiscard]] std::wstring attribute(std::string_view attributes, std::string_view name);
[[nodiscard]] bool has_attribute(std::string_view attributes, std::string_view name) noexcept;
[[nodiscard]] std::optional<std::int32_t> integer_attribute(std::string_view attributes, std::string_view name) noexcept;
[[nodiscard]] std::size_t entity_size(std::string_view text) noexcept;
[[nodiscard]] InlineStyle style(std::string_view name) noexcept;
[[nodiscard]] bool suppress_contents(const Tag& tag) noexcept;
[[nodiscard]] bool raw_text_element(std::string_view name) noexcept;
[[nodiscard]] bool void_element(std::string_view name) noexcept;
[[nodiscard]] bool block_boundary(std::string_view name) noexcept;

} // namespace easymarkdown::document::markdown_html
