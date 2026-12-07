#include "document/markdown_builder.h"
#include "document/markdown_text.h"

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace easymarkdown::document::markdown_build {
namespace {

constexpr std::size_t maximum_columns = 128;
constexpr std::size_t maximum_cells = 65'536;
constexpr std::size_t maximum_nested_depth = 8;

TableAlignment cell_alignment(const markdown_html::Tag& tag) {
    auto align = markdown_html::attribute(tag.attributes, "align");
    std::ranges::transform(align, align.begin(), [](wchar_t ch) {
        return ch >= L'A' && ch <= L'Z' ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch;
    });
    if (align == L"right") return TableAlignment::trailing;
    if (align == L"center" || (align.empty() && tag.name == "th")) return TableAlignment::centered;
    return TableAlignment::leading;
}

bool row_group(std::string_view element) noexcept {
    return element == "thead" || element == "tbody" || element == "tfoot";
}

TableCell make_cell(const markdown_html::Tag& tag, std::size_t start) {
    const auto width = markdown_html::integer_attribute(tag.attributes, "colspan").value_or(1);
    const auto height = markdown_html::integer_attribute(tag.attributes, "rowspan").value_or(1);
    return {.start = start, .alignment = cell_alignment(tag), .column_span = static_cast<std::uint16_t>(std::clamp(width, 1, 1000)),
        .row_span = static_cast<std::uint16_t>(height < 0 ? 1 : std::min(height, 65534)), .header = tag.name == "th"};
}

struct Span {
    std::size_t owner, end;
    std::uint16_t column, width;
    bool header;
};

struct GridRow {
    std::vector<TableCell>& cells;
    std::size_t text_end, index, group;
};

bool occupy(std::array<bool, maximum_columns>& row, std::size_t column, std::size_t width) noexcept {
    auto range = std::span(row).subspan(column, width);
    if (std::ranges::contains(range, true)) return false;
    std::ranges::fill(range, true);
    return true;
}

std::optional<std::size_t> place_table_cells(GridRow row, std::size_t ordinal, std::size_t group_end, std::vector<Span>& spans) {
    std::array<bool, maximum_columns> occupied{};
    std::erase_if(spans, [ordinal](const Span& span) { return span.end == ordinal; });
    const auto entries = row.cells.size();
    std::size_t used{};
    for (const auto& span : spans) {
        if (!occupy(occupied, span.column, span.width)) return std::nullopt;
        used = std::max(used, static_cast<std::size_t>(span.column) + span.width);
        row.cells.push_back({.start = row.text_end, .column = span.column,
            .column_span = span.width, .row_span = static_cast<std::uint16_t>(span.end - ordinal),
            .header = span.header, .continued = true, .row_offset = static_cast<std::uint32_t>(row.index - span.owner)});
    }
    std::size_t column{};
    for (auto& cell : std::span(row.cells).first(entries)) {
        const auto width = cell.column_span;
        while (column + width <= maximum_columns && !occupy(occupied, column, width)) ++column;
        if (column + width > maximum_columns) return std::nullopt;
        cell.column = static_cast<std::uint16_t>(column);
        column += width;
        used = std::max(used, column);
        const auto rows = std::min<std::size_t>(group_end - ordinal, cell.row_span ? cell.row_span : 65534);
        cell.row_span = static_cast<std::uint16_t>(rows);
        if (rows > 1) spans.push_back({row.index, ordinal + rows, cell.column, width, cell.header});
    }
    return used;
}

std::optional<std::uint16_t> finish_grid(const std::vector<GridRow>& rows, std::size_t& allocated_cells) {
    std::vector<Span> spans;
    std::size_t maximum{}, total{}, group_end{};
    for (std::size_t row = 0; row < rows.size(); ++row) {
        if (row == group_end) {
            group_end = row + 1;
            while (group_end < rows.size() && rows[group_end].group == rows[row].group) ++group_end;
        }
        const auto used = place_table_cells(rows[row], row, group_end, spans);
        total += rows[row].cells.size();
        if (!used || total > maximum_cells - allocated_cells) return std::nullopt;
        maximum = std::max(maximum, *used);
    }
    allocated_cells += total;
    return static_cast<std::uint16_t>(maximum);
}

} // namespace

bool MarkdownBuilder::handle_html_table(const markdown_html::Tag& tag, SourceRange range) {
    const auto name = std::string_view(tag.name);
    if (block_->kind == BlockKind::code || block_->disclosure != no_disclosure) return false;
    if (!html_table_) {
        if (name != "table" || tag.closing) return false;
        start_html_block(BlockKind::paragraph, range);
        html_table_.emplace();
        html_table_->opening = range.start;
        current_table_ = next_table_++;
        return true;
    }
    if (!html_table_->nested.empty() || html_table_->flattened_depth != 0 || (name == "table" && !tag.closing)) {
        return handle_nested_html_table(tag, range);
    }
    if (name == "table" && tag.closing) {
        set_source(range);
        finish_html_table();
        return true;
    }
    if (row_group(name)) {
        finish_html_table_row();
        ++html_table_->group;
        set_source(range);
        return true;
    }
    if (name == "caption") {
        if (!tag.closing) start_html_block(BlockKind::paragraph, range);
        else {
            set_source(range);
            split_html_block();
        }
        return true;
    }
    if (name == "tr") {
        if (!tag.closing) start_html_table_row(range);
        else {
            set_source(range);
            finish_html_table_row();
        }
        return true;
    }
    if (name == "td" || name == "th") {
        if (tag.closing) {
            set_source(range);
            finish_html_table_cell();
        } else {
            if (block_->kind != BlockKind::table_row) start_html_table_row(range);
            finish_html_table_cell();
            if (!block_->cells.empty()) put(L"\t", {range.start, range.start});
            set_source(range);
            block_->cells.push_back(make_cell(tag, block_->text.size()));
            html_table_->last_child = no_table;
            html_table_->cell_open = true;
        }
        return true;
    }
    if (block_->kind == BlockKind::table_row && (markdown_html::block_boundary(name) || name == "hr")) {
        html_cell_boundary(html_table_->cell_open ? block_->cells.back().start : block_->text.size(), range);
        return true;
    }
    return false;
}

TableCell* MarkdownBuilder::active_html_cell() noexcept {
    if (!html_table_ || block_->kind != BlockKind::table_row) return nullptr;
    if (html_table_->nested.empty()) return html_table_->cell_open ? &block_->cells.back() : nullptr;
    const auto& current = html_table_->nested.back();
    return current.cell_open ? &block_->nested_tables[current.index].rows.back().cells.back() : nullptr;
}

bool MarkdownBuilder::html_table_gap() const noexcept {
    if (!html_table_ || block_->kind != BlockKind::table_row) return false;
    if (html_table_->nested.empty()) return !html_table_->cell_open;
    const auto& current = html_table_->nested.back();
    return !current.cell_open && !current.caption;
}

void MarkdownBuilder::html_cell_boundary(std::size_t start, SourceRange range) {
    if (block_->text.size() > start && block_->text.back() != L'\n') put(L"\n", range);
    else set_source(range);
}

void MarkdownBuilder::start_html_table_row(SourceRange range) {
    finish_html_table_row();
    start_html_block(BlockKind::table_row, range);
    block_->table = current_table_;
}

void MarkdownBuilder::finish_html_table_cell() {
    if (!html_table_->cell_open) return;
    finish_cell_disclosures();
    trim_html_cell(block_->cells.back().start);
    end_cell();
    html_table_->cell_open = false;
}

void MarkdownBuilder::trim_html_cell(std::size_t start) {
    finish_html_styles();
    markdown_text::trim_trailing_breaks(*block_, std::max(start, html_explicit_break_end_));
    for (auto it = block_->spans.rbegin(); it != block_->spans.rend() && it->start >= start; ++it) {
        it->start = std::min(it->start, block_->text.size());
        it->length = std::min(it->length, block_->text.size() - it->start);
    }
}

void MarkdownBuilder::finish_html_table_row() {
    if (block_->kind != BlockKind::table_row) return;
    finish_html_table_cell();
    html_table_->rows.push_back({result_.blocks.size(), html_table_->group});
    split_html_block();
}

void MarkdownBuilder::finish_html_table() {
    while (!html_table_->nested.empty()) finish_nested_html_table({cursor_, cursor_});
    finish_html_table_row();
    auto rows = std::move(html_table_->rows);
    html_table_.reset();
    current_table_ = no_table;
    std::vector<GridRow> grid;
    grid.reserve(rows.size());
    for (const auto& row : rows) {
        auto& block = result_.blocks[row.block];
        grid.push_back({block.cells, block.text.size(), row.block, row.group});
    }
    const auto columns = finish_grid(grid, html_grid_cells_);
    for (const auto& row : rows) {
        auto& block = result_.blocks[row.block];
        if (columns) {
            block.table_columns = *columns;
            block.table_header = !block.cells.empty() && std::ranges::all_of(block.cells, &TableCell::header);
        } else {
            // Retain text and source positions for a grid beyond the column or cell budget.
            block.kind = BlockKind::paragraph;
            block.table_header = false;
            block.table = no_table;
            block.cells.clear();
            block.nested_tables.clear();
        }
    }
}

bool MarkdownBuilder::handle_nested_html_table(const markdown_html::Tag& tag, SourceRange range) {
    const auto name = std::string_view(tag.name);
    if (html_table_->flattened_depth != 0) {
        if (name == "table") {
            if (tag.closing) --html_table_->flattened_depth;
            else ++html_table_->flattened_depth;
        }
        if (!markdown_html::block_boundary(name)) return false;
        const auto* cell = active_html_cell();
        html_cell_boundary(cell ? cell->start : block_->text.size(), range);
        return true;
    }
    if (name == "table") {
        if (tag.closing) finish_nested_html_table(range);
        else if (active_html_cell() && html_table_->nested.size() < maximum_nested_depth) start_nested_html_table(range);
        else {
            html_table_->flattened_depth = 1;
            set_source(range);
        }
        return true;
    }
    auto& state = html_table_->nested.back();
    auto& table = block_->nested_tables[state.index];
    if (name == "caption" && !state.row_open) {
        state.caption = !tag.closing;
        if (tag.closing) trim_html_cell(table.start);
        set_source(range);
    } else if (row_group(name)) {
        finish_nested_html_row();
        ++state.group;
        set_source(range);
    } else if (name == "tr") {
        if (tag.closing) finish_nested_html_row();
        else start_nested_html_row(range);
        set_source(range);
    } else if (name == "td" || name == "th") {
        finish_nested_html_cell();
        if (!tag.closing) {
            if (!state.row_open) start_nested_html_row(range);
            auto& cells = table.rows.back().cells;
            if (!cells.empty()) put(L"\t", {range.start, range.start});
            cells.push_back(make_cell(tag, block_->text.size()));
            state.cell_open = true;
            state.last_child = no_table;
        }
        set_source(range);
    } else if (!state.caption && (markdown_html::block_boundary(name) || name == "hr")) {
        html_cell_boundary(state.cell_open ? table.rows.back().cells.back().start : block_->text.size(), range);
    } else {
        return false;
    }
    return true;
}

void MarkdownBuilder::start_nested_html_table(SourceRange range) {
    auto& nesting = html_table_->nested;
    const auto parent = nesting.empty() ? no_table : nesting.back().index;
    auto& last_child = nesting.empty() ? html_table_->last_child : nesting.back().last_child;
    const auto index = static_cast<std::uint32_t>(block_->nested_tables.size());
    auto& cell = *active_html_cell();
    trim_html_cell(cell.start);
    html_cell_boundary(cell.start, {range.start, range.start});
    if (last_child == no_table) cell.first_table = index;
    else block_->nested_tables[last_child].next = index;
    last_child = index;
    block_->nested_tables.push_back({.start = block_->text.size(), .parent = parent});
    nesting.push_back({.index = index});
    set_source(range);
}

void MarkdownBuilder::start_nested_html_row(SourceRange range) {
    finish_nested_html_row();
    auto& state = html_table_->nested.back();
    auto& table = block_->nested_tables[state.index];
    if (state.caption) trim_html_cell(table.start);
    state.caption = false;
    html_cell_boundary(table.start, {range.start, range.start});
    table.rows.push_back({.start = block_->text.size()});
    state.row_groups.push_back(state.group);
    state.row_open = true;
}

void MarkdownBuilder::finish_nested_html_cell() {
    auto& state = html_table_->nested.back();
    if (!state.cell_open) return;
    finish_cell_disclosures();
    auto& cell = block_->nested_tables[state.index].rows.back().cells.back();
    trim_html_cell(cell.start);
    cell.length = block_->text.size() - cell.start;
    state.cell_open = false;
}

void MarkdownBuilder::finish_nested_html_row() {
    auto& state = html_table_->nested.back();
    if (!state.row_open) return;
    finish_nested_html_cell();
    block_->nested_tables[state.index].rows.back().end = block_->text.size();
    state.row_open = false;
}

void MarkdownBuilder::finish_nested_html_table(SourceRange range) {
    finish_nested_html_row();
    const auto state = std::move(html_table_->nested.back());
    html_table_->nested.pop_back();
    auto& table = block_->nested_tables[state.index];
    if (state.caption) trim_html_cell(table.start);
    table.end = block_->text.size();
    std::vector<GridRow> grid;
    grid.reserve(table.rows.size());
    for (std::size_t index = 0; index < table.rows.size(); ++index) {
        auto& row = table.rows[index];
        grid.push_back({row.cells, row.end, index, state.row_groups[index]});
    }
    const auto columns = finish_grid(grid, html_grid_cells_);
    if (columns) table.columns = *columns;
    else table.rows.clear();
    html_cell_boundary(table.start, range);
}

} // namespace easymarkdown::document::markdown_build
