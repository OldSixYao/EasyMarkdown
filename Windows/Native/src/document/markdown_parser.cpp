#include "document/markdown_builder.h"
#include "document/markdown_text.h"

#include <windows.h>

#include <algorithm>
#include <utility>

extern "C" int easymarkdown_md_parse(const MD_CHAR*, MD_SIZE, const MD_PARSER*, void*, MD_OFFSET (*)(MD_OFFSET, void*));

namespace easymarkdown::document::markdown_build {
namespace {

constexpr std::size_t lightweight_node_limit = 6'000;
constexpr std::size_t lightweight_nesting_limit = 32;

TableAlignment cell_alignment(MD_ALIGN align) noexcept {
    switch (align) {
    case MD_ALIGN_CENTER: return TableAlignment::centered;
    case MD_ALIGN_RIGHT: return TableAlignment::trailing;
    default: return TableAlignment::leading;
    }
}

InlineStyle markdown_style(MD_SPANTYPE type) noexcept {
    switch (type) {
    case MD_SPAN_EM: return InlineStyle::emphasis;
    case MD_SPAN_STRONG: return InlineStyle::strong;
    case MD_SPAN_CODE: return InlineStyle::code;
    case MD_SPAN_DEL: return InlineStyle::strikethrough;
    case MD_SPAN_A: return InlineStyle::link;
    case MD_SPAN_IMG: return InlineStyle::image;
    case MD_SPAN_U: return InlineStyle::underline;
    default: return InlineStyle::none;
    }
}

std::wstring target(MD_SPANTYPE type, const void* detail) {
    if (type == MD_SPAN_A) {
        return markdown_text::decode_attribute(static_cast<const MD_SPAN_A_DETAIL*>(detail)->href);
    }
    if (type == MD_SPAN_IMG) {
        return markdown_text::decode_attribute(static_cast<const MD_SPAN_IMG_DETAIL*>(detail)->src);
    }
    return {};
}

bool text_is_break(MD_TEXTTYPE type) noexcept {
    return type == MD_TEXT_BR || type == MD_TEXT_SOFTBR;
}

} // namespace

std::optional<MarkdownDocument> MarkdownBuilder::parse(std::span<const SourceRange> tables) {
    const MD_PARSER parser{
        0, MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS | MD_FLAG_PERMISSIVEAUTOLINKS
            | MD_FLAG_COLLAPSEWHITESPACE,
        [](MD_BLOCKTYPE type, void* detail, void* state) {
            return invoke(state, [&](MarkdownBuilder& self) { return self.enter_block(type, detail); });
        },
        [](MD_BLOCKTYPE type, void*, void* state) {
            return invoke(state, [&](MarkdownBuilder& self) { return self.leave_block(type); });
        },
        [](MD_SPANTYPE type, void* detail, void* state) {
            return invoke(state, [&](MarkdownBuilder& self) { return self.enter_span(type, detail); });
        },
        [](MD_SPANTYPE, void*, void* state) {
            return invoke(state, [](MarkdownBuilder& self) { return self.leave_span(); });
        },
        [](MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* state) {
            return invoke(state, [&](MarkdownBuilder& self) { return self.text(type, {text, size}); });
        },
        nullptr, nullptr,
    };
    const auto input = source_.view();
    continued_tables_ = tables;
    const auto end_of_table = [](MD_OFFSET start, void* state) noexcept -> MD_OFFSET {
        return static_cast<MarkdownBuilder*>(state)->table_continuation_end(start);
    };
    if (easymarkdown_md_parse(input.empty() ? "" : input.data(), static_cast<MD_SIZE>(input.size()), &parser, this,
            tables.empty() ? nullptr : +end_of_table) != 0) {
        return std::nullopt;
    }
    for (const auto& disclosure : disclosures_) result_.disclosures[disclosure.index].end = result_.blocks.size();
    return std::move(result_);
}

MD_OFFSET MarkdownBuilder::table_continuation_end(MD_OFFSET line_start) const noexcept {
    const auto table = std::ranges::lower_bound(continued_tables_, line_start, {}, &SourceRange::start);
    return table != continued_tables_.end() && table->start == line_start ? static_cast<MD_OFFSET>(table->end) : 0;
}

bool MarkdownBuilder::count_node() noexcept {
    ++node_count_;
    if (node_count_ > lightweight_node_limit || lists_.size() + quote_depth_ > lightweight_nesting_limit) {
        result_.fits_lightweight = false;
    }
    return result_.fits_lightweight || result_.mode == MarkdownMode::full;
}

bool MarkdownBuilder::enter_block(MD_BLOCKTYPE type, const void* detail) {
    if (type != MD_BLOCK_DOC && !count_node()) {
        return false;
    }
    switch (type) {
    case MD_BLOCK_QUOTE:
        finish_implicit();
        ++quote_depth_;
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        finish_implicit();
        preserve_parent_marker();
        if (type == MD_BLOCK_OL) {
            const auto& style = *static_cast<const MD_BLOCK_OL_DETAIL*>(detail);
            lists_.push_back({style.start, static_cast<wchar_t>(style.mark_delimiter), true, true, {}});
        } else {
            lists_.emplace_back();
        }
        break;
    case MD_BLOCK_LI: start_item(*static_cast<const MD_BLOCK_LI_DETAIL*>(detail)); break;
    case MD_BLOCK_HR: add_separator(); break;
    case MD_BLOCK_H:
        begin(BlockKind::heading);
        block_->level = static_cast<const MD_BLOCK_H_DETAIL*>(detail)->level;
        break;
    case MD_BLOCK_CODE: start_code(*static_cast<const MD_BLOCK_CODE_DETAIL*>(detail)); break;
    case MD_BLOCK_HTML:
        begin(BlockKind::paragraph);
        raw_block_ = true;
        result_.has_raw_html = true;
        break;
    case MD_BLOCK_P: begin(BlockKind::paragraph); break;
    case MD_BLOCK_TABLE: current_table_ = next_table_++; break;
    case MD_BLOCK_THEAD: table_header_ = true; break;
    case MD_BLOCK_TBODY: table_header_ = false; break;
    case MD_BLOCK_TR:
        begin(BlockKind::table_row);
        block_->table_header = table_header_;
        block_->table = current_table_;
        break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: begin_cell(static_cast<const MD_BLOCK_TD_DETAIL*>(detail)->align); break;
    default: break;
    }
    if (lists_.size() + quote_depth_ > lightweight_nesting_limit) {
        result_.fits_lightweight = false;
    }
    return result_.fits_lightweight || result_.mode == MarkdownMode::full;
}

bool MarkdownBuilder::leave_block(MD_BLOCKTYPE type) {
    switch (type) {
    case MD_BLOCK_DOC: finish(); break;
    case MD_BLOCK_LI:
        finish_implicit();
        if (!lists_.empty() && !lists_.back().used) {
            begin(BlockKind::paragraph);
            finish();
        }
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        finish_implicit();
        lists_.pop_back();
        break;
    case MD_BLOCK_QUOTE:
        finish_implicit();
        --quote_depth_;
        break;
    case MD_BLOCK_H:
    case MD_BLOCK_CODE:
    case MD_BLOCK_P:
    case MD_BLOCK_TR: finish(); break;
    case MD_BLOCK_HTML: finish_html_fragment(); break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: end_cell(); break;
    case MD_BLOCK_THEAD: cursor_ = source_.line(cursor_).next; break;
    case MD_BLOCK_TABLE: current_table_ = no_table; break;
    default: break;
    }
    return true;
}

bool MarkdownBuilder::enter_span(MD_SPANTYPE type, const void* detail) {
    if (!count_node()) {
        return false;
    }
    ensure_paragraph();
    auto style = markdown_style(type);
    if (style == InlineStyle::image && std::ranges::any_of(spans_, [](const OpenSpan& span) {
            return span.style == InlineStyle::image;
        })) {
        style = InlineStyle::none;
    }
    spans_.push_back({block_->text.size(), style, style == InlineStyle::none ? std::wstring{} : target(type, detail)});
    return true;
}

bool MarkdownBuilder::leave_span() {
    auto span = std::move(spans_.back());
    spans_.pop_back();
    if (span.style == InlineStyle::image && span.start == block_->text.size()) {
        const auto image_start = source_.view().find("![", cursor_);
        put(L"\ufffc", image_start == source_.view().npos ? SourceRange{cursor_, cursor_}
            : SourceRange{image_start, image_start + 2});
    }
    add_span(std::move(span));
    return true;
}

bool MarkdownBuilder::text(MD_TEXTTYPE type, std::string_view value) {
    if (value.empty()) {
        return true;
    }
    if (type == MD_TEXT_HTML) {
        result_.has_raw_html = true;
    }
    ensure_paragraph();
    if (text_is_break(type)) {
        if (!count_node()) {
            return false;
        }
        put_break(type == MD_TEXT_BR);
        return true;
    }
    if (const auto range = source_.range_for(value)) {
        if (!raw_block_ && block_->kind != BlockKind::code && !count_node()) {
            return false;
        }
        if (type == MD_TEXT_HTML && result_.mode == MarkdownMode::full) {
            put_html(source_.view().substr(range->start, range->end - range->start), *range);
        } else if (!suppressed_html_.empty()) {
            set_source(*range);
        } else if (type == MD_TEXT_ENTITY) {
            put(markdown_text::decode_entity(value), *range);
        } else if (type == MD_TEXT_NORMAL) {
            put_normal(value, *range);
        } else {
            put_literal(value, *range);
        }
    } else {
        put_generated(type, value);
    }
    return true;
}

void MarkdownBuilder::begin(BlockKind kind, bool implicit) {
    finish_implicit();
    block_.emplace();
    block_->kind = kind;
    apply_html_context();
    if (!lists_.empty() && !lists_.back().used) {
        block_->marker = lists_.back().marker;
        lists_.back().used = true;
    }
    implicit_ = implicit;
    anchored_ = false;
}

void MarkdownBuilder::finish(bool exact_source) {
    if (!block_) {
        return;
    }
    if (!exact_source && !exact_html_source_) finish_source();
    finish_html_styles();
    suppressed_html_.clear();
    suppressed_depth_ = 0;
    if (raw_block_ && result_.mode == MarkdownMode::full && block_->kind != BlockKind::code) {
        markdown_text::trim_trailing_breaks(*block_, html_explicit_break_end_);
        for (auto& span : block_->spans) {
            span.start = std::min(span.start, block_->text.size());
            span.length = std::min(span.length, block_->text.size() - span.start);
        }
    }
    for (auto& anchor : block_->html_anchors) anchor.offset = std::min(anchor.offset, block_->text.size());
    if (block_->kind == BlockKind::heading) {
        set_anchor(*block_);
    }
    if (!raw_block_ || !block_->text.empty() || !block_->marker.empty() || block_->kind != BlockKind::paragraph ||
        block_->disclosure != no_disclosure) {
        result_.blocks.push_back(std::move(*block_));
    } else if (!block_->html_anchors.empty()) {
        result_.blocks.push_back(std::move(*block_));
    }
    block_.reset();
    implicit_ = raw_block_ = exact_html_source_ = false;
    skip_pre_newline_ = false;
    html_explicit_break_end_ = 0;
    fence_ = 0;
}

void MarkdownBuilder::finish_implicit() {
    if (implicit_) {
        finish();
    }
}

void MarkdownBuilder::start_code(const MD_BLOCK_CODE_DETAIL& detail) {
    begin(BlockKind::code);
    block_->info = markdown_text::decode_attribute(detail.lang);
    fence_ = detail.fence_char;
    if (fence_ != 0) {
        if (const auto opening = source_.opening_fence(cursor_, fence_, fence_width_)) {
            set_source({opening->start, opening->end});
            cursor_ = opening->next;
        }
    }
}

void MarkdownBuilder::start_item(const MD_BLOCK_LI_DETAIL& detail) {
    finish_implicit();
    auto& list = lists_.back();
    list.used = false;
    if (detail.is_task != 0) {
        list.marker = detail.task_mark == ' ' ? L"☐" : L"☑";
    } else if (list.ordered) {
        list.marker = std::to_wstring(list.ordinal) + list.delimiter;
    } else {
        list.marker = L"•";
    }
    list.ordinal += static_cast<unsigned>(list.ordered);
}

void MarkdownBuilder::preserve_parent_marker() {
    if (!lists_.empty() && !lists_.back().used) {
        begin(BlockKind::paragraph);
        const auto line = source_.next_content(cursor_);
        const auto position = line ? line->start : cursor_;
        block_->source = {position, position};
        cursor_ = std::max(cursor_, position);
        result_.blocks.push_back(std::move(*block_));
        block_.reset();
    }
}

void MarkdownBuilder::add_separator() {
    begin(BlockKind::separator);
    if (const auto line = source_.separator(cursor_)) {
        set_source({line->start, line->end});
    }
    finish();
}

void MarkdownBuilder::begin_cell(MD_ALIGN alignment) {
    if (!block_->cells.empty()) {
        put(L"\t", {cursor_, cursor_});
    }
    block_->cells.push_back({.start = block_->text.size(), .alignment = cell_alignment(alignment), .header = table_header_});
}

void MarkdownBuilder::end_cell() noexcept {
    auto& cell = block_->cells.back();
    cell.length = block_->text.size() - cell.start;
}

void MarkdownBuilder::set_anchor(MarkdownBlock& block) {
    const auto base = markdown_text::slug(block.text);
    block.anchor = base;
    if (anchors_.insert(block.anchor).second) {
        return;
    }
    const auto suffix = anchor_suffixes_.try_emplace(base, 1).first;
    do {
        block.anchor = base + L'-' + std::to_wstring(suffix->second++);
    } while (!anchors_.insert(block.anchor).second);
}

void MarkdownBuilder::set_source(SourceRange range) {
    if (!anchored_ && range.start < range.end) {
        block_->source.start = exact_html_source_ ? range.start : source_.line(range.start).start;
        anchored_ = true;
    }
    block_->source.end = std::max(block_->source.end, range.end);
    cursor_ = std::max(cursor_, range.end);
}

void MarkdownBuilder::finish_source() {
    if (!anchored_) {
        if (const auto line = source_.next_content(cursor_)) {
            set_source({line->start, line->end});
        } else {
            block_->source = {cursor_, cursor_};
            return;
        }
    }
    const auto last = source_.line(block_->source.end == 0 ? 0 : block_->source.end - 1);
    block_->source.end = std::max(block_->source.end, last.end);
    cursor_ = std::max(cursor_, last.next);
    const auto next_line = source_.line(cursor_);
    if (fence_ && source_.is_closing_fence(next_line, fence_, fence_width_)) {
        block_->source.end = next_line.end;
        cursor_ = next_line.next;
    } else if (block_->kind == BlockKind::heading && !raw_block_
        && !source_.is_atx_heading(source_.line(block_->source.start))
        && source_.is_setext_underline(next_line, block_->level)) {
        block_->source.end = next_line.end;
        cursor_ = next_line.next;
    }
}

void MarkdownBuilder::ensure_paragraph() {
    if (!block_) {
        begin(BlockKind::paragraph, true);
    }
}

void MarkdownBuilder::add_span(OpenSpan span) {
    if (span.style != InlineStyle::none && span.start < block_->text.size()) {
        block_->spans.push_back({span.start, block_->text.size() - span.start, span.style, std::move(span.target),
            span.image_width, span.image_height});
    }
}

void MarkdownBuilder::put(std::wstring_view value, SourceRange range) {
    set_source(range);
    markdown_text::append_mapping(*block_, value, range);
}

void MarkdownBuilder::put_literal(std::string_view value, SourceRange range) {
    set_source(range);
    markdown_text::append_utf8(*block_, value, range.start);
}

void MarkdownBuilder::put_normal(std::string_view value, SourceRange range) {
    constexpr std::string_view blanks = " \t\r\n\f";
    while (!value.empty()) {
        const auto boundary = value.find_first_of(blanks);
        if (boundary == value.npos) {
            put_literal(value, range);
            break;
        }
        if (boundary != 0) {
            put_literal(value.substr(0, boundary), {range.start, range.start + boundary});
            range.start += boundary;
            value.remove_prefix(boundary);
        }
        const auto nonspace = value.find_first_not_of(blanks);
        const auto length = nonspace == value.npos ? value.size() : nonspace;
        put_space({range.start, range.start + length});
        range.start += length;
        value.remove_prefix(length);
    }
}

void MarkdownBuilder::put_space(SourceRange range) {
    const auto* cell = active_html_cell();
    const bool cell_start = cell && block_->text.size() == cell->start;
    if (!cell_start && !block_->text.empty() && block_->text.back() != L' ' && block_->text.back() != L'\n') {
        put(L" ", range);
    } else {
        set_source(range);
    }
}

void MarkdownBuilder::put_break(bool hard) {
    if (!anchored_ && block_->kind != BlockKind::code && !raw_block_) {
        if (const auto line = source_.next_content(cursor_)) {
            cursor_ = std::max(cursor_, line->start);
        }
    }
    const auto range = source_.line_break(cursor_);
    if (html_table_gap()) {
        set_source(range);
        return;
    }
    if (suppressed_html_.empty()) {
        if (skip_pre_newline_) {
            skip_pre_newline_ = false;
            set_source(range);
        } else if (hard) {
            put(L"\n", range);
        } else {
            put_space(range);
        }
    } else {
        set_source(range);
    }
}

void MarkdownBuilder::put_generated(MD_TEXTTYPE type, std::string_view value) {
    if (value == "\n") {
        if (pending_html_tag_ && type == MD_TEXT_HTML) {
            const auto range = source_.line_break(cursor_);
            put_html(source_.view().substr(range.start, range.end - range.start), range);
            return;
        }
        put_break(!raw_block_ || result_.mode != MarkdownMode::full || block_->kind == BlockKind::code);
        return;
    }
    if (type == MD_TEXT_CODE && block_->kind != BlockKind::code && value == " ") {
        const auto range = source_.line_break(cursor_);
        if (suppressed_html_.empty()) {
            put(L" ", range);
        } else {
            set_source(range);
        }
        return;
    }
    if (type == MD_TEXT_NULLCHAR) {
        const SourceRange range{cursor_, std::min(cursor_ + 1, source_.view().size())};
        if (suppressed_html_.empty()) {
            put(L"\ufffd", range);
        } else {
            set_source(range);
        }
        return;
    }
    const auto line_end = source_.line(cursor_).end;
    const auto bytes = source_.view().substr(cursor_, line_end - std::min(cursor_, line_end));
    const auto next = bytes.find_first_not_of(" \t");
    const auto blanks = next == bytes.npos ? bytes.size() : next;
    const auto length = type == MD_TEXT_NORMAL ? blanks : std::min(value.size(), blanks);
    const SourceRange range{cursor_, cursor_ + length};
    if (pending_html_tag_ && type == MD_TEXT_HTML && length != 0) {
        put_html(bytes.substr(0, length), range);
        return;
    }
    if (!suppressed_html_.empty()) {
        set_source(range);
    } else if (type == MD_TEXT_HTML && block_->kind == BlockKind::code && length != 0) {
        // MD4C synthesizes spaces for leading tabs of HTML verbatim lines. Retain the original indentation.
        put_literal(bytes.substr(0, length), range);
    } else if (type == MD_TEXT_NORMAL) {
        put_space(range);
    } else {
        put(markdown_text::decode(value), range);
    }
}

namespace {

int utf16_length(std::string_view source) noexcept {
    return source.empty() ? 0 : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        source.data(), static_cast<int>(source.size()), nullptr, 0);
}

std::optional<MarkdownDocument> plain_preview(std::string_view source) {
    std::size_t end = 0, units = 0;
    while (end < source.size() && units < full_utf16_limit) {
        const auto [value, bytes] = markdown_text::utf8_scalar(source.substr(end));
        const auto width = value > 0xffff ? 2u : 1u;
        if (units + width > full_utf16_limit) break;
        end += bytes;
        units += width;
    }
    const auto prefix = source.substr(0, end);
    if (end == source.size() || utf16_length(prefix) == 0) return std::nullopt;

    MarkdownBlock block{.kind = BlockKind::plain_text, .source = {0, end}};
    block.text.reserve(units);
    markdown_text::append_utf8(block, prefix, 0);
    MarkdownDocument result{.mode = MarkdownMode::full, .source_size = source.size(), .truncated = true};
    result.blocks.push_back(std::move(block));
    return result;
}

} // namespace

} // namespace easymarkdown::document::markdown_build

namespace easymarkdown::document {

std::optional<MarkdownDocument> parse_markdown(std::string_view source, MarkdownMode mode) {
    using namespace markdown_build;
    const auto limit = mode == MarkdownMode::lightweight ? lightweight_utf16_limit : full_utf16_limit;
    if (!can_fit_markdown_by_utf8_length(source.size(), mode)) {
        return mode == MarkdownMode::full ? plain_preview(source) : std::nullopt;
    }
    const auto length = utf16_length(source);
    if (!source.empty() && length == 0) return std::nullopt;
    if (static_cast<std::size_t>(length) > limit) {
        return mode == MarkdownMode::full ? plain_preview(source) : std::nullopt;
    }
    const auto units = static_cast<std::size_t>(length);
    if (mode == MarkdownMode::lightweight) return MarkdownBuilder(source, mode, units).parse();
    TableContinuations tables;
    auto result = MarkdownBuilder(source, mode, units, &tables).parse();
    if (!result || tables.ranges.empty()) return result;
    // Matched HTML tags arrive in closing order. The second pass looks up the first blank line.
    std::ranges::sort(tables.ranges, {}, &SourceRange::start);
    result.reset();
    return MarkdownBuilder(source, mode, units).parse(tables.ranges);
}

} // namespace easymarkdown::document
