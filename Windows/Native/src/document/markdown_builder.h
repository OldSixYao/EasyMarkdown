#pragma once

#include "document/markdown.h"
#include "document/markdown_html.h"
#include "document/markdown_source.h"

#include <md4c.h>

#include <span>
#include <unordered_map>
#include <unordered_set>

namespace easymarkdown::document::markdown_build {

struct ListState {
    unsigned ordinal{};
    wchar_t delimiter{L'.'};
    bool ordered{}, used{true};
    std::wstring marker;
};

struct OpenSpan {
    std::size_t start{};
    InlineStyle style{};
    std::wstring target;
    std::uint32_t image_width{}, image_height{};
};

struct HtmlSpan {
    std::string name;
    OpenSpan style;
};

struct OpenDisclosure {
    std::uint32_t index;
    bool custom_summary{};
};

enum class CellDisclosureStage { awaiting_summary, summary, body };

struct OpenCellDisclosure {
    std::size_t slot, table_depth;
    SourceRange opening;
    CellDisclosureStage stage{CellDisclosureStage::awaiting_summary};
};

struct HtmlListItem {
    std::size_t block;
    std::optional<std::int32_t> value;
};

struct HtmlList {
    bool ordered{}, reversed{};
    wchar_t marker_type{};
    std::optional<std::int32_t> start;
    std::vector<HtmlListItem> items;
};

struct HtmlTableRow {
    std::size_t block, group;
};

struct OpenNestedTable {
    std::uint32_t index;
    std::size_t group{};
    std::vector<std::size_t> row_groups;
    std::uint32_t last_child{no_table};
    bool row_open{}, cell_open{}, caption{};
};

struct HtmlTable {
    std::vector<HtmlTableRow> rows;
    std::vector<OpenNestedTable> nested;
    std::size_t group{};
    std::size_t opening{};
    std::uint32_t last_child{no_table};
    unsigned flattened_depth{};
    bool cell_open{};
};

struct PendingHtmlTag {
    std::string text;
    SourceRange source;
};

struct TableContinuations {
    struct Opening {
        std::size_t start;
        std::optional<std::size_t> first_blank;
    };

    std::vector<Opening> openings;
    std::vector<SourceRange> ranges;
};

class MarkdownBuilder {
public:
    MarkdownBuilder(std::string_view source, MarkdownMode mode, std::size_t utf16_length,
        TableContinuations* discovery = nullptr)
        : source_(source), table_discovery_(discovery) {
        result_.mode = mode;
        result_.source_size = source.size();
        result_.fits_lightweight = utf16_length <= lightweight_utf16_limit;
        result_.fits_full = true;
    }

    std::optional<MarkdownDocument> parse(std::span<const SourceRange> tables = {});

private:
    template <typename Callback>
    static int invoke(void* state, Callback&& callback) noexcept {
        try {
            return callback(*static_cast<MarkdownBuilder*>(state)) ? 0 : 1;
        } catch (...) {
            // Never unwind through the MD4C callback stack.
            return 1;
        }
    }

    bool count_node() noexcept;
    bool enter_block(MD_BLOCKTYPE type, const void* detail);
    bool leave_block(MD_BLOCKTYPE type);
    bool enter_span(MD_SPANTYPE type, const void* detail);
    bool leave_span();
    bool text(MD_TEXTTYPE type, std::string_view text);
    void begin(BlockKind kind, bool implicit = false);
    void finish(bool exact_source = false);
    void finish_implicit();
    void start_code(const MD_BLOCK_CODE_DETAIL& detail);
    void start_item(const MD_BLOCK_LI_DETAIL& detail);
    void preserve_parent_marker();
    void add_separator();
    void begin_cell(MD_ALIGN alignment);
    void end_cell() noexcept;
    void set_anchor(MarkdownBlock& block);
    void set_source(SourceRange range);
    void finish_source();
    void ensure_paragraph();
    void add_span(OpenSpan span);
    void put(std::wstring_view value, SourceRange range);
    void put_literal(std::string_view value, SourceRange range);
    void put_normal(std::string_view value, SourceRange range);
    void put_space(SourceRange range);
    void put_break(bool hard);
    void put_generated(MD_TEXTTYPE type, std::string_view value);
    void put_html(std::string_view value, SourceRange range);
    void continue_html_tag(std::string_view& value, std::size_t& source);
    void flush_html_tag();
    void put_html_text(std::string_view value, SourceRange range);
    void handle_tag(const markdown_html::Tag& tag, SourceRange range);
    bool handle_disclosure(const markdown_html::Tag& tag, SourceRange range);
    bool handle_cell_disclosure(const markdown_html::Tag& tag, SourceRange range);
    void start_cell_disclosure(const markdown_html::Tag& tag, SourceRange range);
    void begin_cell_disclosure_body(SourceRange range);
    void finish_cell_disclosure(SourceRange range);
    void finish_cell_disclosures();
    bool handle_html_structure(const markdown_html::Tag& tag, SourceRange range);
    bool handle_html_table(const markdown_html::Tag& tag, SourceRange range);
    bool handle_nested_html_table(const markdown_html::Tag& tag, SourceRange range);
    [[nodiscard]] TableCell* active_html_cell() noexcept;
    [[nodiscard]] bool html_table_gap() const noexcept;
    void html_cell_boundary(std::size_t start, SourceRange range);
    void start_html_table_row(SourceRange range);
    void finish_html_table_cell();
    void finish_html_table_row();
    void finish_html_table();
    void start_nested_html_table(SourceRange range);
    void start_nested_html_row(SourceRange range);
    void finish_nested_html_cell();
    void finish_nested_html_row();
    void finish_nested_html_table(SourceRange range);
    void trim_html_cell(std::size_t start);
    void start_html_list(const markdown_html::Tag& tag, SourceRange range);
    void start_html_list_item(const markdown_html::Tag& tag, SourceRange range);
    void finish_html_list();
    void finish_html_fragment();
    void observe_table_tag(const markdown_html::Tag& tag, SourceRange range);
    void record_table_continuation();
    [[nodiscard]] MD_OFFSET table_continuation_end(MD_OFFSET line_start) const noexcept;
    void split_html_block(BlockKind kind = BlockKind::paragraph);
    void start_html_block(BlockKind kind, SourceRange range);
    void apply_html_context() noexcept;
    void record_html_anchor(const markdown_html::Tag& tag);
    [[nodiscard]] bool empty_html_paragraph() const noexcept;
    void open_html_style(const markdown_html::Tag& tag);
    void finish_html_styles();
    void close_html_style(std::string_view name);
    void add_html_image(const markdown_html::Tag& tag, SourceRange range);

    const markdown_source::Source source_;
    MarkdownDocument result_;
    std::optional<MarkdownBlock> block_;
    std::vector<ListState> lists_;
    std::vector<OpenSpan> spans_;
    std::vector<HtmlSpan> html_spans_;
    std::vector<OpenDisclosure> disclosures_;
    std::vector<OpenCellDisclosure> cell_disclosures_;
    std::vector<HtmlList> html_lists_;
    std::optional<HtmlTable> html_table_;
    std::optional<PendingHtmlTag> pending_html_tag_;
    std::string suppressed_html_;
    std::unordered_set<std::wstring> anchors_;
    std::unordered_map<std::wstring, unsigned> anchor_suffixes_;
    std::size_t cursor_{}, node_count_{}, fence_width_{}, html_explicit_break_end_{};
    std::size_t html_grid_cells_{};
    std::uint32_t next_table_{}, current_table_{no_table};
    unsigned quote_depth_{}, html_quote_depth_{}, suppressed_depth_{};
    char fence_{};
    bool implicit_{}, anchored_{}, raw_block_{}, table_header_{}, exact_html_source_{};
    bool skip_pre_newline_{};
    TableContinuations* table_discovery_{};
    std::span<const SourceRange> continued_tables_;
};

} // namespace easymarkdown::document::markdown_build
