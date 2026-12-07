#include "reader/reader_layout.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace easymarkdown::reader {
namespace {

using document::MarkdownBlock;

DWRITE_TEXT_ALIGNMENT text_alignment(document::TableAlignment alignment) noexcept {
    switch (alignment) {
    case document::TableAlignment::centered: return DWRITE_TEXT_ALIGNMENT_CENTER;
    case document::TableAlignment::trailing: return DWRITE_TEXT_ALIGNMENT_TRAILING;
    default: return DWRITE_TEXT_ALIGNMENT_LEADING;
    }
}

} // namespace

void ReaderLayout::layout_table(UnitLayout& result, const FlowUnit& unit, float top, float padding) const {
    const auto& block = model_->blocks[unit.block];
    const float column_width = table_column_width(block, result.width, block.table_columns ? block.table_columns : block.cells.size());
    const float cell_padding = std::clamp(column_width * 0.12F, 1.0F, padding);
    result.runs.reserve(block.cells.size());
    result.table_cells.reserve(block.cells.size());
    result.nested_viewports.resize(block.nested_tables.size());
    for (std::size_t column = 0; column < block.cells.size(); ++column) {
        const auto& cell = block.cells[column];
        const auto slot = block.table_columns ? cell.column : column;
        const auto left = result.x + column_width * static_cast<float>(slot);
        const auto right = left + column_width * cell.column_span;
        auto source_block = unit.block;
        auto text_start = cell.start;
        if (cell.continued && cell.row_offset <= source_block) {
            source_block -= cell.row_offset;
            const auto& owner = model_->blocks[source_block];
            const auto found = std::ranges::find_if(owner.cells, [&](const auto& candidate) {
                return candidate.column == cell.column && !candidate.continued;
            });
            text_start = found == owner.cells.end() ? 0 : found->start;
        }
        result.table_cells.push_back({left, right, source_block, text_start,
            cell.header, cell.continued, cell.row_span > 1});
        const auto origin = D2D1::Point2F(left + cell_padding, top);
        const auto width = std::max(1.0F, right - left - cell_padding * 2.0F);
        static_cast<void>(layout_cell(result, block, cell, origin, width, unit.block));
    }
}

float ReaderLayout::layout_cell(UnitLayout& result, const MarkdownBlock& block, const document::TableCell& cell,
    D2D1_POINT_2F origin, float width, std::size_t block_index, std::uint32_t table) const {
    auto start = cell.start;
    const auto end = cell.start + cell.length;
    for (auto child = cell.first_table; child != document::no_table; child = block.nested_tables[child].next) {
        const auto& nested = block.nested_tables[child];
        if (nested.columns == 0 || nested.start < start || nested.end > end) continue;
        if (start < nested.start) origin.y = layout_cell_text(result, block, cell, start, nested.start, origin, width, table);
        origin.y = layout_nested_table(result, block, child, origin, width, block_index);
        start = nested.end;
        if (start < end && block.text[start] == L'\n') ++start;
    }
    if (start < end || cell.length == 0) origin.y = layout_cell_text(result, block, cell, start, end, origin, width, table);
    return origin.y;
}

float ReaderLayout::layout_nested_table(UnitLayout& result, const MarkdownBlock& block, std::uint32_t scope,
    D2D1_POINT_2F origin, float width, std::size_t block_index) const {
    const auto& table = block.nested_tables[scope];
    constexpr float padding = 5.0F;
    const float column_width = table_column_width(block, width, table.columns);
    const float inset = std::clamp(column_width * 0.12F, 1.0F, padding);
    const float row_height = line_height(block) + 2.0F * padding;
    if (!table.rows.empty() && table.start < table.rows.front().start) {
        origin.y = layout_cell_text(result, block, {}, table.start, table.rows.front().start, origin, width, table.parent);
    }
    const float grid_top = origin.y;
    for (std::size_t index = 0; index < table.rows.size(); ++index) {
        const auto& row = table.rows[index];
        const float top = origin.y;
        float bottom = top + row_height;
        std::vector<std::size_t> borders;
        borders.reserve(row.cells.size());
        for (const auto& cell : row.cells) {
            const float left = origin.x + static_cast<float>(cell.column) * column_width;
            const float right = left + static_cast<float>(cell.column_span) * column_width;
            auto target = cell.start;
            if (cell.continued && cell.row_offset <= index) {
                const auto& owner = table.rows[index - cell.row_offset];
                const auto found = std::ranges::find_if(owner.cells, [&](const auto& item) {
                    return !item.continued && item.column == cell.column;
                });
                if (found != owner.cells.end()) target = found->start;
            }
            borders.push_back(result.table_cells.size());
            result.table_cells.push_back({left, right, block_index, target, cell.header, cell.continued,
                cell.row_span > 1, top, 0, true, scope});
            bottom = std::max(bottom, layout_cell(result, block, cell, {left + inset, top + padding},
                std::max(1.0F, right - left - 2.0F * inset), block_index, scope) + padding);
        }
        for (const auto border : borders) result.table_cells[border].bottom = bottom;
        origin.y = bottom;
    }
    result.nested_viewports[scope] = {{origin.x, grid_top, origin.x + width, origin.y},
        std::max(0.0F, column_width * static_cast<float>(table.columns) - width), table.parent};
    return origin.y;
}

float ReaderLayout::layout_cell_text(UnitLayout& result, const MarkdownBlock& block, const document::TableCell& style,
    std::size_t start, std::size_t end, D2D1_POINT_2F origin, float width, std::uint32_t table) const {
    if (start == end) return layout_cell_runs(result, block, style, start, end, origin, width, table);
    auto cursor = start;
    const auto first = std::ranges::lower_bound(block.cell_disclosures, start, {}, &document::CellDisclosure::summary);
    for (auto item = first; item != block.cell_disclosures.end() && item->summary < end; ++item) {
        if (item->summary < cursor || item->body > end) continue;
        if (cursor < item->summary) origin.y = layout_cell_runs(result, block, style, cursor, item->summary, origin, width, table);
        const float marker = std::min(width * 0.25F, 20.0F);
        const auto bounds = D2D1::RectF(origin.x, origin.y, origin.x + marker, origin.y + line_height(block));
        result.disclosures.push_back({bounds, item->id, item->summary, table});
        origin.y = layout_cell_runs(result, block, style, item->summary, item->body,
            {origin.x + marker, origin.y}, std::max(1.0F, width - marker), table);
        cursor = item->body;
        if (cursor < end && block.text[cursor] == L'\n') ++cursor;
    }
    if (cursor < end) origin.y = layout_cell_runs(result, block, style, cursor, end, origin, width, table);
    return origin.y;
}

float ReaderLayout::layout_cell_runs(UnitLayout& result, const MarkdownBlock& block, const document::TableCell& style,
    std::size_t start, std::size_t end, D2D1_POINT_2F origin, float width, std::uint32_t table) const {
    const auto text = std::wstring_view(block.text).substr(start, end - start);
    std::size_t cursor{};
    do {
        const auto next = next_fragment(text, cursor);
        auto run = make_run(block, start + cursor, start + next, text_alignment(style.alignment),
            origin, width, result.images, style.header, table);
        origin.y += run.height;
        result.runs.push_back(std::move(run));
        cursor = next;
    } while (cursor < text.size());
    return origin.y;
}

} // namespace easymarkdown::reader
