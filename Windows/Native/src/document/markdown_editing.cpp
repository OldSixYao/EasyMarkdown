#include "document/markdown_editing.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::document {
namespace {

struct LocalizedText {
    std::string_view simplified;
    std::string_view traditional;
    std::string_view english;

    [[nodiscard]] constexpr std::string_view get(MarkdownEditingLanguage language) const noexcept {
        switch (language) {
        case MarkdownEditingLanguage::traditional_chinese: return traditional;
        case MarkdownEditingLanguage::english: return english;
        default: return simplified;
        }
    }
};

constexpr LocalizedText bold_placeholder{"粗体文字", "粗體文字", "Bold text"};
constexpr LocalizedText italic_placeholder{"斜体文字", "斜體文字", "Italic text"};
constexpr LocalizedText strike_placeholder{"删除线文字", "刪除線文字", "Strikethrough text"};
constexpr LocalizedText code_placeholder{"代码", "代碼", "code"};
constexpr LocalizedText link_placeholder{"链接文字", "鏈接文字", "Link text"};
constexpr LocalizedText image_label{"图片说明", "圖片說明", "Image description"};
constexpr LocalizedText image_path{"图片路径", "圖片路徑", "Image path"};
constexpr LocalizedText table_header{"| 标题 1 | 标题 2 |", "| 標題 1 | 標題 2 |", "| Heading 1 | Heading 2 |"};
constexpr LocalizedText table_content{"内容", "內容", "Content"};
constexpr LocalizedText heading_placeholder{"标题", "標題", "Heading"};
constexpr LocalizedText quote_placeholder{"引用文字", "引用文字", "Quoted text"};
constexpr LocalizedText list_placeholder{"列表项", "列表項", "List item"};

bool is_utf8_continuation(char value) noexcept {
    return (static_cast<unsigned char>(value) & 0xc0) == 0x80;
}

bool splits_character(std::string_view text, std::size_t offset) noexcept {
    return offset < text.size() && (is_utf8_continuation(text[offset]) ||
        (offset > 0 && text[offset - 1] == '\r' && text[offset] == '\n'));
}

std::size_t previous_boundary(std::string_view text, std::size_t offset) noexcept {
    while (offset > 0 && splits_character(text, offset)) {
        --offset;
    }
    return offset;
}

ByteRange clamp_selection(std::string_view text, ByteRange selection) noexcept {
    const auto start = std::min(selection.start, text.size());
    auto end = start + std::min(selection.length, text.size() - start);
    const auto boundary = previous_boundary(text, start);
    if (start == end) {
        return {boundary, 0};
    }
    while (splits_character(text, end)) {
        ++end;
    }
    return {boundary, end - boundary};
}

std::string_view preferred_newline(std::string_view text, std::optional<LineEnding> preference) {
    if (preference == LineEnding::crlf || (!preference && text.contains("\r\n"))) {
        return "\r\n";
    }
    if (preference == LineEnding::cr || (!preference && !text.contains('\n') && text.contains('\r'))) {
        return "\r";
    }
    return "\n";
}

std::size_t break_length(std::string_view text, std::size_t at) noexcept {
    return text[at] == '\r' && at + 1 < text.size() && text[at + 1] == '\n' ? 2 : 1;
}

ByteRange containing_lines(std::string_view text, ByteRange selection) {
    const auto before = selection.start == 0 ? std::string_view::npos : text.find_last_of("\r\n", selection.start - 1);
    const auto start = before == std::string_view::npos ? 0 : before + 1;
    const auto last = selection.start + (selection.length == 0 ? 0 : selection.length - 1);
    const auto ending = text.find_first_of("\r\n", last);
    const auto end = ending == std::string_view::npos ? text.size() : ending + break_length(text, ending);
    return {start, end - start};
}

std::size_t previous_break_length(std::string_view text) noexcept {
    if (text.ends_with("\r\n")) {
        return 2;
    }
    return text.ends_with('\r') || text.ends_with('\n') ? 1 : 0;
}

std::string blank_line_gap(std::string_view before, std::string_view newline) {
    const auto last_break = previous_break_length(before);
    if (before.empty() || previous_break_length(before.substr(0, before.size() - last_break)) > 0) {
        return {};
    }
    auto gap = std::string(newline);
    if (last_break == 0 || (before.ends_with('\r') && newline == "\n")) {
        gap.append(newline);
    }
    return gap;
}

MarkdownEdit make_edit(ByteRange range, std::string replacement, ByteRange selection) {
    return {range, std::move(replacement), {range.start + selection.start, selection.length}};
}

bool blank(std::string_view value) noexcept {
    while (!value.empty()) {
        if (value.front() == ' ' || value.front() == '\t') {
            value.remove_prefix(1);
        } else if (value.starts_with("\xc2\xa0")) {
            value.remove_prefix(2);
        } else if (value.starts_with("\xe1\x9a\x80") || value.starts_with("\xe2\x80\xaf") ||
            value.starts_with("\xe2\x81\x9f") || value.starts_with("\xe3\x80\x80") ||
            (value.starts_with("\xe2\x80") && value.size() >= 3 &&
                static_cast<unsigned char>(value[2]) >= 0x80 && static_cast<unsigned char>(value[2]) <= 0x8a)) {
            value.remove_prefix(3);
        } else {
            return false;
        }
    }
    return true;
}

std::size_t marker_run(std::string_view text, char marker) noexcept {
    const auto end = text.find_first_not_of(marker);
    return end == std::string_view::npos ? text.size() : end;
}

std::size_t trailing_run(std::string_view text, char marker) noexcept {
    const auto last = text.find_last_not_of(marker);
    return last == std::string_view::npos ? text.size() : text.size() - last - 1;
}

bool active_markers(std::size_t left, std::size_t right, std::string_view marker) noexcept {
    // An odd run carries italic emphasis even when bold is applied at the same boundary.
    return marker != "*" || (left % 2 == 1 && right % 2 == 1);
}

MarkdownEdit wrap(std::string_view text, ByteRange range, std::string_view marker, std::string_view placeholder) {
    const auto selected = text.substr(range.start, range.length);
    const auto width = marker.size();
    if (selected.size() >= width * 2 && selected.starts_with(marker) && selected.ends_with(marker) &&
        active_markers(marker_run(selected, marker.front()), trailing_run(selected, marker.front()), marker)) {
        const auto inside = selected.substr(width, selected.size() - 2 * width);
        return make_edit(range, std::string(inside), {0, inside.size()});
    }
    const auto before = text.substr(0, range.start);
    const auto after = text.substr(range.start + range.length);
    if (before.ends_with(marker) && after.starts_with(marker) &&
        active_markers(trailing_run(before, marker.front()), marker_run(after, marker.front()), marker)) {
        return make_edit({range.start - width, range.length + 2 * width}, std::string(selected), {0, range.length});
    }
    const auto body = selected.empty() ? placeholder : selected;
    auto value = std::string(marker);
    value.append(body).append(marker);
    return make_edit(range, std::move(value), {width, body.size()});
}

std::size_t longest_backticks(std::string_view text) noexcept {
    std::size_t longest = 0;
    for (auto next = text.find('`'); next != std::string_view::npos; next = text.find('`')) {
        text.remove_prefix(next);
        const auto count = marker_run(text, '`');
        longest = std::max(longest, count);
        text.remove_prefix(count);
    }
    return longest;
}

MarkdownEdit inline_code_edit(std::string_view text, ByteRange range, MarkdownEditingLanguage language) {
    const auto body = range.length == 0 ? code_placeholder.get(language) : text.substr(range.start, range.length);
    const bool padded = body.starts_with('`') || body.ends_with('`') ||
        (body.starts_with(' ') && body.ends_with(' ') && !blank(body));
    const std::string fence(longest_backticks(body) + 1, '`');
    const std::string_view padding = padded ? " " : "";
    auto value = fence;
    value.append(padding).append(body).append(padding).append(fence);
    return make_edit(range, std::move(value), {fence.size() + padding.size(), body.size()});
}

MarkdownEdit link_edit(std::string_view text, ByteRange range, bool image, MarkdownEditingLanguage language) {
    const auto placeholder = (image ? image_label : link_placeholder).get(language);
    const std::string_view destination = image ? image_path.get(language) : "https://example.com";
    const auto label = range.length == 0 ? placeholder : text.substr(range.start, range.length);
    std::string value = image ? "![" : "[";
    for (char character : label) {
        if (character == '[' || character == ']' || character == '\\') {
            value += '\\';
        }
        value += character;
    }
    value.append("](");
    const auto destination_start = value.size();
    value.append(destination).push_back(')');
    return make_edit(range, std::move(value), {destination_start, destination.size()});
}

MarkdownEdit code_block_edit(std::string_view text, ByteRange range, std::string_view newline,
    MarkdownEditingLanguage language) {
    const auto target = containing_lines(text, range);
    const auto body = target.length == 0 ? code_placeholder.get(language) : text.substr(target.start, target.length);
    const std::string fence(std::max<std::size_t>(3, longest_backticks(body) + 1), '`');
    auto value = blank_line_gap(text.substr(0, target.start), newline);
    value.append(fence).append(newline);
    const auto body_start = value.size();
    value.append(body);
    if (previous_break_length(body) == 0) {
        value.append(newline);
    }
    value.append(fence).append(newline);
    return make_edit(target, std::move(value), {body_start, body.size()});
}

MarkdownEdit horizontal_rule_edit(std::string_view text, ByteRange selection, std::string_view newline) {
    const auto lines = containing_lines(text, selection);
    const auto start = lines.start + lines.length;
    auto value = blank_line_gap(text.substr(0, start), newline);
    value.append("---").append(newline).append(newline);
    const auto caret = value.size();
    return make_edit({start, 0}, std::move(value), {caret, 0});
}

std::string table_cell(std::string_view text, std::string_view placeholder) {
    if (text.empty()) {
        return std::string(placeholder);
    }
    std::string cell;
    cell.reserve(text.size());
    for (auto position = std::size_t{}; position < text.size();) {
        const auto character = text[position];
        if (character == '\r' || character == '\n') {
            cell += ' ';
            position += break_length(text, position);
        } else {
            if (character == '|') {
                cell += '\\';
            }
            cell += character;
            ++position;
        }
    }
    return cell;
}

MarkdownEdit table_edit(std::string_view text, ByteRange range, std::string_view newline,
    MarkdownEditingLanguage language) {
    const auto placeholder = table_content.get(language);
    const auto cell = table_cell(text.substr(range.start, range.length), placeholder);
    auto value = blank_line_gap(text.substr(0, range.start), newline);
    value.append(table_header.get(language)).append(newline).append("| --- | --- |").append(newline).append("| ");
    const auto cell_start = value.size();
    value.append(cell).append(" | ").append(placeholder).append(" |").append(newline).append(newline);
    return make_edit(range, std::move(value), {cell_start, cell.size()});
}

enum class PrefixKind { none, heading, quote, bullet, ordered, task };

struct LinePrefix {
    PrefixKind kind{PrefixKind::none};
    std::size_t indentation{};
    std::size_t length{};
    std::size_t heading_level{};
};

std::size_t horizontal_space(std::string_view text) noexcept {
    const auto position = text.find_first_not_of(" \t");
    return position == std::string_view::npos ? text.size() : position;
}

bool is_horizontal_space(char value) noexcept {
    return value == ' ' || value == '\t';
}

LinePrefix parse_prefix(std::string_view line) {
    const auto indentation = horizontal_space(line);
    const auto body = line.substr(indentation);
    if (body.starts_with('>')) {
        const std::size_t width = body.size() >= 2 && is_horizontal_space(body[1]) ? 2 : 1;
        return {PrefixKind::quote, indentation, indentation + width};
    }
    const auto hashes = marker_run(body, '#');
    if (indentation <= 3 && !line.substr(0, indentation).contains('\t') &&
        hashes >= 1 && hashes <= 6 && hashes < body.size() && is_horizontal_space(body[hashes])) {
        return {PrefixKind::heading, indentation, indentation + hashes + horizontal_space(body.substr(hashes)), hashes};
    }
    if (body.size() >= 2 && std::string_view("-+*").contains(body[0]) && is_horizontal_space(body[1])) {
        const auto marker_end = indentation + 1 + horizontal_space(body.substr(1));
        const auto item = line.substr(marker_end);
        if (item.size() >= 4 && item[0] == '[' && std::string_view(" xX").contains(item[1]) &&
            item[2] == ']' && is_horizontal_space(item[3])) {
            return {PrefixKind::task, indentation, marker_end + 3 + horizontal_space(item.substr(3))};
        }
        return {PrefixKind::bullet, indentation, marker_end};
    }
    const auto digits = body.find_first_not_of("0123456789");
    if (digits != 0 && digits != std::string_view::npos && digits + 1 < body.size() &&
        (body[digits] == '.' || body[digits] == ')') && is_horizontal_space(body[digits + 1])) {
        return {PrefixKind::ordered, indentation, indentation + digits + 1 + horizontal_space(body.substr(digits + 1))};
    }
    return {PrefixKind::none, indentation, indentation};
}

PrefixKind prefix_kind(MarkdownCommand command) noexcept {
    using enum MarkdownCommand;
    switch (command) {
    case heading: case paragraph: return PrefixKind::heading;
    case quote: return PrefixKind::quote;
    case bullet_list: return PrefixKind::bullet;
    case ordered_list: return PrefixKind::ordered;
    case task_list: return PrefixKind::task;
    default: return PrefixKind::none;
    }
}

bool is_list(PrefixKind kind) noexcept {
    return kind == PrefixKind::bullet || kind == PrefixKind::ordered || kind == PrefixKind::task;
}

struct Line {
    std::string_view text;
    std::string_view ending;
    [[nodiscard]] std::size_t size() const noexcept { return text.size() + ending.size(); }
};

Line first_line(std::string_view text) {
    const auto ending = text.find_first_of("\r\n");
    if (ending == std::string_view::npos) {
        return {text, {}};
    }
    return {text.substr(0, ending), text.substr(ending, break_length(text, ending))};
}

bool all_have_prefix(std::string_view text, PrefixKind kind, std::size_t level) {
    bool matched_content = false;
    while (!text.empty()) {
        const auto line = first_line(text);
        if (!blank(line.text)) {
            const auto prefix = parse_prefix(line.text);
            if (prefix.kind != kind || (kind == PrefixKind::heading && prefix.heading_level != level)) {
                return false;
            }
            matched_content = true;
        }
        text.remove_prefix(line.size());
    }
    return matched_content;
}

std::string marker_for(PrefixKind kind, std::size_t level, std::size_t number) {
    switch (kind) {
    case PrefixKind::heading: return std::string(level, '#') + ' ';
    case PrefixKind::quote: return "> ";
    case PrefixKind::bullet: return "- ";
    case PrefixKind::ordered: return std::to_string(number) + ". ";
    case PrefixKind::task: return "- [ ] ";
    default: return {};
    }
}

std::string_view line_placeholder(PrefixKind kind, MarkdownEditingLanguage language) noexcept {
    switch (kind) {
    case PrefixKind::heading: return heading_placeholder.get(language);
    case PrefixKind::quote: return quote_placeholder.get(language);
    default: return list_placeholder.get(language);
    }
}

struct LineFormatting {
    std::string text;
    std::optional<ByteRange> placeholder;
    std::size_t first_line_size{};
    std::size_t trailing_break_size{};
};

LineFormatting format_lines(std::string_view raw, PrefixKind kind, std::size_t level, bool remove,
    bool insert_placeholder, MarkdownEditingLanguage language) {
    LineFormatting result;
    result.text.reserve(raw.size());
    auto left = raw;
    const bool multiple_lines = first_line(raw).size() != raw.size();
    std::size_t number = 0;
    do {
        const auto line = first_line(left);
        const auto line_start = result.text.size();
        if (multiple_lines && blank(line.text)) {
            result.text.append(line.text);
        } else {
            const auto prefix = parse_prefix(line.text);
            const bool strip = prefix.kind == kind || (is_list(kind) && is_list(prefix.kind));
            auto body = line.text.substr(strip ? prefix.length : prefix.indentation);
            result.text.append(line.text.substr(0, prefix.indentation));
            if (!remove) {
                result.text.append(marker_for(kind, level, ++number));
                if (body.empty() && insert_placeholder) {
                    body = line_placeholder(kind, language);
                    result.placeholder = ByteRange{result.text.size(), body.size()};
                }
            }
            result.text.append(body);
        }
        if (left.size() == raw.size()) {
            result.first_line_size = result.text.size() - line_start;
        }
        result.text.append(line.ending);
        result.trailing_break_size = line.ending.size();
        left.remove_prefix(line.size());
    } while (!left.empty());
    return result;
}

MarkdownEdit line_edit(MarkdownCommand command, std::string_view text, ByteRange selection, int heading_level,
    MarkdownEditingLanguage language) {
    const auto range = containing_lines(text, selection);
    const auto input = text.substr(range.start, range.length);
    const auto kind = prefix_kind(command);
    const auto level = static_cast<std::size_t>(std::clamp(heading_level, 1, 6));
    const bool remove = command == MarkdownCommand::paragraph || all_have_prefix(input, kind, level);
    auto result = format_lines(input, kind, level, remove, selection.length == 0, language);
    auto relative = ByteRange{0, result.text.size() - result.trailing_break_size};
    if (result.placeholder) {
        relative = *result.placeholder;
    } else if (selection.length == 0) {
        const auto old_line_size = first_line(input).text.size();
        const auto caret = selection.start - range.start;
        const auto after_caret = old_line_size - caret;
        const auto adjusted = result.first_line_size - std::min(after_caret, result.first_line_size);
        relative = {previous_boundary(result.text, adjusted), 0};
    }
    return make_edit(range, std::move(result.text), relative);
}

} // namespace

MarkdownEdit edit_markdown(MarkdownCommand command, std::string_view text, ByteRange selection,
    int heading_level, std::optional<LineEnding> line_ending, MarkdownEditingLanguage language) {
    using enum MarkdownCommand;
    const auto target = clamp_selection(text, selection);
    switch (command) {
    case bold: return wrap(text, target, "**", bold_placeholder.get(language));
    case italic: return wrap(text, target, "*", italic_placeholder.get(language));
    case strikethrough: return wrap(text, target, "~~", strike_placeholder.get(language));
    case inline_code: return inline_code_edit(text, target, language);
    case link: return link_edit(text, target, false, language);
    case image: return link_edit(text, target, true, language);
    case code_block: return code_block_edit(text, target, preferred_newline(text, line_ending), language);
    case horizontal_rule: return horizontal_rule_edit(text, target, preferred_newline(text, line_ending));
    case table: return table_edit(text, target, preferred_newline(text, line_ending), language);
    default: return line_edit(command, text, target, heading_level, language);
    }
}

} // namespace easymarkdown::document
