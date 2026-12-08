#include "reader/reader_layout.h"
#include "platform/document_fonts.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace easymarkdown::reader {
namespace {

using document::BlockKind;
using document::InlineStyle;
using document::MarkdownBlock;
using Microsoft::WRL::ComPtr;

constexpr std::size_t max_layout_units = 2048;
constexpr float page_margin_y = 28.0F;
constexpr float viewport_overscan = 170.0F;
constexpr float body_font_size = 16.0F;

float default_font_size(const MarkdownBlock& block) noexcept {
    switch (block.kind) {
    case BlockKind::heading: {
        constexpr float sizes[]{32.0F, 24.0F, 19.2F, 16.0F, 13.3F, 10.7F};
        return sizes[std::clamp(block.level, 1u, 6u) - 1];
    }
    case BlockKind::code: return 13.8F;
    case BlockKind::plain_text: return 14.4F;
    case BlockKind::table_row: return 14.7F;
    default: return body_font_size;
    }
}

DWRITE_FONT_WEIGHT font_weight(const MarkdownBlock& block, bool header) noexcept {
    if (block.kind == BlockKind::heading || header) {
        return DWRITE_FONT_WEIGHT_SEMI_BOLD;
    }
    return DWRITE_FONT_WEIGHT_NORMAL;
}

float bottom_spacing(BlockKind kind) noexcept {
    switch (kind) {
    case BlockKind::table_row: return 0;
    case BlockKind::code: return 13;
    case BlockKind::heading: return 10;
    default: return 12;
    }
}

float line_factor(BlockKind kind) noexcept {
    switch (kind) {
    case BlockKind::paragraph: return 1.68F;
    case BlockKind::code:
    case BlockKind::plain_text: return 1.57F;
    default: return 1.40F;
    }
}

float top_spacing(const FlowUnit& unit, const MarkdownBlock& block) noexcept {
    if (block.kind == BlockKind::table_row) {
        return unit.first && block.table_header ? 9.0F : 0.0F;
    }
    return unit.first && block.kind == BlockKind::heading ? 8.0F : 0.0F;
}

float left_inset(const MarkdownBlock& block) noexcept {
    return static_cast<float>(std::min(block.indent, 12u)) * 16.0F + (block.quoted ? 16.0F : 0.0F)
        + (block.marker.empty() ? 0.0F : 32.0F) + (block.disclosure == document::no_disclosure ? 0.0F : 20.0F);
}

float row_padding(BlockKind kind) noexcept {
    return kind == BlockKind::code || kind == BlockKind::table_row ? 9.0F : 0.0F;
}

std::size_t column_count(const MarkdownBlock& block) noexcept {
    return block.table_columns ? block.table_columns : block.cells.size();
}

std::size_t next_code_unit(std::wstring_view text, std::size_t start) noexcept {
    if (text.size() - start <= max_layout_units) return text.size();
    const auto last = text.substr(start, max_layout_units).rfind(L'\n');
    if (last != text.npos) return start + last + 1;
    const auto next = text.find(L'\n', start + max_layout_units);
    return next == text.npos ? text.size() : next + 1;
}

float text_length_lines(std::size_t length, unsigned newlines, float width, float size) noexcept {
    const float columns = std::max(1.0F, width / (size * 0.55F));
    return std::max(static_cast<float>(newlines) + 1.0F, std::ceil(static_cast<float>(length) / columns));
}

} // namespace

std::size_t ReaderLayout::next_fragment(std::wstring_view text, std::size_t start) noexcept {
    if (text.size() - start <= max_layout_units) {
        return text.size();
    }
    const auto sample = text.substr(start, max_layout_units);
    const auto end = start + sample.size();
    const auto line_break = sample.rfind(L'\n');
    if (line_break != std::wstring_view::npos && line_break >= max_layout_units / 2) {
        return start + line_break + 1;
    }
    const auto word_break = sample.find_last_of(L" \t");
    if (word_break != std::wstring_view::npos && word_break >= max_layout_units - 48) {
        return start + word_break + 1;
    }
    return IS_LOW_SURROGATE(text[end]) || (sample.back() == L'\r' && text[end] == L'\n') ? end - 1 : end;
}

void HeightIndex::reset(std::vector<float> heights) {
    heights_ = std::move(heights);
    partial_sums_.assign(heights_.size() + 1, 0);
    for (std::size_t index = 1; index < partial_sums_.size(); ++index) {
        partial_sums_[index] += heights_[index - 1];
        const auto successor = index + (index & (0 - index));
        if (successor < partial_sums_.size()) {
            partial_sums_[successor] += partial_sums_[index];
        }
    }
}

void HeightIndex::update(std::size_t index, float height) noexcept {
    const double change = static_cast<double>(height) - heights_[index];
    heights_[index] = height;
    for (++index; index < partial_sums_.size(); index += index & (0 - index)) {
        partial_sums_[index] += change;
    }
}

double HeightIndex::top(std::size_t index) const noexcept {
    double position = 0.0;
    for (; index > 0; index &= index - 1) {
        position += partial_sums_[index];
    }
    return position;
}

std::size_t HeightIndex::at(double offset) const noexcept {
    std::size_t index = 0;
    for (auto bit = std::bit_floor(heights_.size()); bit != 0; bit >>= 1) {
        const auto next = index + bit;
        if (next < partial_sums_.size() && partial_sums_[next] <= offset) {
            offset -= partial_sums_[next];
            index = next;
        }
    }
    return heights_.empty() ? 0 : std::min(index, heights_.size() - 1);
}

ReaderLayout::ReaderLayout(const document::MarkdownDocument& model) : model_(&model) {
    ComPtr<IUnknown> shared;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &shared))
        && SUCCEEDED(shared.As(&factory_))) {
        factory_->CreateTextFormat(platform::default_document_font_family, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 13.0F, L"", &ui_text_);
    }
    collect_units();
    reset_heights();
}

ReaderLayout::ReaderLayout(const document::MarkdownDocument& model, const ReaderLayout& settings)
    : model_(&model), factory_(settings.factory_), ui_text_(settings.ui_text_), nested_offsets_(settings.nested_offsets_), canvas_width_(settings.canvas_width_),
      content_left_(settings.content_left_), content_width_(settings.content_width_), maximum_width_(settings.maximum_width_),
      font_size_(settings.font_size_), font_family_(settings.font_family_), full_(settings.full_), image_feedback_(settings.image_feedback_) {
    collect_units();
    for (auto it = std::size_t{}; it < settings.flow_.size();) {
        const auto& previous = settings.flow_[it];
        it = settings.first_unit(previous.block + 1);
        if (previous.scroll_group == no_scroll_group || settings.scroll_groups_[previous.scroll_group].offset <= 0) continue;
        const auto source = settings.model_->blocks[previous.block].source.start;
        const auto found = std::ranges::lower_bound(model.blocks, source, {}, [](const auto& block) { return block.source.start; });
        if (found == model.blocks.end() || found->source.start != source) continue;
        const auto group = flow_[first_unit(static_cast<std::size_t>(found - model.blocks.begin()))].scroll_group;
        if (group != no_scroll_group) scroll_groups_[group].offset = settings.scroll_groups_[previous.scroll_group].offset;
    }
    for (const auto& [reference, size] : settings.image_sizes_) set_image_size(reference, size.intrinsic, size.viewport_dependent);
    reset_heights();
}

bool ReaderLayout::replace_document(document::MarkdownDocument& current, document::MarkdownDocument replacement) {
    if (!ready()) return false;
    ReaderLayout next(replacement, *this);
    // The replacement block storage, including the layout's borrowed image references, moves intact.
    current = std::move(replacement);
    next.model_ = &current;
    *this = std::move(next);
    return true;
}

float ReaderLayout::font_size(const MarkdownBlock& block) const noexcept {
    return default_font_size(block) * (font_size_ / body_font_size);
}

float ReaderLayout::line_height(const MarkdownBlock& block) const noexcept {
    return font_size(block) * line_factor(block.kind);
}

float ReaderLayout::table_column_width(const MarkdownBlock& block, float width, std::size_t columns) const noexcept {
    const float fitted = width / static_cast<float>(columns);
    return full_ ? std::max(fitted, 6.0F * font_size(block)) : fitted;
}

void ReaderLayout::collect_units() {
    block_start_.reserve(model_->blocks.size() + 1);
    std::map<std::uint32_t, std::size_t> table_groups;
    for (std::size_t index = 0; index < model_->blocks.size(); ++index) {
        const auto& block = model_->blocks[index];
        const std::wstring_view text = block.text;
        block_start_.push_back(flow_.size());
        auto group = no_scroll_group;
        if (block.kind == BlockKind::code) {
            group = scroll_groups_.size();
            scroll_groups_.emplace_back();
        } else if (block.kind == BlockKind::table_row) {
            if (block.table == document::no_table) {
                group = scroll_groups_.size();
                scroll_groups_.emplace_back();
            } else {
                const auto [entry, inserted] = table_groups.try_emplace(block.table, scroll_groups_.size());
                group = entry->second;
                if (inserted) scroll_groups_.emplace_back();
            }
        }
        std::size_t start = 0;
        do {
            auto end = block.kind == BlockKind::table_row ? text.size() : next_fragment(text, start);
            if (block.kind == BlockKind::code) end = next_code_unit(text, start);
            const auto part = text.substr(start, end - start);
            const auto count = static_cast<unsigned>(std::count(part.begin(), part.end(), L'\n'));
            flow_.push_back({index, start, end, count, start == 0, end == text.size(), group});
            start = end;
        } while (start < text.size());
        for (const auto& span : block.spans) {
            if (span.style == InlineStyle::image && !span.target.empty()) {
                image_units_.emplace(span.target, unit_for({index, span.start}));
            }
        }
    }
    block_start_.push_back(flow_.size());
}

double ReaderLayout::top(std::size_t unit) const noexcept {
    return page_margin_y + heights_.top(unit);
}

double ReaderLayout::total_height() const noexcept {
    return flow_.empty() ? 0.0 : top(flow_.size()) + page_margin_y;
}

std::size_t ReaderLayout::unit_at(double offset) const noexcept {
    return heights_.at(std::max(0.0, offset - page_margin_y));
}

std::size_t ReaderLayout::first_unit(std::size_t block) const noexcept {
    return block_start_[std::min(block, model_->blocks.size())];
}

std::size_t ReaderLayout::unit_for(document::TextPosition position) const noexcept {
    if (position.block >= model_->blocks.size()) {
        return flow_.empty() ? 0 : flow_.size() - 1;
    }
    const auto first = flow_.begin() + static_cast<std::ptrdiff_t>(block_start_[position.block]);
    // While collecting units, the following block has not been registered yet.
    const auto end = position.block + 1 == block_start_.size() ? flow_.size() : block_start_[position.block + 1];
    const auto last = flow_.begin() + static_cast<std::ptrdiff_t>(end);
    const auto found = std::upper_bound(first, last, position.offset,
        [](std::size_t offset, const FlowUnit& unit) { return offset < unit.start; });
    return static_cast<std::size_t>((found == first ? first : found - 1) - flow_.begin());
}

LayoutAnchor ReaderLayout::anchor_at(double offset) const noexcept {
    const auto unit = unit_at(offset);
    return {unit, static_cast<float>(offset - top(unit))};
}

double ReaderLayout::offset_of(LayoutAnchor anchor) const noexcept {
    return flow_.empty() ? 0.0 : top(anchor.unit) + std::min(anchor.offset, height(anchor.unit) - 1.0F);
}

void ReaderLayout::resize(float width) {
    if (std::abs(width - canvas_width_) < 0.5F) {
        return;
    }
    canvas_width_ = width;
    const float margin = std::clamp(width * 0.075F, 10.0F, 38.0F);
    const float available = width - 2.0F * margin;
    content_width_ = std::max(16.0F, maximum_width_ > 0.0F ? std::min(available, maximum_width_) : available);
    content_left_ = std::max(0.0F, (width - content_width_) / 2.0F);
    reset_heights();
}

bool ReaderLayout::set_formatting(float font_size, float maximum_width, const std::wstring& font_family) {
    font_size = std::clamp(font_size, 12.0F, 36.0F);
    const auto family = platform::document_font_available(font_family) ? std::wstring_view(font_family) : std::wstring_view{};
    if (font_size_ == font_size && maximum_width_ == maximum_width && font_family_ == family) return false;
    font_size_ = font_size;
    font_family_ = family;
    if (maximum_width_ == maximum_width || canvas_width_ == 0.0F) {
        maximum_width_ = maximum_width;
        reset_heights();
        return true;
    }
    maximum_width_ = maximum_width;
    const float width = canvas_width_;
    canvas_width_ = 0.0F;
    resize(width);
    return true;
}

void ReaderLayout::set_full(bool enabled) {
    if (full_ != enabled) {
        full_ = enabled;
        if (!full_) code_tokens_.clear();
        reset_heights();
    }
}

void ReaderLayout::set_image_feedback(bool enabled) {
    if (image_feedback_ == enabled) return;
    image_feedback_ = enabled;
    reset_heights();
}

void ReaderLayout::discard_effects() noexcept {
    for (auto& entry : cache_) {
        for (auto& run : entry.second.runs) {
            if (run.text && !run.colors.empty()) {
                run.text->SetDrawingEffect(nullptr, {0, static_cast<UINT32>(run.end - run.start)});
                run.brush_generation = 0;
            }
        }
    }
}

void ReaderLayout::discard_viewport() noexcept {
    cache_.clear();
    code_tokens_.clear();
}

void ReaderLayout::clear_images() {
    if (!image_sizes_.empty()) {
        image_sizes_.clear();
        reset_heights();
    }
}

void ReaderLayout::set_image_size(std::wstring_view reference, D2D1_SIZE_F size, bool viewport_dependent) {
    const auto [begin, end] = image_units_.equal_range(reference);
    if (begin == end) return;
    const auto [saved, inserted] = image_sizes_.try_emplace(begin->first, ImageSize{size, viewport_dependent});
    if (!inserted && saved->second.intrinsic.width == size.width && saved->second.intrinsic.height == size.height &&
        saved->second.viewport_dependent == viewport_dependent) return;
    saved->second = {size, viewport_dependent};
    for (auto unit = begin; unit != end; ++unit) {
        cache_.erase(unit->second);
    }
}

void ReaderLayout::reset_heights() {
    cache_.clear();
    for (auto& group : scroll_groups_) group.range = 0.0F;
    std::vector<float> estimates;
    estimates.reserve(flow_.size());
    for (const auto& unit : flow_) {
        estimates.push_back(estimate_height(unit));
    }
    heights_.reset(std::move(estimates));
}

float ReaderLayout::estimate_height(const FlowUnit& unit) const {
    const auto& block = model_->blocks[unit.block];
    if (block.kind == BlockKind::separator) {
        return 24.0F;
    }
    const float padding = row_padding(block.kind);
    const auto width = std::max(16.0F, content_width_ - left_inset(block) - padding * 2.0F);
    auto lines = text_length_lines(unit.end - unit.start, unit.newlines, width, font_size(block));
    if (full_ && block.kind == BlockKind::code) lines = std::max(1.0F, static_cast<float>(unit.newlines) +
        (unit.end == unit.start || block.text[unit.end - 1] != L'\n' ? 1.0F : 0.0F));
    if (block.kind == BlockKind::table_row && !block.cells.empty()) {
        const auto column_width = std::max(1.0F, table_column_width(block, width, column_count(block)));
        lines = 1.0F;
        for (const auto& cell : block.cells) {
            if (cell.continued) continue;
            const auto text = std::wstring_view(block.text).substr(cell.start, cell.length);
            const auto breaks = static_cast<unsigned>(std::ranges::count(text, L'\n'));
            lines = std::max(lines, text_length_lines(text.size(), breaks, column_width * cell.column_span, font_size(block)));
        }
    }
    const float gap = unit.last ? bottom_spacing(block.kind) : 0.0F;
    return top_spacing(unit, block) + lines * font_size(block) * line_factor(block.kind) + 2.0F * padding + gap;
}

double ReaderLayout::prepare(double scroll, float viewport_height) {
    if (flow_.empty()) {
        return 0.0;
    }
    const auto anchor = anchor_at(scroll);
    const auto first = unit_at(std::max(0.0, scroll - viewport_overscan));
    for (auto unit = first; unit <= anchor.unit; ++unit) {
        static_cast<void>(measure(unit));
    }
    const auto reanchored = std::max(0.0, offset_of(anchor));
    const auto through = reanchored + viewport_height + viewport_overscan;
    auto last = anchor.unit + 1;
    for (; last < flow_.size() && top(last) < through; ++last) {
        static_cast<void>(measure(last));
    }
    cache_.erase(cache_.begin(), cache_.lower_bound(first));
    cache_.erase(cache_.lower_bound(last), cache_.end());
    return std::min(reanchored, std::max(0.0, total_height() - viewport_height));
}

const UnitLayout& ReaderLayout::measure(std::size_t unit) {
    if (const auto item = cache_.find(unit); item != cache_.end()) {
        return item->second;
    }
    auto layout = make_layout(unit);
    const auto group = flow_[unit].scroll_group;
    if (full_ && group != no_scroll_group) {
        const float right = layout.x + layout.width;
        auto& range = scroll_groups_[group].range;
        if (model_->blocks[flow_[unit].block].kind == BlockKind::code) {
            const float padding = row_padding(BlockKind::code);
            for (const auto& run : layout.runs) range = std::max(range, run.x + run.width + padding - right);
        }
        for (const auto& cell : layout.table_cells) {
            if (!cell.nested) range = std::max(range, cell.right - right);
        }
    }
    heights_.update(unit, layout.height);
    return cache_.emplace(unit, std::move(layout)).first->second;
}

float ReaderLayout::horizontal_range(std::size_t unit, std::uint32_t table) const noexcept {
    if (!full_ || unit >= flow_.size()) return 0.0F;
    if (table != document::no_table) {
        const auto* layout = cached(unit);
        return layout && table < layout->nested_viewports.size() ? layout->nested_viewports[table].range : 0.0F;
    }
    const auto group = flow_[unit].scroll_group;
    return group == no_scroll_group ? 0.0F : scroll_groups_[group].range;
}

float ReaderLayout::horizontal_offset(std::size_t unit, std::uint32_t table) const noexcept {
    const auto range = horizontal_range(unit, table);
    if (range <= 0.0F) return 0.0F;
    if (table == document::no_table) return std::min(range, scroll_groups_[flow_[unit].scroll_group].offset);
    const auto found = nested_offsets_.find({model_->blocks[flow_[unit].block].source.start, table});
    return found == nested_offsets_.end() ? 0.0F : std::min(range, found->second);
}

bool ReaderLayout::set_horizontal_offset(std::size_t unit, float offset, std::uint32_t table) {
    const auto range = horizontal_range(unit, table);
    if (range <= 0.0F) return false;
    const auto next = std::clamp(offset, 0.0F, range);
    if (horizontal_offset(unit, table) == next) return false;
    if (table == document::no_table) scroll_groups_[flow_[unit].scroll_group].offset = next;
    else nested_offsets_.insert_or_assign({model_->blocks[flow_[unit].block].source.start, table}, next);
    return true;
}

HorizontalGeometry ReaderLayout::horizontal_geometry(std::size_t unit, const UnitLayout& area, std::uint32_t table) const noexcept {
    if (table == document::no_table || table >= area.nested_viewports.size()) {
        return {area.x, area.x + area.width, horizontal_offset(unit)};
    }
    const auto& viewport = area.nested_viewports[table];
    const auto parent = horizontal_geometry(unit, area, viewport.parent);
    return {std::max(parent.left, viewport.bounds.left - parent.offset), std::min(parent.right, viewport.bounds.right - parent.offset),
        parent.offset + horizontal_offset(unit, table)};
}

const UnitLayout* ReaderLayout::cached(std::size_t unit) const noexcept {
    const auto found = cache_.find(unit);
    return found == cache_.end() ? nullptr : &found->second;
}

UnitLayout ReaderLayout::make_layout(std::size_t index) {
    const auto& unit = flow_[index];
    const auto& block = model_->blocks[unit.block];
    const float inset = std::min(left_inset(block), content_width_ * 0.45F);
    UnitLayout result;
    result.x = content_left_ + inset;
    result.width = std::max(8.0F, content_width_ - inset);
    if (block.kind == BlockKind::separator) {
        result.height = result.body_height = 24.0F;
        return result;
    }
    const float padding = row_padding(block.kind);
    float extra = top_spacing(unit, block);
    if (full_ && block.kind == BlockKind::code && unit.first) {
        const float button_width = std::min(result.width, 54.0F);
        const float button_x = result.x + result.width - button_width - 6.0F;
        result.copy_button = D2D1::RectF(button_x, 5.0F, button_x + button_width, 29.0F);
        extra += 29.0F;
    }
    if (block.kind == BlockKind::table_row && !block.cells.empty()) {
        layout_table(result, unit, extra + padding, padding);
    } else if (block.kind == BlockKind::code) {
        layout_code(result, unit, extra + padding, padding);
    } else {
        const auto origin = D2D1::Point2F(result.x + padding, extra + padding);
        result.runs.push_back(make_run(block, unit.start, unit.end, DWRITE_TEXT_ALIGNMENT_LEADING,
            origin, std::max(1.0F, result.width - padding * 2.0F), result.images));
    }
    float content_height = line_height(block);
    for (const auto& run : result.runs) {
        if (block.kind == BlockKind::table_row && !run.text) continue;
        content_height = std::max(content_height, run.y - extra - padding + run.height);
    }
    result.body_height = extra + content_height + 2.0F * padding;
    for (const auto& cell : result.table_cells) {
        if (cell.nested) result.body_height = std::max(result.body_height, cell.bottom + padding);
    }
    for (auto& cell : result.table_cells) {
        if (!cell.nested) cell.bottom = result.body_height;
    }
    if (full_ && block.kind == BlockKind::code) {
        color_code(result, unit);
    }
    result.height = result.body_height + (unit.last ? bottom_spacing(block.kind) : 0.0F);
    return result;
}

void ReaderLayout::layout_code(UnitLayout& result, const FlowUnit& unit, float top, float padding) const {
    const auto& block = model_->blocks[unit.block];
    const auto text = std::wstring_view(block.text).substr(unit.start, unit.end - unit.start);
    auto origin = D2D1::Point2F(result.x + padding, top);
    const auto width = std::max(1.0F, result.width - 2.0F * padding);
    std::size_t start{};
    do {
        const auto end = next_fragment(text, start);
        auto run = make_run(block, unit.start + start, unit.start + end, DWRITE_TEXT_ALIGNMENT_LEADING,
            origin, width, result.images);
        if (full_) origin.x += run.width;
        else origin.y += run.height;
        result.runs.push_back(std::move(run));
        start = end;
    } while (start < text.size());
}

TextRunLayout ReaderLayout::make_run(const MarkdownBlock& block, std::size_t start, std::size_t end,
    DWRITE_TEXT_ALIGNMENT alignment, D2D1_POINT_2F origin, float width, std::vector<ImagePlacement>& images, bool header,
    std::uint32_t table) const {
    TextRunLayout run{{}, start, end, origin.x, origin.y, width, line_height(block), {}, 0, {}, table};
    if (!factory_ || end > block.text.size() || end < start) {
        return run;
    }
    if (start == end && block.kind == BlockKind::table_row) return run;
    constexpr float maximum_layout_height = 1048576.0F;
    const bool no_wrap = full_ && block.kind == BlockKind::code;
    const float layout_width = no_wrap ? maximum_layout_height : width;
    const auto length = static_cast<UINT32>(end - start);
    if (FAILED(factory_->CreateTextLayout(block.text.data() + start, length, ui_text_.Get(), layout_width,
            maximum_layout_height, &run.text))) {
        return run;
    }
    run.text->SetTextAlignment(alignment);
    run.text->SetWordWrapping(no_wrap ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
    const DWRITE_TEXT_RANGE full{0, length};
    run.text->SetFontSize(font_size(block), full);
    run.text->SetFontWeight(font_weight(block, header), full);
    run.text->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, run.height, run.height * 0.77F);
    if (block.kind == BlockKind::code) {
        run.text->SetFontFamilyName(L"Consolas", full);
    } else if (!font_family_.empty()) {
        run.text->SetFontFamilyName(font_family_.c_str(), full);
    }
    for (const auto& span : block.spans) {
        const auto first = std::max(span.start, start);
        const auto last = std::min(span.start + span.length, end);
        if (first >= last) {
            continue;
        }
        const DWRITE_TEXT_RANGE range{static_cast<UINT32>(first - start), static_cast<UINT32>(last - first)};
        switch (span.style) {
        case InlineStyle::strong: run.text->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range); break;
        case InlineStyle::emphasis: run.text->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range); break;
        case InlineStyle::code: run.text->SetFontFamilyName(L"Consolas", range); break;
        case InlineStyle::strikethrough: run.text->SetStrikethrough(TRUE, range); break;
        case InlineStyle::small_text: run.text->SetFontSize(font_size(block) * 0.833F, range); break;
        case InlineStyle::highlight: run.highlights.push_back(range); break;
        case InlineStyle::superscript:
        case InlineStyle::subscript: {
            ComPtr<IDWriteTypography> typography;
            const auto feature = span.style == InlineStyle::superscript ? DWRITE_FONT_FEATURE_TAG_SUPERSCRIPT : DWRITE_FONT_FEATURE_TAG_SUBSCRIPT;
            if (SUCCEEDED(factory_->CreateTypography(&typography)) && SUCCEEDED(typography->AddFontFeature({feature, 1}))) {
                run.text->SetTypography(typography.Get(), range);
            }
            break;
        }
        case InlineStyle::link: run.colors.push_back({range, 0}); [[fallthrough]];
        case InlineStyle::underline: run.text->SetUnderline(TRUE, range); break;
        default: break;
        }
    }
    if (full_) place_images(run, block, images);
    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(run.text->GetMetrics(&metrics))) {
        if (no_wrap) run.width = std::max(1.0F, metrics.widthIncludingTrailingWhitespace);
        const auto visible_height = metrics.height;
        run.height = std::max(run.height, end > start && block.text[end - 1] == L'\n'
            ? visible_height - run.height : visible_height);
    }
    return run;
}

const std::vector<document::CodeToken>& ReaderLayout::code_tokens(std::size_t block_index) {
    if (const auto existing = code_tokens_.find(block_index); existing != code_tokens_.end()) {
        return existing->second;
    }
    constexpr std::size_t max_cached_blocks = 4;
    if (code_tokens_.size() >= max_cached_blocks) {
        code_tokens_.erase(code_tokens_.begin());
    }
    const auto& block = model_->blocks[block_index];
    auto tokens = document::highlight_code(block.text, document::language_for_fence(block.info));
    return code_tokens_.emplace(block_index, std::move(tokens)).first->second;
}

void ReaderLayout::color_code(UnitLayout& result, const FlowUnit& flow) {
    const auto& tokens = code_tokens(flow.block);
    auto token = tokens.begin();
    for (auto& run : result.runs) {
        while (token != tokens.end() && token->start + token->length <= run.start) ++token;
        for (auto part = token; part != tokens.end() && part->start < run.end; ++part) {
            const auto first = std::max(part->start, run.start);
            const auto last = std::min(part->start + part->length, run.end);
            if (first >= last) continue;
            const DWRITE_TEXT_RANGE range{static_cast<UINT32>(first - run.start), static_cast<UINT32>(last - first)};
            run.colors.push_back({range, static_cast<std::size_t>(part->style)});
        }
    }
}

} // namespace easymarkdown::reader
