#include "editor/workspace_edit.h"
#include "platform/localization.h"

#include <Scintilla.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <string_view>

namespace easymarkdown::editor {
namespace {

constexpr auto maximum_edit_bytes = document::maximum_file_bytes * 2;

LRESULT send(HWND editor, UINT message, WPARAM wparam = 0, LPARAM lparam = 0) noexcept {
    return SendMessageW(editor, message, wparam, lparam);
}

std::size_t index_of(LRESULT position) noexcept {
    return static_cast<std::size_t>(std::max<LRESULT>(0, position));
}

std::optional<std::string_view> content(HWND editor) noexcept {
    const auto length = index_of(send(editor, SCI_GETLENGTH));
    const auto* bytes = reinterpret_cast<const char*>(send(editor, SCI_GETCHARACTERPOINTER));
    if (!bytes) {
        return std::nullopt;
    }
    return std::string_view(bytes, length);
}

bool replace(HWND editor, document::ByteRange range, std::string_view replacement) noexcept {
    send(editor, SCI_BEGINUNDOACTION);
    send(editor, SCI_SETSTATUS, SC_STATUS_OK);
    send(editor, SCI_SETTARGETRANGE, range.start, static_cast<LPARAM>(range.start + range.length));
    const auto length = send(editor, SCI_REPLACETARGETMINIMAL, replacement.size(),
        reinterpret_cast<LPARAM>(replacement.data()));
    send(editor, SCI_ENDUNDOACTION);
    return length >= 0 && send(editor, SCI_GETSTATUS) == SC_STATUS_OK;
}

std::optional<document::ByteRange> find_forward(HWND editor, const std::string& query,
    std::size_t first, std::size_t last) noexcept {
    Sci_TextToFindFull match{{static_cast<Sci_Position>(first), static_cast<Sci_Position>(last)}, query.c_str(), {-1, -1}};
    if (send(editor, SCI_FINDTEXTFULL, 0, reinterpret_cast<LPARAM>(&match)) < 0 ||
        match.chrgText.cpMax <= match.chrgText.cpMin) {
        return std::nullopt;
    }
    return document::ByteRange{index_of(match.chrgText.cpMin), index_of(match.chrgText.cpMax - match.chrgText.cpMin)};
}

constexpr bool formatting_space(char character) noexcept {
    return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

std::size_t nearest_context(std::size_t position, std::string_view prior, std::string_view after) noexcept {
    const auto estimated = prior.empty() ? 0 : position * after.size() / prior.size();
    for (const std::size_t radius : {32, 16, 8}) {
        const auto begin = position - std::min(position, radius);
        const auto needle = prior.substr(begin, std::min(prior.size() - begin, radius * 2));
        if (needle.empty()) {
            continue;
        }
        std::optional<std::size_t> best;
        auto distance = after.size() + 1;
        for (auto found = after.find(needle); found != after.npos; found = after.find(needle, found + needle.size())) {
            const auto candidate = std::min(after.size(), found + position - begin);
            const auto delta = std::max(candidate, estimated) - std::min(candidate, estimated);
            if (delta < distance) {
                best = candidate;
                distance = delta;
            }
        }
        if (best) {
            return *best;
        }
    }
    return estimated;
}

std::size_t byte_boundary(std::string_view text, std::size_t at) noexcept {
    while (at > 0 && at < text.size() && (static_cast<unsigned char>(text[at]) & 0xc0u) == 0x80u) {
        --at;
    }
    return at;
}

std::size_t mapped_position(std::size_t position, std::string_view prior, std::string_view after,
    std::string_view prior_compact, std::string_view after_compact, bool keep_trailing_edge = false) noexcept {
    if (position == 0 || position >= prior.size()) {
        return position == 0 ? 0 : after.size();
    }
    const auto contents_before = std::ranges::count_if(prior.substr(0, position),
        [](char byte) { return !formatting_space(byte); });
    const auto relative = static_cast<std::size_t>(contents_before);
    const auto wanted = prior_compact == after_compact ? relative : nearest_context(relative, prior_compact, after_compact);
    auto prior_space = position;
    while (prior_space > 0 && formatting_space(prior[prior_space - 1])) {
        --prior_space;
    }
    const bool in_source_gap = formatting_space(prior[position]);
    std::size_t passed = 0;
    std::size_t previous_end = 0;
    for (std::size_t byte = 0; byte < after.size(); ++byte) {
        if (formatting_space(after[byte])) {
            continue;
        }
        if (passed == wanted) {
            // An endpoint directly after content stays at that content even
            // when formatting inserts new space immediately after it.
            const auto mapped = in_source_gap || (keep_trailing_edge && prior_space == position)
                ? std::min(byte, previous_end + position - prior_space) : byte;
            return byte_boundary(after, mapped);
        }
        ++passed;
        previous_end = byte + 1;
    }
    return after.size();
}

} // namespace

bool apply_markdown(HWND editor, document::MarkdownCommand command, int heading_level,
    std::optional<document::LineEnding> line_ending, document::MarkdownEditingLanguage language) {
    if (!editor || send(editor, SCI_GETREADONLY)) {
        return false;
    }
    const auto first = index_of(send(editor, SCI_GETSELECTIONSTART));
    const auto last = index_of(send(editor, SCI_GETSELECTIONEND));
    const auto source = content(editor);
    if (!source || source->size() > maximum_edit_bytes) {
        return false;
    }
    const auto edit = document::edit_markdown(command, *source, {first, last - first}, heading_level, line_ending, language);
    if (edit.replacement != source->substr(edit.range.start, edit.range.length) &&
        !replace(editor, edit.range, edit.replacement)) {
        return false;
    }
    send(editor, SCI_SETSEL, edit.selection.start, static_cast<LPARAM>(edit.selection.start + edit.selection.length));
    send(editor, SCI_SCROLLCARET);
    return true;
}

std::expected<bool, document::FormatError> apply_formatted_text(HWND editor, std::string_view source_snapshot,
    std::string_view formatted, std::string_view before_compact, std::string_view after_compact) {
    if (!editor || send(editor, SCI_GETREADONLY)) {
        return false;
    }
    const auto source = content(editor);
    if (!source || *source != source_snapshot || source_snapshot == formatted) {
        return false;
    }
    const auto anchor = index_of(send(editor, SCI_GETANCHOR));
    const auto caret = index_of(send(editor, SCI_GETCURRENTPOS));
    const auto top_line = index_of(send(editor, SCI_DOCLINEFROMVISIBLE, index_of(send(editor, SCI_GETFIRSTVISIBLELINE))));
    const auto top = index_of(send(editor, SCI_POSITIONFROMLINE, top_line));
    const auto map = [&](std::size_t offset, bool keep_trailing_edge = false) {
        return mapped_position(offset, source_snapshot, formatted, before_compact, after_compact, keep_trailing_edge);
    };
    const std::array positions{map(anchor, anchor > caret), map(caret, caret > anchor), map(top)};
    if (!replace(editor, {0, source_snapshot.size()}, formatted)) {
        return std::unexpected(document::FormatError{platform::tr(L"无法应用格式化结果。")});
    }
    send(editor, SCI_SETSEL, positions[0], static_cast<LPARAM>(positions[1]));
    const auto restored_line = index_of(send(editor, SCI_LINEFROMPOSITION, positions[2]));
    send(editor, SCI_SETFIRSTVISIBLELINE, index_of(send(editor, SCI_VISIBLEFROMDOCLINE, restored_line)));
    return true;
}

bool replace_selected(HWND editor, const std::string& query, std::string_view replacement) {
    if (!editor || query.empty() || send(editor, SCI_GETREADONLY)) {
        return false;
    }
    const auto first = index_of(send(editor, SCI_GETSELECTIONSTART));
    const auto last = index_of(send(editor, SCI_GETSELECTIONEND));
    const auto size = index_of(send(editor, SCI_GETLENGTH));
    if (last <= first || replacement.size() > maximum_edit_bytes ||
        size - (last - first) > maximum_edit_bytes - replacement.size()) {
        return false;
    }
    const auto match = find_forward(editor, query, first, last);
    if (match != document::ByteRange{first, last - first} || !replace(editor, *match, replacement)) {
        return false;
    }
    send(editor, SCI_GOTOPOS, first + replacement.size());
    return true;
}

std::expected<std::size_t, document::FormatError> replace_all(HWND editor, const std::string& query,
    std::string_view replacement) {
    if (!editor || query.empty() || send(editor, SCI_GETREADONLY)) {
        return 0;
    }
    const auto view = content(editor);
    if (!view || view->size() > maximum_edit_bytes) {
        return std::unexpected(document::FormatError{L"文件过大，无法替换正文。"});
    }
    // Searching through Scintilla can invalidate its direct text pointer. Keep one temporary snapshot.
    const std::string source(*view);
    std::string output;
    std::size_t previous = 0;
    std::size_t count = 0;
    while (previous < source.size()) {
        const auto match = find_forward(editor, query, previous, source.size());
        if (!match) {
            break;
        }
        const auto gap = match->start - previous;
        if (gap > maximum_edit_bytes - output.size() || replacement.size() > maximum_edit_bytes - output.size() - gap) {
            return std::unexpected(document::FormatError{L"替换结果超过可编辑的大小。"});
        }
        output.append(source, previous, gap).append(replacement);
        previous = match->start + match->length;
        ++count;
    }
    if (count == 0) {
        return 0;
    }
    if (source.size() - previous > maximum_edit_bytes - output.size()) {
        return std::unexpected(document::FormatError{L"替换结果超过可编辑的大小。"});
    }
    output.append(source, previous);
    if (output != source && !replace(editor, {0, source.size()}, output)) {
        return std::unexpected(document::FormatError{L"无法应用替换结果。"});
    }
    return count;
}

} // namespace easymarkdown::editor
