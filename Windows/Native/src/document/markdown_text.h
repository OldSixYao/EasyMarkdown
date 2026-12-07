#pragma once

#include "document/markdown.h"

#include <md4c.h>

namespace easymarkdown::document::markdown_text {

struct Scalar {
    std::uint32_t value{};
    std::size_t bytes{};
};

[[nodiscard]] Scalar utf8_scalar(std::string_view text) noexcept;
void append_scalar(std::wstring& output, std::uint32_t scalar);
[[nodiscard]] std::wstring decode(std::string_view text);
[[nodiscard]] std::wstring decode_entity(std::string_view entity);
[[nodiscard]] std::wstring decode_attribute(const MD_ATTRIBUTE& attribute);
[[nodiscard]] std::wstring slug(std::wstring_view title);

void append_mapping(MarkdownBlock& block, std::wstring_view text, SourceRange source);
void append_utf8(MarkdownBlock& block, std::string_view text, std::size_t source_offset);
void trim_trailing_breaks(MarkdownBlock& block, std::size_t minimum);

} // namespace easymarkdown::document::markdown_text
