#include "document/code_highlight.h"

#include <ILexer.h>
#include <Scintilla.h>
#include <SciLexer.h>
#include <LexerModule.h>
#include <DefaultLexer.h>

#include <algorithm>
#include <array>
#include <new>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::document {
namespace {

constexpr std::string_view line_breaks = "\r\n";
constexpr std::string_view horizontal_space = " \t";

constexpr bool is_space(char byte) noexcept { return byte == ' ' || byte == '\t'; }
constexpr bool is_newline(char byte) noexcept { return byte == '\r' || byte == '\n'; }

std::size_t next_line(std::string_view text, std::size_t end) noexcept {
    return end >= text.size() ? end : end + (text.substr(end, 2) == "\r\n" ? 2 : 1);
}

std::size_t skip_space(std::string_view text, std::size_t start) noexcept {
    return std::min(text.find_first_not_of(horizontal_space, start), text.size());
}

std::size_t trim_end(std::string_view text, std::size_t start, std::size_t end) noexcept {
    while (end > start && is_space(text[end - 1])) --end;
    return end;
}

constexpr char ascii_lower(char character) noexcept {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character + ('a' - 'A')) : character;
}

bool literal_is(std::string_view value, std::string_view lower) noexcept {
    return std::ranges::equal(value, lower, [](char left, char right) { return ascii_lower(left) == right; });
}

bool take_digit_run(std::string_view& text, std::string_view digits) noexcept {
    if (text.empty() || !digits.contains(ascii_lower(text.front()))) return false;
    std::size_t count = 1;
    while (count < text.size() && (text[count] == '_' || digits.contains(ascii_lower(text[count])))) ++count;
    text.remove_prefix(count);
    return true;
}

bool is_number(std::string_view text) noexcept {
    constexpr std::string_view decimal = "0123456789";
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) text.remove_prefix(1);
    if (literal_is(text, ".inf") || literal_is(text, ".nan")) return true;
    if (text.size() >= 2 && text.front() == '0') {
        switch (ascii_lower(text[1])) {
        case 'x': text.remove_prefix(2); return take_digit_run(text, "0123456789abcdef") && text.empty();
        case 'o': text.remove_prefix(2); return take_digit_run(text, "01234567") && text.empty();
        case 'b': text.remove_prefix(2); return take_digit_run(text, "01") && text.empty();
        }
    }
    const bool integral = take_digit_run(text, decimal);
    bool fraction = false;
    if (text.starts_with('.')) {
        text.remove_prefix(1);
        fraction = take_digit_run(text, decimal);
    }
    if (!integral && !fraction) return false;
    if (!text.empty() && ascii_lower(text.front()) == 'e') {
        text.remove_prefix(1);
        if (!text.empty() && (text.front() == '+' || text.front() == '-')) text.remove_prefix(1);
        if (!take_digit_run(text, decimal)) return false;
    }
    return text.empty();
}

CodeStyle value_style(std::string_view value) noexcept {
    constexpr std::array<std::string_view, 8> words{"true", "false", "null", "yes", "no", "on", "off", "~"};
    if (std::ranges::any_of(words, [value](auto word) { return literal_is(value, word); })) return CodeStyle::keyword;
    return is_number(value) ? CodeStyle::number : CodeStyle::string;
}

class StyleWriter {
public:
    StyleWriter(Scintilla::IDocument& document, std::string_view text)
        : text_(text), document_(document), styles_(text.size(), '\0') {}

protected:
    std::size_t line_end(std::size_t start) const noexcept {
        return std::min(text_.find_first_of(line_breaks, start), text_.size());
    }

    void mark(std::size_t start, std::size_t end, CodeStyle style) {
        if (end > start) std::fill_n(styles_.data() + start, end - start, static_cast<char>(style));
    }

    void finish() {
        document_.StartStyling(0);
        document_.SetStyles(static_cast<Sci_Position>(styles_.size()), styles_.data());
    }

    const std::string_view text_;

private:
    Scintilla::IDocument& document_;
    std::string styles_;
};

class AssignmentStyler : private StyleWriter {
public:
    AssignmentStyler(Scintilla::IDocument& document, std::string_view text, CodeLanguage language)
        : StyleWriter(document, text), language_(language) {}

    void run() {
        std::size_t cursor = 0;
        while ((cursor = skip_space(text_, cursor)) < text_.size()) {
            const auto end = line_end(cursor);
            if (is_comment(cursor, true)) {
                mark(cursor, end, CodeStyle::comment);
                cursor = next_line(text_, end);
                continue;
            }
            cursor = assignment(cursor, end);
        }
        finish();
    }

private:
    bool is_comment(std::size_t index, bool line_start = false) const noexcept {
        using enum CodeLanguage;
        const char byte = text_[index];
        if (language_ == properties) return line_start && (byte == '#' || byte == '!');
        if (language_ == environment) return byte == '#';
        if (!line_start && index > 0 && !is_space(text_[index - 1])) return false;
        return byte == '#' || byte == ';' || (line_start && language_ == configuration && byte == '!');
    }

    std::size_t find_separator(std::size_t cursor, std::size_t end) const noexcept {
        using enum CodeLanguage;
        while (cursor < end) {
            const char byte = text_[cursor];
            if (byte == '=' || (byte == ':' && language_ != environment) || (is_space(byte) && language_ == properties)) {
                break;
            }
            if (byte == '\\' && cursor + 1 < end) ++cursor;
            ++cursor;
        }
        return cursor;
    }

    std::size_t assignment(std::size_t start, std::size_t end) {
        using enum CodeLanguage;
        if (text_[start] == '[' && (language_ == ini || language_ == configuration)) {
            if (const auto closing = text_.find(']', start + 1); closing < end) {
                mark(start, closing + 1, CodeStyle::property);
                return value(closing + 1);
            }
        }
        const auto separator = find_separator(start, end);
        if (separator == end) {
            if (language_ != properties) return value(start);
            mark(start, trim_end(text_, start, end), CodeStyle::property);
            return next_line(text_, end);
        }
        mark(start, trim_end(text_, start, separator), CodeStyle::property);
        const auto delimiter = skip_space(text_, separator);
        if (delimiter < end && (text_[delimiter] == '=' || text_[delimiter] == ':')) {
            mark(delimiter, delimiter + 1, CodeStyle::punctuation);
            return value(delimiter + 1);
        }
        return value(separator);
    }

    std::size_t scan_value(std::size_t start) const noexcept {
        const auto environment = language_ == CodeLanguage::environment;
        char quote = 0;
        auto cursor = start;
        while (cursor < text_.size()) {
            const char byte = text_[cursor];
            if (is_newline(byte)) {
                if (!environment || quote == 0) break;
            } else if (byte == '\\' && (!environment || quote != '\'')) {
                if (cursor + 1 < text_.size() && !is_newline(text_[cursor + 1])) {
                    cursor += 2;
                    continue;
                }
                if (language_ == CodeLanguage::properties) {
                    cursor = next_line(text_, cursor + 1);
                    continue;
                }
            } else if (byte == quote) {
                quote = 0;
            } else if (quote == 0) {
                if (is_comment(cursor)) break;
                if ((byte == '\'' || byte == '"') && (environment || cursor == start || is_space(text_[cursor - 1]))) {
                    quote = byte;
                }
            }
            ++cursor;
        }
        return cursor;
    }

    std::size_t value(std::size_t after_separator) {
        const auto start = skip_space(text_, after_separator);
        const auto stop = scan_value(start);
        const auto end = trim_end(text_, start, stop);
        if (end > start) mark(start, end, value_style(text_.substr(start, end - start)));
        const auto comment_end = line_end(stop);
        if (comment_end > stop) mark(stop, comment_end, CodeStyle::comment);
        return next_line(text_, comment_end);
    }

    CodeLanguage language_;
};

class YamlStyler : private StyleWriter {
public:
    YamlStyler(Scintilla::IDocument& document, std::string_view text) : StyleWriter(document, text) {}

    void run() {
        enter_line();
        while ((cursor_ = skip_space(text_, cursor_)) < text_.size()) {
            if (cursor_ == first_content_ && start_line()) continue;
            if (is_newline(text_[cursor_])) {
                cursor_ = next_line(text_, cursor_);
                enter_line();
            } else {
                scan_token();
            }
        }
        finish();
    }

private:
    void enter_line() noexcept {
        line_start_ = cursor_;
        first_content_ = skip_space(text_, cursor_);
        sequence_ = false;
    }

    bool start_line() {
        if (flow_depth_ || is_newline(text_[cursor_])) return false;
        const auto indent = first_content_ - line_start_;
        if (continuation_indent_ && indent <= *continuation_indent_) continuation_indent_.reset();
        if (block_indent_ && indent <= *block_indent_) block_indent_.reset();
        if (block_indent_ || (continuation_indent_ && text_[cursor_] != '#')) {
            const auto end = line_end(cursor_);
            const auto next = next_line(text_, end);
            if (block_indent_) mark(line_start_, next, CodeStyle::string);
            else mark(cursor_, trim_end(text_, cursor_, end), CodeStyle::string);
            cursor_ = next;
            enter_line();
            return true;
        }
        const auto marker = text_.substr(cursor_, 3);
        if (indent == 0 && (marker == "---" || marker == "...") && whitespace_after(cursor_ + 3)) {
            mark(cursor_, cursor_ + 3, CodeStyle::markup);
            cursor_ += 3;
            pending_indent_.reset();
            return true;
        }
        return false;
    }

    bool whitespace_after(std::size_t offset) const noexcept {
        return offset >= text_.size() || is_newline(text_[offset]) || is_space(text_[offset]);
    }

    bool separator(std::size_t offset) const noexcept {
        return text_[offset] == ':' && (whitespace_after(offset + 1) ||
            (flow_depth_ && std::string_view(",[]{}").contains(text_[offset + 1])));
    }

    void scan_token() {
        switch (text_[cursor_]) {
        case '#': comment(); return;
        case '[': case '{': ++flow_depth_; flow_marker(); return;
        case ']': case '}': if (flow_depth_) --flow_depth_; flow_marker(); return;
        case ',': if (flow_depth_) { flow_marker(); return; } break;
        case ':': if (separator(cursor_)) { punctuation(); return; } break;
        case '"': case '\'': quoted(); return;
        case '&': case '*': case '!': tag(); return;
        case '|': case '>': if (!flow_depth_ && block_scalar()) return; break;
        case '-': case '?':
            if (cursor_ == first_content_ && whitespace_after(cursor_ + 1)) {
                sequence_ = text_[cursor_] == '-';
                punctuation();
                return;
            }
            break;
        }
        plain();
    }

    void punctuation() { mark(cursor_, cursor_ + 1, CodeStyle::punctuation); ++cursor_; }

    void flow_marker() {
        punctuation();
        pending_indent_.reset();
        force_string_ = false;
    }

    void comment() {
        const auto end = line_end(cursor_);
        mark(cursor_, end, CodeStyle::comment);
        cursor_ = end;
    }

    void tag() {
        const auto start = cursor_++;
        while (cursor_ < text_.size() && !is_space(text_[cursor_]) && !is_newline(text_[cursor_]) &&
            !std::string_view(",[]{}").contains(text_[cursor_])) ++cursor_;
        mark(start, cursor_, CodeStyle::string);
        if (text_[start] == '!') force_string_ = text_.substr(start, cursor_ - start) == "!!str";
        if (text_[start] == '*') pending_indent_.reset();
    }

    void quoted() {
        const auto start = cursor_;
        const char quote = text_[cursor_++];
        auto last_line = line_start_;
        while (cursor_ < text_.size()) {
            const char byte = text_[cursor_++];
            if (byte == '\\' && quote == '"' && cursor_ < text_.size() && !is_newline(text_[cursor_])) {
                ++cursor_;
            } else if (byte == quote) {
                if (quote != '\'' || cursor_ == text_.size() || text_[cursor_] != quote) break;
                ++cursor_;
            } else if (is_newline(byte)) {
                last_line = cursor_;
            }
        }
        const auto after = skip_space(text_, cursor_);
        const bool key = after < text_.size() && text_[after] == ':';
        mark(start, cursor_, key ? CodeStyle::property : CodeStyle::string);
        if (key) {
            pending_indent_ = key_indent(start);
            cursor_ = after;
            punctuation();
        } else {
            pending_indent_.reset();
            force_string_ = false;
        }
        if (last_line != line_start_) {
            line_start_ = last_line;
            first_content_ = skip_space(text_, last_line);
            sequence_ = false;
        }
    }

    std::size_t key_indent(std::size_t start) const noexcept {
        return (sequence_ ? start : first_content_) - line_start_;
    }

    void plain() {
        const auto start = cursor_;
        while (cursor_ < text_.size() && !is_newline(text_[cursor_])) {
            const char byte = text_[cursor_];
            if ((flow_depth_ && std::string_view(",[]{}").contains(byte)) ||
                (byte == '#' && cursor_ > start && is_space(text_[cursor_ - 1])) || separator(cursor_)) break;
            ++cursor_;
        }
        const auto end = trim_end(text_, start, cursor_);
        if (cursor_ < text_.size() && separator(cursor_)) {
            mark(start, end, CodeStyle::property);
            pending_indent_ = key_indent(start);
            punctuation();
            return;
        }
        const auto style = force_string_ ? CodeStyle::string : value_style(text_.substr(start, end - start));
        mark(start, end, style);
        if (!flow_depth_ && style == CodeStyle::string) {
            const auto indent = first_content_ - line_start_;
            const auto value_indent = pending_indent_.value_or(indent);
            continuation_indent_ = sequence_ ? std::max(indent, value_indent) : value_indent;
        }
        pending_indent_.reset();
        force_string_ = false;
    }

    bool block_scalar() {
        auto end = cursor_ + 1;
        const auto is_chomp = [this](std::size_t at) { return at < text_.size() && (text_[at] == '+' || text_[at] == '-'); };
        const bool has_chomp = is_chomp(end);
        if (has_chomp) ++end;
        const bool has_indent = end < text_.size() && text_[end] >= '1' && text_[end] <= '9';
        if (has_indent) ++end;
        if (!has_chomp && is_chomp(end)) ++end;
        const auto following = skip_space(text_, end);
        if (!whitespace_after(following) && text_[following] != '#') return false;
        mark(cursor_, end, CodeStyle::string);
        const auto indent = first_content_ - line_start_;
        block_indent_ = sequence_ ? std::max(indent, pending_indent_.value_or(indent)) : pending_indent_.value_or(indent);
        pending_indent_.reset();
        force_string_ = false;
        cursor_ = following;
        return true;
    }

    std::size_t cursor_{};
    std::size_t line_start_{};
    std::size_t first_content_{};
    std::size_t flow_depth_{};
    std::optional<std::size_t> continuation_indent_;
    std::optional<std::size_t> pending_indent_;
    std::optional<std::size_t> block_indent_;
    bool force_string_{};
    bool sequence_{};
};

class JsonStyler : private StyleWriter {
public:
    JsonStyler(Scintilla::IDocument& document, std::string_view text, bool comments)
        : StyleWriter(document, text), comments_(comments) {}

    void run() {
        std::size_t cursor = 0;
        while (cursor < text_.size()) {
            if (text_[cursor] == '"') {
                cursor = string_token(cursor);
            } else if (const auto end = comment_end(cursor); end > cursor) {
                mark(cursor, end, CodeStyle::comment);
                cursor = end;
            } else if (json_delimiter(text_[cursor])) {
                ++cursor;
            } else {
                cursor = scalar_token(cursor);
            }
        }
        finish();
    }

private:
    static bool json_delimiter(char byte) noexcept {
        return std::string_view("{}[]:, \t\r\n").contains(byte);
    }

    std::size_t comment_end(std::size_t start) const noexcept {
        if (!comments_ || text_[start] != '/' || start + 1 == text_.size()) return start;
        if (text_[start + 1] == '/') return line_end(start);
        if (text_[start + 1] != '*') return start;
        const auto close = text_.find("*/", start + 2);
        return close == std::string_view::npos ? text_.size() : close + 2;
    }

    bool followed_by_colon(std::size_t start) const noexcept {
        while (start < text_.size()) {
            if (text_[start] == ':') return true;
            if (is_space(text_[start]) || is_newline(text_[start])) {
                ++start;
            } else if (const auto end = comment_end(start); end > start) {
                start = end;
            } else {
                return false;
            }
        }
        return false;
    }

    std::size_t string_token(std::size_t start) {
        auto end = start + 1;
        while (end < text_.size()) {
            const char byte = text_[end++];
            if (byte == '"') break;
            if (byte == '\\' && end < text_.size()) ++end;
        }
        mark(start, end, followed_by_colon(end) ? CodeStyle::property : CodeStyle::string);
        return end;
    }

    std::size_t scalar_token(std::size_t start) {
        auto end = start + 1;
        while (end < text_.size() && !json_delimiter(text_[end]) && text_[end] != '"' && text_[end] != '/') ++end;
        const auto scalar = text_.substr(start, end - start);
        if (scalar == "true" || scalar == "false" || scalar == "null") {
            mark(start, end, CodeStyle::keyword);
        } else if (is_number(scalar)) {
            mark(start, end, CodeStyle::number);
        }
        return end;
    }

    bool comments_;
};

class ConfigurationLexer final : public Lexilla::DefaultLexer {
public:
    explicit ConfigurationLexer(CodeLanguage language) noexcept
        : DefaultLexer(name(language), identifier(language)), language_(language) {}

    void SCI_METHOD Lex(Sci_PositionU, Sci_Position, int, Scintilla::IDocument* document) override try {
        const auto length = static_cast<std::size_t>(document->Length());
        if (!length) return;
        if (length > maximum_highlight_bytes) {
            document->StartStyling(0);
            document->SetStyleFor(document->Length(), 0);
            return;
        }
        // Multi-line values can span the requested range, so style the bounded document in one pass.
        const std::string_view text(document->BufferPointer(), length);
        if (language_ == CodeLanguage::yaml) {
            YamlStyler(*document, text).run();
        } else if (language_ == CodeLanguage::json || language_ == CodeLanguage::jsonc) {
            JsonStyler(*document, text, language_ == CodeLanguage::jsonc).run();
        } else {
            AssignmentStyler(*document, text, language_).run();
        }
    } catch (const std::bad_alloc&) {
        document->SetErrorStatus(SC_STATUS_BADALLOC);
    }

private:
    static const char* name(CodeLanguage language) noexcept {
        using enum CodeLanguage;
        switch (language) {
        case yaml: return "yaml";
        case json: return "json";
        case jsonc: return "jsonc";
        default: return "configuration";
        }
    }

    static int identifier(CodeLanguage language) noexcept {
        using enum CodeLanguage;
        switch (language) {
        case yaml: return SCLEX_YAML;
        case json: case jsonc: return SCLEX_JSON;
        default: return SCLEX_PROPERTIES;
        }
    }

    const CodeLanguage language_;
};

} // namespace

Scintilla::ILexer5* create_configuration_lexer(CodeLanguage language) {
    return new ConfigurationLexer(language);
}

} // namespace easymarkdown::document
