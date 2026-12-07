#include "document/markdown.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace easymarkdown::document {
namespace {

struct TextCut {
    std::size_t start, end, removed_before{};
};

class VisibleText {
public:
    VisibleText(const std::vector<CellDisclosure>& disclosures, const std::vector<bool>& expanded) {
        for (const auto& item : disclosures) {
            if (item.body < item.end && (item.id >= expanded.size() || !expanded[item.id])) cuts_.push_back({item.body, item.end});
        }
        std::ranges::sort(cuts_, {}, &TextCut::start);
        std::size_t kept{};
        for (const auto cut : cuts_) {
            if (kept != 0 && cuts_[kept - 1].end >= cut.start) {
                cuts_[kept - 1].end = std::max(cuts_[kept - 1].end, cut.end);
            } else {
                cuts_[kept++] = cut;
            }
        }
        cuts_.resize(kept);
        std::size_t removed{};
        for (auto& cut : cuts_) {
            cut.removed_before = removed;
            removed += cut.end - cut.start;
        }
    }

    [[nodiscard]] bool empty() const noexcept { return cuts_.empty(); }

    [[nodiscard]] std::size_t offset(std::size_t original) const noexcept {
        const auto* cut = preceding(original);
        return cut ? original - cut->removed_before - (std::min(original, cut->end) - cut->start) : original;
    }

    [[nodiscard]] bool hides(std::size_t original) const noexcept {
        const auto* cut = preceding(original);
        return cut && original < cut->end;
    }

    void replace_text(std::wstring& text) const {
        std::wstring shown;
        shown.reserve(offset(text.size()));
        fragments(0, text.size(), [&](std::size_t start, std::size_t end) { shown.append(text, start, end - start); });
        text = std::move(shown);
    }

    [[nodiscard]] std::vector<TextMapping> map_sources(const std::vector<TextMapping>& original) const {
        std::vector<TextMapping> mapping;
        mapping.reserve(original.size());
        for (const auto& item : original) {
            fragments(item.display_start, item.display_end, [&](std::size_t start, std::size_t end) {
                const auto source = [&](std::size_t position) {
                    if (position == item.display_end) return item.end;
                    if (item.display_stride == 0) return item.start;
                    return static_cast<std::uint32_t>(item.start + (position - item.display_start) / item.display_stride * item.source_stride);
                };
                mapping.push_back({source(start), source(end), static_cast<std::uint32_t>(offset(start)),
                    static_cast<std::uint32_t>(offset(end)), item.source_stride, item.display_stride});
            });
        }
        return mapping;
    }

private:
    [[nodiscard]] const TextCut* preceding(std::size_t position) const noexcept {
        const auto found = std::ranges::upper_bound(cuts_, position, {}, &TextCut::start);
        return found == cuts_.begin() ? nullptr : &*std::prev(found);
    }

    void fragments(std::size_t start, std::size_t end, auto emit) const {
        auto cut = std::ranges::upper_bound(cuts_, start, {}, &TextCut::end);
        for (; cut != cuts_.end() && cut->start < end; ++cut) {
            if (start < cut->start) emit(start, cut->start);
            start = cut->end;
        }
        if (start < end) emit(start, end);
    }

    std::vector<TextCut> cuts_;
};

void remap_cells(std::vector<TableCell>& cells, const VisibleText& text) {
    for (auto& cell : cells) {
        const auto end = text.offset(cell.start + cell.length);
        cell.start = text.offset(cell.start);
        cell.length = end - cell.start;
    }
}

void project_cell_disclosures(MarkdownBlock& block, const std::vector<bool>& expanded,
    const std::vector<bool>& hidden_body) {
    const VisibleText text(block.cell_disclosures, expanded);
    std::erase_if(block.html_anchors, [&](const auto& anchor) {
        return anchor.disclosure < hidden_body.size() && hidden_body[anchor.disclosure];
    });
    if (text.empty()) return;
    text.replace_text(block.text);
    block.mapping = text.map_sources(block.mapping);
    for (auto& anchor : block.html_anchors) anchor.offset = text.offset(anchor.offset);
    for (auto& span : block.spans) {
        const auto end = text.offset(span.start + span.length);
        span.start = text.offset(span.start);
        span.length = end - span.start;
    }
    std::erase_if(block.spans, [](const auto& span) { return span.length == 0; });
    remap_cells(block.cells, text);
    for (auto& table : block.nested_tables) {
        if (text.hides(table.start)) {
            table.columns = 0;
            table.rows.clear();
        }
        table.start = text.offset(table.start);
        table.end = text.offset(table.end);
        for (auto& row : table.rows) {
            row.start = text.offset(row.start);
            row.end = text.offset(row.end);
            remap_cells(row.cells, text);
        }
    }
    std::erase_if(block.cell_disclosures, [&](const auto& item) { return text.hides(item.summary); });
    for (auto& item : block.cell_disclosures) {
        item.summary = text.offset(item.summary);
        item.body = text.offset(item.body);
        item.end = text.offset(item.end);
    }
}

} // namespace

MarkdownDocument MarkdownDocument::with_visible_disclosures(const std::vector<bool>& expanded, std::wstring_view default_summary) const {
    MarkdownDocument visible{.mode = mode, .source_size = source_size, .fits_lightweight = fits_lightweight, .fits_full = fits_full,
        .has_raw_html = has_raw_html, .truncated = truncated};
    const auto omitted = blocks.size();
    std::vector<std::size_t> indices(blocks.size(), omitted);
    std::vector<bool> hidden_body(disclosures.size());
    for (std::size_t id = 0; id < disclosures.size(); ++id) {
        const auto parent = disclosures[id].parent;
        hidden_body[id] = id >= expanded.size() || !expanded[id] || (parent < id && hidden_body[parent]);
    }
    for (std::size_t index = 0; index < blocks.size();) {
        indices[index] = visible.blocks.size();
        auto& shown = visible.blocks.emplace_back(blocks[index]);
        if (!shown.cell_disclosures.empty()) project_cell_disclosures(shown, expanded, hidden_body);
        for (auto& cell : shown.cells) {
            if (cell.continued && cell.row_offset <= index) {
                const auto owner = indices[index - cell.row_offset];
                cell.row_offset = owner == omitted ? 0 : static_cast<std::uint32_t>(indices[index] - owner);
            }
        }
        ++index;
        if (shown.disclosure == no_disclosure) continue;
        if (shown.text.empty()) shown.text.assign(default_summary);
        if (shown.disclosure < hidden_body.size() && hidden_body[shown.disclosure]) index = std::max(index, disclosures[shown.disclosure].end);
    }
    return visible;
}

std::vector<std::uint32_t> MarkdownDocument::disclosures_at_anchor(std::wstring_view name) const {
    std::vector<std::uint32_t> result;
    if (name.empty()) return result;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        const auto& block = blocks[index];
        const auto anchor = std::ranges::find(block.html_anchors, name, &HtmlAnchor::name);
        if (block.anchor != name && anchor == block.html_anchors.end()) continue;
        for (std::uint32_t id = 0; id < disclosures.size(); ++id) {
            const auto& group = disclosures[id];
            if (group.summary >= index) break;
            if (!group.inside_cell && index < group.end) result.push_back(id);
        }
        if (block.anchor != name) {
            const auto first = result.size();
            for (auto id = anchor->disclosure; id < disclosures.size(); id = disclosures[id].parent) result.push_back(id);
            std::ranges::reverse(result.begin() + static_cast<std::ptrdiff_t>(first), result.end());
        }
        break;
    }
    return result;
}

} // namespace easymarkdown::document
