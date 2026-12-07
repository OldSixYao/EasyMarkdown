#include "document/markdown_builder.h"
#include "document/markdown_text.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::document::markdown_build {
namespace {

constexpr std::size_t maximum_tag_bytes = 16 * 1024;

bool heading_tag(std::string_view name) noexcept {
    return name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
}

std::wstring language_class(std::wstring_view classes) {
    constexpr std::wstring_view whitespace = L" \r\n\t\f";
    constexpr std::wstring_view prefix = L"language-";
    while (!classes.empty()) {
        const auto first = classes.find_first_not_of(whitespace);
        if (first == classes.npos) break;
        classes.remove_prefix(first);
        const auto end = classes.find_first_of(whitespace);
        const auto item = classes.substr(0, end);
        if (item.starts_with(prefix) && item.size() > prefix.size()) return std::wstring(item.substr(prefix.size()));
        if (end == classes.npos) break;
        classes.remove_prefix(end);
    }
    return {};
}

std::wstring letter_marker(std::uint64_t number, wchar_t first) {
    std::wstring result;
    while (number != 0) {
        --number;
        result.push_back(static_cast<wchar_t>(first + number % 26));
        number /= 26;
    }
    std::ranges::reverse(result);
    return result;
}

std::wstring roman_marker(std::int64_t number, bool lowercase) {
    constexpr std::pair<int, std::wstring_view> digits[]{
        {1000, L"M"}, {900, L"CM"}, {500, L"D"}, {400, L"CD"}, {100, L"C"}, {90, L"XC"}, {50, L"L"},
        {40, L"XL"}, {10, L"X"}, {9, L"IX"}, {5, L"V"}, {4, L"IV"}, {1, L"I"},
    };
    std::wstring result;
    for (const auto& [value, spelling] : digits) {
        while (number >= value) {
            result += spelling;
            number -= value;
        }
    }
    if (lowercase) for (auto& letter : result) letter += L'a' - L'A';
    return result;
}

std::wstring list_marker(wchar_t type, std::int64_t ordinal) {
    if ((type == L'a' || type == L'A') && ordinal > 0) return letter_marker(static_cast<std::uint64_t>(ordinal), type) + L'.';
    if ((type == L'i' || type == L'I') && ordinal > 0 && ordinal < 4000) return roman_marker(ordinal, type == L'i') + L'.';
    return std::to_wstring(ordinal) + L'.';
}

std::uint32_t image_dimension(const markdown_html::Tag& tag, std::string_view name) {
    auto value = markdown_html::attribute(tag.attributes, name);
    constexpr std::wstring_view blanks = L" \r\n\t\f";
    const auto first = value.find_first_not_of(blanks);
    if (first == value.npos) return 0;
    const auto last = value.find_last_not_of(blanks);
    const auto digits = std::wstring_view(value).substr(first, last - first + 1);
    if (!std::ranges::all_of(digits, [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) return 0;
    constexpr std::uint32_t limit = 32768;
    std::uint32_t result{};
    for (const auto digit : digits) result = std::min(limit, result * 10 + static_cast<std::uint32_t>(digit - L'0'));
    return result;
}

} // namespace

void MarkdownBuilder::put_html(std::string_view value, SourceRange range) {
    auto cursor = range.start;
    while (!value.empty()) {
        if (pending_html_tag_) {
            continue_html_tag(value, cursor);
        } else if (const auto tag = markdown_html::first_tag(value)) {
            handle_tag(*tag, {cursor, cursor + tag->length});
            cursor += tag->length;
            value.remove_prefix(tag->length);
        } else if (raw_block_ && value.size() < maximum_tag_bytes && markdown_html::unfinished_tag(value)) {
            pending_html_tag_.emplace(PendingHtmlTag{std::string(value), {cursor, cursor + value.size()}});
            cursor_ = std::max(cursor_, cursor + value.size());
            return;
        } else {
            const auto next = value.find('<', 1);
            const auto length = next == value.npos ? value.size() : next;
            put_html_text(value.substr(0, length), {cursor, cursor + length});
            cursor += length;
            value.remove_prefix(length);
        }
    }
}

void MarkdownBuilder::continue_html_tag(std::string_view& value, std::size_t& source) {
    auto& pending = *pending_html_tag_;
    const auto previous = pending.text.size();
    const auto count = std::min(value.size(), maximum_tag_bytes - previous);
    pending.text.append(value.substr(0, count));
    if (const auto tag = markdown_html::first_tag(pending.text)) {
        const auto consumed = tag->length - previous;
        handle_tag(*tag, {pending.source.start, source + consumed});
        value.remove_prefix(consumed);
        source += consumed;
        pending_html_tag_.reset();
    } else if (count == value.size() && pending.text.size() < maximum_tag_bytes && markdown_html::unfinished_tag(pending.text)) {
        pending.source.end = source + count;
        cursor_ = std::max(cursor_, pending.source.end);
        source += count;
        value = {};
    } else {
        pending.text.resize(previous);
        flush_html_tag();
    }
}

void MarkdownBuilder::flush_html_tag() {
    if (!pending_html_tag_) return;
    const auto pending = std::exchange(pending_html_tag_, {});
    if (pending->text.starts_with("<!--")) set_source(pending->source);
    else put_html_text(source_.view().substr(pending->source.start, pending->source.end - pending->source.start), pending->source);
}

void MarkdownBuilder::put_html_text(std::string_view value, SourceRange range) {
    if (!suppressed_html_.empty() || html_table_gap()) {
        set_source(range);
        return;
    }
    if (!cell_disclosures_.empty() && cell_disclosures_.back().stage == CellDisclosureStage::awaiting_summary &&
        value.find_first_not_of(" \r\n\t\f") != value.npos) begin_cell_disclosure_body({range.start, range.start});
    if (skip_pre_newline_) {
        skip_pre_newline_ = false;
        const auto skipped = value.starts_with("\r\n") ? 2u : (!value.empty() && (value.front() == '\r' || value.front() == '\n') ? 1u : 0u);
        set_source({range.start, range.start + skipped});
        value.remove_prefix(skipped);
        range.start += skipped;
    }
    while (!value.empty()) {
        const auto next = value.find('&', value.front() == '&' ? 1 : 0);
        if (const auto size = markdown_html::entity_size(value)) {
            put(markdown_text::decode_entity(value.substr(0, size)), {range.start, range.start + size});
            range.start += size;
            value.remove_prefix(size);
        } else {
            const auto length = next == value.npos ? value.size() : next;
            const auto fragment = value.substr(0, length);
            const SourceRange text_range{range.start, range.start + length};
            if (block_->kind == BlockKind::code) put_literal(fragment, text_range);
            else put_normal(fragment, text_range);
            range.start += length;
            value.remove_prefix(length);
        }
    }
}

void MarkdownBuilder::handle_tag(const markdown_html::Tag& tag, SourceRange range) {
    skip_pre_newline_ = false;
    if (!suppressed_html_.empty()) {
        set_source(range);
        if (tag.name != suppressed_html_) {
            return;
        }
        if (tag.closing) {
            if (--suppressed_depth_ == 0) {
                suppressed_html_.clear();
            }
        } else if (!tag.self_closing && !markdown_html::raw_text_element(tag.name)) {
            ++suppressed_depth_;
        }
        return;
    }
    if (tag.name.empty()) {
        set_source(range);
        return;
    }
    if (!tag.closing && markdown_html::suppress_contents(tag)) {
        set_source(range);
        if (!markdown_html::void_element(tag.name)) {
            suppressed_html_ = tag.name;
            suppressed_depth_ = 1;
        }
        return;
    }
    if (table_discovery_ && tag.name == "table" && block_->kind != BlockKind::code) observe_table_tag(tag, range);
    if (raw_block_ && active_html_cell() && handle_cell_disclosure(tag, range)) {
        record_html_anchor(tag);
        return;
    }
    if (raw_block_ && handle_disclosure(tag, range)) {
        if (!tag.closing && tag.name == "details") record_html_anchor(tag);
        else if (tag.name == "summary") record_html_anchor(tag);
        return;
    }
    if (raw_block_ && handle_html_table(tag, range)) {
        record_html_anchor(tag);
        return;
    }
    if (raw_block_ && handle_html_structure(tag, range)) {
        record_html_anchor(tag);
        return;
    }
    set_source(range);
    record_html_anchor(tag);
    if (tag.name == "img" && !tag.closing) {
        add_html_image(tag, range);
    } else if (!tag.closing && tag.name == "input" && markdown_html::attribute(tag.attributes, "type") == L"checkbox") {
        const auto mark = markdown_html::has_attribute(tag.attributes, "checked") ? L"☑" : L"☐";
        if (!block_->marker.empty() && block_->text.empty()) block_->marker = mark;
        else put(mark, range);
    } else if (tag.name == "br" && !tag.closing) {
        put(L"\n", range);
        html_explicit_break_end_ = block_->text.size();
    } else if (tag.name == "hr" || markdown_html::block_boundary(tag.name)) {
        if (!tag.closing && heading_tag(tag.name) && block_->text.empty()) {
            block_->kind = BlockKind::heading;
            block_->level = static_cast<unsigned>(tag.name.back() - '0');
        }
        if (!block_->text.empty() && block_->text.back() != L'\n') {
            put(L"\n", range);
        }
    } else if (tag.closing) {
        close_html_style(tag.name);
    } else {
        open_html_style(tag);
    }
}

void MarkdownBuilder::record_html_anchor(const markdown_html::Tag& tag) {
    if (tag.closing || !markdown_html::has_attribute(tag.attributes, "id")) return;
    auto id = markdown_html::attribute(tag.attributes, "id");
    if (id.empty() || id.size() > 4096 || std::ranges::any_of(id, [](wchar_t ch) { return ch < L' ' || ch == 127; })) return;
    if (tag.name == "details" && !active_html_cell() && !disclosures_.empty() && !result_.blocks.empty() &&
        result_.disclosures[disclosures_.back().index].summary == result_.blocks.size() - 1) {
        result_.blocks.back().html_anchors.push_back({std::move(id), 0});
    } else if (tag.name == "hr" && !result_.blocks.empty() && result_.blocks.back().kind == BlockKind::separator) {
        result_.blocks.back().html_anchors.push_back({std::move(id), 0});
    } else {
        auto disclosure = no_disclosure;
        for (auto item = cell_disclosures_.rbegin(); item != cell_disclosures_.rend(); ++item) {
            if (item->stage == CellDisclosureStage::body) {
                disclosure = block_->cell_disclosures[item->slot].id;
                break;
            }
        }
        block_->html_anchors.push_back({std::move(id), block_->text.size(), disclosure});
    }
}

void MarkdownBuilder::open_html_style(const markdown_html::Tag& tag) {
    if (const auto style = markdown_html::style(tag.name); style != InlineStyle::none && !tag.self_closing) {
        auto uri = style == InlineStyle::link ? markdown_html::attribute(tag.attributes, "href") : std::wstring{};
        html_spans_.push_back({tag.name, {block_->text.size(), style, std::move(uri)}});
    }
}

void MarkdownBuilder::finish_html_styles() {
    for (auto& entry : html_spans_) add_span(std::move(entry.style));
    html_spans_.clear();
}

void MarkdownBuilder::apply_html_context() noexcept {
    const auto quotes = quote_depth_ + html_quote_depth_;
    block_->quoted = quotes != 0;
    block_->indent = static_cast<unsigned>(lists_.size() + html_lists_.size()) + (quotes > 1 ? quotes - 1 : 0);
}

bool MarkdownBuilder::empty_html_paragraph() const noexcept {
    return block_->kind == BlockKind::paragraph && block_->text.empty() && block_->disclosure == no_disclosure;
}

void MarkdownBuilder::split_html_block(BlockKind kind) {
    finish(true);
    begin(kind);
    raw_block_ = exact_html_source_ = true;
}

void MarkdownBuilder::start_html_block(BlockKind kind, SourceRange range) {
    if (empty_html_paragraph()) {
        block_->kind = kind;
        exact_html_source_ = true;
    } else {
        split_html_block(kind);
    }
    set_source(range);
}

bool MarkdownBuilder::handle_html_structure(const markdown_html::Tag& tag, SourceRange range) {
    const auto name = std::string_view(tag.name);
    if (block_->kind == BlockKind::code) {
        set_source(range);
        if (name == "pre" && tag.closing) split_html_block();
        else if (name == "code" && !tag.closing && block_->info.empty()) {
            block_->info = language_class(markdown_html::attribute(tag.attributes, "class"));
        } else if (name == "br" && !tag.closing) put(L"\n", range);
        return true;
    }
    if (block_->disclosure != no_disclosure) return false;
    if (!tag.closing && name == "pre") {
        start_html_block(BlockKind::code, range);
        skip_pre_newline_ = true;
        return true;
    }
    if (!tag.closing && heading_tag(name)) {
        start_html_block(BlockKind::heading, range);
        block_->level = static_cast<unsigned>(name.back() - '0');
        return true;
    }
    if (!tag.closing && name == "hr") {
        start_html_block(BlockKind::separator, range);
        split_html_block();
        return true;
    }
    if (name == "blockquote") {
        if (tag.closing) {
            set_source(range);
            split_html_block();
            if (html_quote_depth_ != 0) --html_quote_depth_;
        } else {
            if (!empty_html_paragraph()) split_html_block();
            ++html_quote_depth_;
            set_source(range);
        }
        apply_html_context();
        return true;
    }
    if (name == "ul" || name == "ol") {
        if (!tag.closing) start_html_list(tag, range);
        else {
            set_source(range);
            split_html_block();
            if (!html_lists_.empty() && html_lists_.back().ordered == (name == "ol")) finish_html_list();
            apply_html_context();
        }
        return true;
    }
    if (!tag.closing && name == "li" && !html_lists_.empty()) {
        start_html_list_item(tag, range);
        return true;
    }
    if (markdown_html::block_boundary(name) && name != "details" && name != "summary") {
        if (tag.closing) {
            set_source(range);
            if (!empty_html_paragraph()) split_html_block();
        } else {
            start_html_block(BlockKind::paragraph, range);
        }
        return true;
    }
    return false;
}

void MarkdownBuilder::start_html_list(const markdown_html::Tag& tag, SourceRange range) {
    if (!empty_html_paragraph() || !block_->marker.empty()) split_html_block();
    HtmlList list;
    list.ordered = tag.name == "ol";
    list.reversed = list.ordered && markdown_html::has_attribute(tag.attributes, "reversed");
    list.start = markdown_html::integer_attribute(tag.attributes, "start");
    const auto type = markdown_html::attribute(tag.attributes, "type");
    list.marker_type = type.size() == 1 ? type.front() : L'1';
    html_lists_.push_back(std::move(list));
    apply_html_context();
    set_source(range);
}

void MarkdownBuilder::start_html_list_item(const markdown_html::Tag& tag, SourceRange range) {
    if (!empty_html_paragraph() || !block_->marker.empty()) split_html_block();
    start_html_block(BlockKind::paragraph, range);
    auto& list = html_lists_.back();
    block_->marker = L"•";
    list.items.push_back({result_.blocks.size(), markdown_html::integer_attribute(tag.attributes, "value")});
}

void MarkdownBuilder::finish_html_list() {
    auto list = std::move(html_lists_.back());
    html_lists_.pop_back();
    if (!list.ordered) return;
    std::int64_t ordinal = list.start.value_or(list.reversed ? static_cast<std::int32_t>(list.items.size()) : 1);
    for (const auto& item : list.items) {
        if (item.value) ordinal = *item.value;
        auto& marker = result_.blocks[item.block].marker;
        if (marker != L"☐" && marker != L"☑") marker = list_marker(list.marker_type, ordinal);
        ordinal += list.reversed ? -1 : 1;
    }
}

void MarkdownBuilder::finish_html_fragment() {
    flush_html_tag();
    record_table_continuation();
    if (html_table_) finish_html_table();
    finish();
    while (!html_lists_.empty()) finish_html_list();
    html_quote_depth_ = 0;
}

void MarkdownBuilder::observe_table_tag(const markdown_html::Tag& tag, SourceRange range) {
    auto& openings = table_discovery_->openings;
    if (!tag.closing) {
        openings.push_back({range.start, {}});
    } else if (!openings.empty()) {
        if (const auto blank = openings.back().first_blank) table_discovery_->ranges.push_back({*blank, range.end});
        openings.pop_back();
    }
}

void MarkdownBuilder::record_table_continuation() {
    if (!table_discovery_ || !html_table_) return;
    const auto first = source_.line(cursor_);
    if (first.start != cursor_ || first.end == first.next || source_.contents(first).find_first_not_of(" \t>") != std::string_view::npos) return;
    auto& openings = table_discovery_->openings;
    const auto opening = std::ranges::lower_bound(openings, html_table_->opening, {}, &TableContinuations::Opening::start);
    if (opening != openings.end() && opening->start == html_table_->opening) {
        opening->first_blank = first.start;
    }
}

bool MarkdownBuilder::handle_disclosure(const markdown_html::Tag& tag, SourceRange range) {
    if (block_->kind == BlockKind::code || (html_table_ && block_->kind == BlockKind::table_row)) return false;
    if (tag.name == "details" && !tag.closing && !tag.self_closing && !markdown_html::suppress_contents(tag) &&
        block_->disclosure == no_disclosure) {
        split_html_block();
        const auto index = static_cast<std::uint32_t>(result_.disclosures.size());
        result_.disclosures.push_back({.summary = result_.blocks.size(), .open = markdown_html::has_attribute(tag.attributes, "open")});
        disclosures_.push_back({index});
        block_->disclosure = index;
        set_source(range);
        split_html_block();
        return true;
    }
    if (disclosures_.empty()) return false;
    auto& state = disclosures_.back();
    auto& disclosure = result_.disclosures[state.index];
    if (tag.name == "details" && tag.closing) {
        split_html_block();
        disclosure.end = result_.blocks.size();
        disclosures_.pop_back();
        set_source(range);
        return true;
    }
    if (tag.name != "summary") return false;
    if (tag.closing && block_->disclosure == state.index) {
        set_source(range);
        split_html_block();
        return true;
    }
    if (!tag.closing && !tag.self_closing && !state.custom_summary && block_->text.empty() &&
        result_.blocks.size() == disclosure.summary + 1 && !markdown_html::suppress_contents(tag)) {
        const auto start = result_.blocks.back().source.start;
        auto anchors = std::move(result_.blocks.back().html_anchors);
        split_html_block();
        result_.blocks.pop_back();
        state.custom_summary = true;
        block_->disclosure = state.index;
        block_->html_anchors = std::move(anchors);
        set_source({start, range.end});
        return true;
    }
    return false;
}

void MarkdownBuilder::close_html_style(std::string_view name) {
    const auto span = std::find_if(html_spans_.rbegin(), html_spans_.rend(), [name](const HtmlSpan& entry) {
        return entry.name == name;
    });
    if (span != html_spans_.rend()) {
        add_span(std::move(span->style));
        html_spans_.erase(std::prev(span.base()));
    }
}

void MarkdownBuilder::add_html_image(const markdown_html::Tag& tag, SourceRange range) {
    const auto start = block_->text.size();
    const auto alt = markdown_html::attribute(tag.attributes, "alt");
    put(alt.empty() ? L"\ufffc" : std::wstring_view{alt}, range);
    add_span({start, InlineStyle::image, markdown_html::attribute(tag.attributes, "src"),
        image_dimension(tag, "width"), image_dimension(tag, "height")});
}

} // namespace easymarkdown::document::markdown_build
