#include "document/markdown_source.h"

#include <algorithm>
#include <cstdint>

namespace easymarkdown::document::markdown_source {
namespace {

std::string_view trim_blanks(std::string_view text) noexcept {
    const auto start = text.find_first_not_of(" \t");
    if (start == text.npos) {
        return {};
    }
    return text.substr(start, text.find_last_not_of(" \t") + 1 - start);
}

std::size_t leading(std::string_view text, char character) noexcept {
    const auto end = text.find_first_not_of(character);
    return end == text.npos ? text.size() : end;
}

std::string_view without_quotes(std::string_view text) noexcept {
    text = trim_blanks(text);
    while (text.starts_with('>')) {
        text = trim_blanks(text.substr(1));
    }
    return text;
}

std::size_t list_prefix(std::string_view text) noexcept {
    if (text.size() < 2) {
        return 0;
    }
    if ((text.front() == '-' || text.front() == '*' || text.front() == '+') &&
        (text[1] == ' ' || text[1] == '\t')) {
        return 2;
    }
    const auto index = text.find_first_not_of("0123456789");
    if (index > 0 && index <= 9 && index + 1 < text.size() && (text[index] == '.' || text[index] == ')')
        && (text[index + 1] == ' ' || text[index + 1] == '\t')) {
        return index + 2;
    }
    return 0;
}

std::string_view without_prefixes(std::string_view text) noexcept {
    text = without_quotes(text);
    for (auto prefix = list_prefix(text); prefix != 0; prefix = list_prefix(text)) {
        text = without_quotes(text.substr(prefix));
    }
    return text;
}

bool horizontal_rule(std::string_view text) noexcept {
    if (text.empty() || std::string_view("-*_").find(text.front()) == text.npos) {
        return false;
    }
    const char mark = text.front();
    return std::ranges::count(text, mark) >= 3 && std::ranges::all_of(text, [mark](char value) {
        return value == mark || value == ' ' || value == '\t';
    });
}

} // namespace

Source::Source(std::string_view text) : text_(text), lines_{0} {
    for (std::size_t start = 0;;) {
        const auto eol = text_.find_first_of("\r\n", start);
        if (eol == text_.npos) {
            break;
        }
        start = eol + (text_.substr(eol).starts_with("\r\n") ? 2 : 1);
        lines_.push_back(static_cast<std::uint32_t>(start));
    }
}

SourceLine Source::line(std::size_t offset) const noexcept {
    const auto next = std::ranges::upper_bound(lines_, offset);
    const auto start = *(next - 1);
    if (next == lines_.end()) {
        return {start, text_.size(), text_.size()};
    }
    const auto end = *next - (text_.substr(*next >= 2 ? *next - 2 : 0).starts_with("\r\n") ? 2 : 1);
    return {start, static_cast<std::size_t>(end), *next};
}

std::optional<SourceRange> Source::range_for(std::string_view text) const noexcept {
    // MD4C supplies input pointers for direct slices and static storage for synthesized text.
    const auto begin = reinterpret_cast<std::uintptr_t>(text_.data());
    const auto address = reinterpret_cast<std::uintptr_t>(text.data());
    if (address < begin || address - begin > text_.size() || text.size() > text_.size() - (address - begin)) {
        return std::nullopt;
    }
    return SourceRange{address - begin, address - begin + text.size()};
}

std::optional<SourceLine> Source::next_content(std::size_t cursor) const noexcept {
    while (cursor < text_.size()) {
        const auto current = line(cursor);
        if (!without_quotes(contents(current)).empty()) {
            return current;
        }
        cursor = current.next;
    }
    return std::nullopt;
}

std::optional<SourceLine> Source::separator(std::size_t cursor) const noexcept {
    while (const auto current = next_content(cursor)) {
        const auto text = contents(*current);
        if (horizontal_rule(without_quotes(text)) || horizontal_rule(without_prefixes(text))) {
            return current;
        }
        cursor = current->next;
    }
    return std::nullopt;
}

std::optional<SourceLine> Source::opening_fence(std::size_t cursor, char character, std::size_t& count) const noexcept {
    while (const auto current = next_content(cursor)) {
        const auto text = without_prefixes(contents(*current));
        if ((count = leading(text, character)) >= 3) {
            return current;
        }
        cursor = current->next;
    }
    return std::nullopt;
}

bool Source::is_closing_fence(SourceLine current, char character, std::size_t count) const noexcept {
    const auto text = without_prefixes(contents(current));
    return leading(text, character) == text.size() && text.size() >= count;
}

bool Source::is_setext_underline(SourceLine current, unsigned level) const noexcept {
    const auto text = without_quotes(contents(current));
    return level <= 2 && !text.empty() && leading(text, level == 1 ? '=' : '-') == text.size();
}

bool Source::is_atx_heading(SourceLine current) const noexcept {
    const auto text = without_prefixes(contents(current));
    const auto count = leading(text, '#');
    return count >= 1 && count <= 6 && (count == text.size() || text[count] == ' ' || text[count] == '\t');
}

std::string_view Source::contents(SourceLine current) const noexcept {
    return text_.substr(current.start, current.end - current.start);
}

SourceRange Source::line_break(std::size_t cursor) const noexcept {
    const auto current = line(cursor);
    return {current.end, current.next};
}

} // namespace easymarkdown::document::markdown_source
