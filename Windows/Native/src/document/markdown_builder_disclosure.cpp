#include "document/markdown_builder.h"
#include "platform/localization.h"

namespace easymarkdown::document::markdown_build {

bool MarkdownBuilder::handle_cell_disclosure(const markdown_html::Tag& tag, SourceRange range) {
    if (tag.name == "details" && !tag.closing) {
        if (!cell_disclosures_.empty() && cell_disclosures_.back().stage == CellDisclosureStage::awaiting_summary) {
            begin_cell_disclosure_body({range.start, range.start});
        }
        start_cell_disclosure(tag, range);
        return true;
    }
    if (cell_disclosures_.empty() || cell_disclosures_.back().table_depth != html_table_->nested.size()) return false;
    auto& state = cell_disclosures_.back();
    if (tag.name == "details" && tag.closing) {
        finish_cell_disclosure(range);
        return true;
    }
    if (tag.name == "summary") {
        if (!tag.closing && state.stage == CellDisclosureStage::awaiting_summary) {
            state.stage = CellDisclosureStage::summary;
            set_source(range);
            return true;
        }
        if (tag.closing && state.stage == CellDisclosureStage::summary) {
            begin_cell_disclosure_body(range);
            return true;
        }
    }
    if (!tag.closing && state.stage == CellDisclosureStage::awaiting_summary) begin_cell_disclosure_body({range.start, range.start});
    return false;
}

void MarkdownBuilder::start_cell_disclosure(const markdown_html::Tag& tag, SourceRange range) {
    const auto start = active_html_cell()->start;
    trim_html_cell(start);
    html_cell_boundary(start, {range.start, range.start});
    const auto id = static_cast<std::uint32_t>(result_.disclosures.size());
    const auto block = result_.blocks.size();
    auto parent = no_disclosure;
    for (auto item = cell_disclosures_.rbegin(); item != cell_disclosures_.rend(); ++item) {
        if (item->stage != CellDisclosureStage::body) continue;
        parent = block_->cell_disclosures[item->slot].id;
        break;
    }
    result_.disclosures.push_back({block, block + 1, markdown_html::has_attribute(tag.attributes, "open"), true, parent});
    cell_disclosures_.push_back({block_->cell_disclosures.size(), html_table_->nested.size(), range});
    block_->cell_disclosures.push_back({id, block_->text.size()});
    set_source(range);
}

void MarkdownBuilder::begin_cell_disclosure_body(SourceRange range) {
    auto& state = cell_disclosures_.back();
    auto& disclosure = block_->cell_disclosures[state.slot];
    trim_html_cell(disclosure.summary);
    if (block_->text.size() == disclosure.summary) {
        put(platform::tr(L"详细信息"), state.opening);
    }
    disclosure.body = block_->text.size();
    state.stage = CellDisclosureStage::body;
    html_cell_boundary(disclosure.summary, range);
}

void MarkdownBuilder::finish_cell_disclosure(SourceRange range) {
    const auto state = cell_disclosures_.back();
    if (state.stage != CellDisclosureStage::body) begin_cell_disclosure_body({range.start, range.start});
    auto& disclosure = block_->cell_disclosures[state.slot];
    trim_html_cell(disclosure.body);
    disclosure.end = block_->text.size();
    cell_disclosures_.pop_back();
    html_cell_boundary(disclosure.summary, range);
}

void MarkdownBuilder::finish_cell_disclosures() {
    while (!cell_disclosures_.empty() && cell_disclosures_.back().table_depth == html_table_->nested.size()) {
        finish_cell_disclosure({cursor_, cursor_});
    }
}

} // namespace easymarkdown::document::markdown_build
