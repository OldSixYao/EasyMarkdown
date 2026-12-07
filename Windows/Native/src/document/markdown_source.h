#pragma once

#include "document/markdown.h"

namespace easymarkdown::document::markdown_source {

struct SourceLine {
    std::size_t start{}, end{}, next{};
};

class Source {
public:
    explicit Source(std::string_view text);

    [[nodiscard]] std::string_view view() const noexcept { return text_; }
    [[nodiscard]] SourceLine line(std::size_t offset) const noexcept;
    [[nodiscard]] std::optional<SourceRange> range_for(std::string_view text) const noexcept;
    [[nodiscard]] std::optional<SourceLine> next_content(std::size_t cursor) const noexcept;
    [[nodiscard]] std::optional<SourceLine> separator(std::size_t cursor) const noexcept;
    [[nodiscard]] std::optional<SourceLine> opening_fence(std::size_t cursor, char character, std::size_t& count) const noexcept;
    [[nodiscard]] bool is_closing_fence(SourceLine line, char character, std::size_t count) const noexcept;
    [[nodiscard]] bool is_setext_underline(SourceLine line, unsigned level) const noexcept;
    [[nodiscard]] bool is_atx_heading(SourceLine line) const noexcept;
    [[nodiscard]] std::string_view contents(SourceLine line) const noexcept;
    [[nodiscard]] SourceRange line_break(std::size_t cursor) const noexcept;

private:
    std::string_view text_;
    std::vector<std::uint32_t> lines_;
};

} // namespace easymarkdown::document::markdown_source
