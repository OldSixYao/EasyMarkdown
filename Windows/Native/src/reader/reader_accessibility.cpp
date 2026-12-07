#include "reader/markdown_reader_impl.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::reader {

void MarkdownReader::Impl::initialize_automation() {
    ReaderAutomationCallbacks callbacks;
    callbacks.model = [this]() -> const document::MarkdownDocument& { return model; };
    callbacks.selection = [this] { return document::TextRange{std::min(anchor_, caret_), std::max(anchor_, caret_)}; };
    callbacks.visible_ranges = [this] { return visible_text(); };
    callbacks.hit_test = [this](POINT point) {
        if (dormant_position_) return document::TextPosition{dormant_position_->top_block, dormant_position_->top_text_offset};
        ScreenToClient(window, &point);
        return hit_test(D2D1::Point2F(static_cast<float>(point.x) / scale_, static_cast<float>(point.y) / scale_)).position;
    };
    callbacks.bounds = [this](document::TextRange range) { return automation_bounds(range); };
    callbacks.select = [this](document::TextRange range) {
        interact_with_preview();
        const bool focused = focused_action_.has_value();
        focused_action_.reset();
        anchor_ = bounded(range.start);
        caret_ = bounded(range.end);
        InvalidateRect(window, nullptr, FALSE);
        selection_changed();
        if (focused && automation_) automation_->focus_changed();
    };
    callbacks.scroll_to = [this](document::TextPosition position, bool align_top) {
        interact_with_preview();
        if (layout_.size() == 0) return;
        position = bounded(position);
        const auto unit = layout_.unit_for(position);
        reveal_horizontal(position);
        const auto point = caret_xy(position);
        change_scroll(layout_.top(unit) + point.y - (align_top ? 4.0F : std::max(0.0F, height_ - 30.0F)));
    };
    callbacks.disclosure_expanded = [this](std::uint32_t id) -> std::optional<bool> {
        if (id >= expanded_disclosures_.size()) return std::nullopt;
        return expanded_disclosures_[id];
    };
    callbacks.expand_disclosure = [this](std::uint32_t id, document::TextPosition summary, bool expanded) {
        return set_disclosure(id, summary, expanded);
    };
    callbacks.disclosure_at = [this](POINT point) {
        if (dormant_position_) return document::no_disclosure;
        ScreenToClient(window, &point);
        return hit_test({static_cast<float>(point.x) / scale_, static_cast<float>(point.y) / scale_}).disclosure;
    };
    callbacks.focused_disclosure = [this] {
        return GetFocus() == window && focused_action_ && focused_action_->kind == ActionKind::disclosure
            ? static_cast<std::uint32_t>(focused_action_->span) : document::no_disclosure;
    };
    callbacks.focus_disclosure = [this](std::uint32_t id, document::TextPosition summary) {
        SetFocus(window);
        focused_action_ = Action{summary, ActionKind::disclosure, id};
        reveal(summary);
        InvalidateRect(window, nullptr, FALSE);
        if (automation_) automation_->focus_changed();
    };
    automation_ = std::make_unique<ReaderAutomation>(window, std::move(callbacks));
}

void MarkdownReader::Impl::selection_changed() noexcept {
    if (automation_) automation_->selection_changed();
    if (!selection_notification_pending_) {
        selection_notification_pending_ = SetTimer(window, selection_timer_, 36, nullptr) != 0;
        if (!selection_notification_pending_) {
            PostMessageW(parent_, selection_changed_message, 0, reinterpret_cast<LPARAM>(window));
        }
    }
}

std::vector<document::TextRange> MarkdownReader::Impl::visible_text() {
    std::vector<document::TextRange> ranges;
    if (dormant_position_ || layout_.size() == 0 || height_ <= 0) return ranges;
    const auto finish = scroll_ + height_;
    const auto add = [&](document::TextRange range) {
        if (!ranges.empty()) {
            auto& previous = ranges.back();
            const bool next_block = previous.end.block + 1 == range.start.block && range.start.offset == 0 &&
                previous.end.offset == model.blocks[previous.end.block].text.size();
            if (previous.end == range.start || next_block) {
                previous.end = range.end;
                return;
            }
        }
        if (range.start < range.end) ranges.push_back(range);
    };
    for (auto unit = layout_.unit_at(scroll_); unit < layout_.size() && layout_.top(unit) < finish; ++unit) {
        const auto& area = layout_.measure(unit);
        const auto block = layout_.flow(unit).block;
        const auto top = static_cast<float>(layout_.top(unit) - scroll_);
        for (const auto& run : area.runs) {
            if (!run.text || top + run.y >= height_ || top + run.y + run.height <= 0) continue;
            const auto view = layout_.horizontal_geometry(unit, area, run.table);
            const auto x = run.x - view.offset;
            const auto left = std::max(0.0F, std::max(x, view.left));
            const auto right = std::min(width_, std::min(x + run.width, view.right));
            if (left >= right) continue;
            if (left <= x && right >= x + run.width && top + run.y >= 0 && top + run.y + run.height <= height_) {
                add({{block, run.start}, {block, run.end}});
                continue;
            }
            UINT32 count{};
            run.text->HitTestTextRange(0, static_cast<UINT32>(run.end - run.start), x, top + run.y, nullptr, 0, &count);
            if (count == 0) continue;
            std::vector<DWRITE_HIT_TEST_METRICS> parts(count);
            if (FAILED(run.text->HitTestTextRange(0, static_cast<UINT32>(run.end - run.start), x, top + run.y, parts.data(), count, &count))) continue;
            for (const auto& part : parts) {
                if (part.top >= height_ || part.top + part.height <= 0 || part.left >= right || part.left + part.width < left) continue;
                auto start = part.textPosition;
                auto end = start + part.length;
                if (part.left < left || part.left + part.width > right) {
                    const auto trim = [&](float screen_x) {
                        DWRITE_HIT_TEST_METRICS character{};
                        BOOL trailing{}, exact{};
                        const auto y = part.top + part.height * 0.5F - top - run.y;
                        const auto ok = SUCCEEDED(run.text->HitTestPoint(screen_x - x, y, &trailing, &exact, &character));
                        return ok ? std::pair{character.textPosition, character.textPosition + character.length} : std::pair{start, end};
                    };
                    const auto a = trim(std::max(left, part.left) + 0.01F);
                    const auto b = trim(std::min(right, part.left + part.width) - 0.01F);
                    start = std::max(start, std::min(a.first, b.first));
                    end = std::min(end, std::max(a.second, b.second));
                }
                add({{block, run.start + start}, {block, run.start + end}});
            }
        }
    }
    return ranges;
}

std::vector<AutomationRectangle> MarkdownReader::Impl::automation_bounds(document::TextRange range) {
    std::vector<AutomationRectangle> result;
    if (dormant_position_ || layout_.size() == 0) return result;
    POINT origin{};
    ClientToScreen(window, &origin);
    range.start = bounded(range.start);
    range.end = bounded(range.end);
    if (range.end < range.start) std::swap(range.start, range.end);
    const auto first = std::max(layout_.unit_for(range.start), layout_.unit_at(scroll_));
    const auto last = std::min(layout_.unit_for(range.end), layout_.unit_at(scroll_ + height_));
    const auto append = [&](float left, float top, float width, float height, float clip_left, float clip_right) {
        const auto visible_left = std::max(clip_left, left);
        const auto visible_right = std::min(clip_right, left + width);
        const auto visible_top = std::max(0.0F, top);
        const auto visible_bottom = std::min(height_, top + height);
        if (visible_right > visible_left && visible_bottom > visible_top) {
            result.push_back({origin.x + static_cast<double>(visible_left * scale_),
                origin.y + static_cast<double>(visible_top * scale_), (visible_right - visible_left) * scale_,
                (visible_bottom - visible_top) * scale_});
        }
    };
    for (auto unit = first; unit <= last; ++unit) {
        const auto block = layout_.flow(unit).block;
        const auto top = static_cast<float>(layout_.top(unit) - scroll_);
        const auto& area = layout_.measure(unit);
        if (range.start == range.end) {
            std::uint32_t table{};
            const auto point = caret_xy(range.start, &table);
            const auto view = layout_.horizontal_geometry(unit, area, table);
            append(point.x, top + point.y, 1.0F, 20.0F, view.left, view.right);
            continue;
        }
        for (const auto& run : area.runs) {
            if (!run.text) continue;
            const auto start = std::max(run.start, range.start.block == block ? range.start.offset : 0);
            const auto end = std::min(run.end, range.end.block == block ? range.end.offset : run.end);
            if (end <= start) continue;
            const auto view = layout_.horizontal_geometry(unit, area, run.table);
            if (run.x + run.width - view.offset <= view.left || run.x - view.offset >= view.right) continue;
            const auto length = static_cast<UINT32>(end - start);
            const auto offset = static_cast<UINT32>(start - run.start);
            UINT32 count{};
            run.text->HitTestTextRange(offset, length, run.x - view.offset, top + run.y, nullptr, 0, &count);
            std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
            if (SUCCEEDED(run.text->HitTestTextRange(offset, length, run.x - view.offset, top + run.y, metrics.data(), count, &count))) {
                for (const auto& part : metrics) append(part.left, part.top, part.width, part.height, view.left, view.right);
            }
        }
    }
    return result;
}

} // namespace easymarkdown::reader
