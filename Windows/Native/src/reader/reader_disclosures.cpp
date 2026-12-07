#include "reader/markdown_reader_impl.h"
#include "platform/localization.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::reader {

document::MarkdownDocument MarkdownReader::Impl::prepare_disclosures(document::MarkdownDocument source) {
    if (source.disclosures.empty()) return source;
    expanded_disclosures_.reserve(source.disclosures.size());
    for (const auto& disclosure : source.disclosures) expanded_disclosures_.push_back(disclosure.open);
    disclosure_model_.emplace(std::move(source));
    return visible_disclosures(expanded_disclosures_);
}

document::MarkdownDocument MarkdownReader::Impl::visible_disclosures(const std::vector<bool>& expanded) const {
    return disclosure_model_->with_visible_disclosures(expanded, platform::tr(L"详细信息"));
}

bool MarkdownReader::Impl::apply_disclosures(std::vector<bool> expanded) {
    wake_preview();
    auto visible = visible_disclosures(expanded);
    const auto old = position();
    const auto map = [&](document::TextPosition point) {
        const auto& previous = model.blocks[point.block];
        const auto found = std::ranges::lower_bound(visible.blocks, previous.source.start, {},
            [](const auto& block) { return block.source.start; });
        if (found != visible.blocks.end() && found->source.start == previous.source.start &&
            (previous.cell_disclosures.empty() || previous.text == found->text)) {
            return document::TextPosition{static_cast<std::size_t>(found - visible.blocks.begin()), point.offset};
        }
        return visible.display_position(model.source_offset(point));
    };
    const auto top = map({old.top_block, old.top_text_offset});
    const ViewPosition restored{map(old.anchor), map(old.caret), top.block, old.top_offset, top.offset};
    if (!layout_.replace_document(model, std::move(visible))) return false;
    responsive_images_.clear();
    invalidate_snapshot();
    horizontal_target_ = preferred_horizontal_target_ = {};
    horizontal_group_ = no_scroll_group;

    expanded_disclosures_ = std::move(expanded);
    anchor_ = bounded(restored.anchor);
    caret_ = bounded(restored.caret);
    press_ = {};
    hovered_action_.reset();
    focused_action_.reset();
    copied_block_ = copied_inline_ = no_current_match;
    last_active_block_ = no_current_match;
    matches_.clear();
    current_match_ = no_current_match;
    invalidate_image_visibility();
    restore_position(restored);
    if (automation_) automation_->text_changed();
    selection_changed();
    PostMessageW(parent_, reader_structure_changed, 0, reinterpret_cast<LPARAM>(window));
    InvalidateRect(window, nullptr, FALSE);
    return true;
}

void MarkdownReader::Impl::toggle_disclosure(std::uint32_t id, document::TextPosition summary) {
    if (id >= expanded_disclosures_.size()) return;
    static_cast<void>(set_disclosure(id, summary, !expanded_disclosures_[id]));
}

bool MarkdownReader::Impl::set_disclosure(std::uint32_t id, document::TextPosition summary, bool open) {
    if (id >= expanded_disclosures_.size()) return false;
    if (expanded_disclosures_[id] == open) return true;
    auto expanded = expanded_disclosures_;
    expanded[id] = open;
    if (!apply_disclosures(std::move(expanded))) return false;
    focused_action_ = Action{summary, ActionKind::disclosure, id};
    if (automation_) automation_->disclosure_changed(id, open);
    return true;
}

void MarkdownReader::Impl::reveal_disclosure_anchor(std::wstring_view fragment) {
    if (!disclosure_model_) return;
    auto expanded = expanded_disclosures_;
    for (const auto id : disclosure_model_->disclosures_at_anchor(fragment)) expanded[id] = true;
    if (expanded != expanded_disclosures_) static_cast<void>(apply_disclosures(std::move(expanded)));
}

std::optional<MarkdownReader::Impl::Action> MarkdownReader::Impl::disclosure_at(document::TextPosition position) const noexcept {
    if (position.block >= model.blocks.size()) return std::nullopt;
    const auto& block = model.blocks[position.block];
    if (block.disclosure != document::no_disclosure) return Action{{position.block, 0}, ActionKind::disclosure, block.disclosure};
    const auto found = std::ranges::upper_bound(block.cell_disclosures, position.offset, {}, &document::CellDisclosure::summary);
    if (found == block.cell_disclosures.begin()) return std::nullopt;
    const auto& item = *std::prev(found);
    if (position.offset > item.body) return std::nullopt;
    return Action{{position.block, item.summary}, ActionKind::disclosure, item.id};
}

} // namespace easymarkdown::reader
