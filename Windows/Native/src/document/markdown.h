#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace easymarkdown::document {

enum class MarkdownMode { lightweight, full };
inline constexpr std::size_t lightweight_utf16_limit = 160'000;
inline constexpr std::size_t full_utf16_limit = 500'000;
// Leave enough room to round back to a UTF-8 boundary and still detect a clipped input.
inline constexpr std::size_t full_preview_probe_bytes = full_utf16_limit * 3 + 4;

// A valid UTF-8 document uses at most three bytes per UTF-16 code unit.
[[nodiscard]] constexpr bool can_fit_markdown_by_utf8_length(std::size_t bytes, MarkdownMode mode) noexcept {
    const auto units = mode == MarkdownMode::lightweight ? lightweight_utf16_limit : full_utf16_limit;
    return bytes <= units * 3;
}

enum class BlockKind { paragraph, heading, code, separator, table_row, plain_text };
enum class InlineStyle : unsigned {
    none = 0, emphasis = 1, strong = 2, code = 4, strikethrough = 8, link = 16, image = 32,
    underline = 64,
    superscript = 128, subscript = 256, small_text = 512, highlight = 1024,
};
enum class TableAlignment { leading, centered, trailing };

inline constexpr auto no_disclosure = std::numeric_limits<std::uint32_t>::max();
inline constexpr auto no_table = std::numeric_limits<std::uint32_t>::max();

struct TextPosition {
    std::size_t block{}, offset{};
    auto operator<=>(const TextPosition&) const = default;
};

struct TextRange {
    TextPosition start, end;
    bool operator==(const TextRange&) const = default;
};

struct SourceRange {
    std::size_t start{}, end{};
    bool operator==(const SourceRange&) const = default;
};

struct InlineSpan {
    std::size_t start{}, length{};
    InlineStyle style{};
    std::wstring target;
    std::uint32_t image_width{}, image_height{};
};

struct TableCell {
    std::size_t start{}, length{};
    TableAlignment alignment{};
    std::uint16_t column{}, column_span{1}, row_span{1};
    bool header{}, continued{};
    std::uint32_t row_offset{};
    std::uint32_t first_table{no_table};
};

struct NestedTableRow {
    std::size_t start{}, end{};
    std::vector<TableCell> cells;
};

// All ranges refer to the containing MarkdownBlock's text.
struct NestedTable {
    std::size_t start{}, end{};
    std::vector<NestedTableRow> rows;
    std::uint32_t parent{no_table}, next{no_table};
    std::uint16_t columns{};
};

struct TextMapping {
    std::uint32_t start{}, end{};
    std::uint32_t display_start{}, display_end{};
    std::uint8_t source_stride{}, display_stride{};
};

struct HtmlAnchor {
    std::wstring name;
    std::size_t offset{};
    std::uint32_t disclosure{no_disclosure};
};

struct CellDisclosure {
    std::uint32_t id;
    std::size_t summary{}, body{}, end{};
};

struct MarkdownBlock {
    BlockKind kind{};
    std::wstring text;
    std::vector<InlineSpan> spans;
    SourceRange source;
    std::vector<TableCell> cells;
    unsigned level{}, indent{};
    bool quoted{}, table_header{};
    std::wstring marker, info;
    std::wstring anchor;
    std::vector<TextMapping> mapping;
    std::uint32_t disclosure{no_disclosure};
    std::uint16_t table_columns{};
    std::vector<HtmlAnchor> html_anchors;
    std::uint32_t table{no_table};
    std::vector<NestedTable> nested_tables;
    std::vector<CellDisclosure> cell_disclosures;
};

struct MarkdownDisclosure {
    std::size_t summary{};
    std::size_t end{};
    bool open{};
    bool inside_cell{};
    std::uint32_t parent{no_disclosure};
};

struct MarkdownDocument {
    std::vector<MarkdownBlock> blocks;
    MarkdownMode mode{};
    std::size_t source_size{};
    bool fits_lightweight{}, fits_full{};
    bool has_raw_html{};
    bool truncated{};
    std::vector<MarkdownDisclosure> disclosures;

    [[nodiscard]] TextPosition display_position(std::size_t source_offset) const noexcept;
    [[nodiscard]] std::size_t source_offset(TextPosition position) const noexcept;
    [[nodiscard]] std::optional<TextPosition> anchor_position(std::wstring_view name) const noexcept;
    [[nodiscard]] std::vector<std::uint32_t> disclosures_at_anchor(std::wstring_view name) const;
    [[nodiscard]] std::wstring selected_text(TextRange range, MarkdownMode presentation) const;
    [[nodiscard]] MarkdownDocument with_visible_disclosures(const std::vector<bool>& expanded, std::wstring_view default_summary) const;
};

// Full reading falls back to a bounded literal preview beyond the UTF-16 limit.
[[nodiscard]] std::optional<MarkdownDocument> parse_markdown(std::string_view source, MarkdownMode mode);
[[nodiscard]] std::vector<TextRange> find_matches(const MarkdownDocument& document, std::wstring_view query);
[[nodiscard]] std::vector<TextRange> find_matches(const MarkdownDocument& document, std::wstring_view query,
    MarkdownMode presentation);
[[nodiscard]] bool is_markdown(const std::filesystem::path& path);

} // namespace easymarkdown::document
