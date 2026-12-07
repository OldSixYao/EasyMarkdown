#include "document/document_formatting_impl.h"
#include "platform/localization.h"

#include <windows.h>

#include <algorithm>

namespace easymarkdown::document {
namespace formatting {
namespace {

constexpr bool is_digit(char character) noexcept {
    return character >= '0' && character <= '9';
}

constexpr int hex_digit(char character) noexcept {
    if (is_digit(character)) {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

class JsonFormatter {
public:
    explicit JsonFormatter(std::string_view source) : source_(source), output_(source.size()) {}

    [[nodiscard]] FormatResult format() {
        if (value(0)) {
            skip_whitespace();
            if (position_ == source_.size() && output_.new_line()) {
                return std::move(output_).take();
            }
        }
        if (output_.exceeded_limit() || exceeded_depth_) {
            return formatting_limit();
        }
        return invalid_format(FormatKind::json);
    }

private:
    [[nodiscard]] char peek() const noexcept {
        return position_ < source_.size() ? source_[position_] : '\0';
    }

    void skip_whitespace() noexcept {
        const auto next = source_.find_first_not_of(syntax_whitespace, position_);
        position_ = next == std::string_view::npos ? source_.size() : next;
    }

    [[nodiscard]] bool consume(char token) noexcept {
        if (peek() != token) {
            return false;
        }
        ++position_;
        return true;
    }

    [[nodiscard]] bool value(std::size_t depth) {
        skip_whitespace();
        switch (peek()) {
        case '{': return container(depth, '{', '}');
        case '[': return container(depth, '[', ']');
        case '"': return string();
        case 't': return literal("true");
        case 'f': return literal("false");
        case 'n': return literal("null");
        default: return number();
        }
    }

    [[nodiscard]] bool literal(std::string_view text) {
        if (!source_.substr(position_).starts_with(text)) {
            return false;
        }
        position_ += text.size();
        return output_.append(text);
    }

    [[nodiscard]] bool container(std::size_t depth, char open, char close) {
        if (depth >= maximum_depth) {
            exceeded_depth_ = true;
            return false;
        }
        ++position_;
        skip_whitespace();
        if (!output_.append(std::string_view(&open, 1))) {
            return false;
        }
        if (consume(close)) {
            return output_.append(std::string_view(&close, 1));
        }
        while (true) {
            if (!output_.new_line(depth + 1) || (open == '{' && !member_name()) || !value(depth + 1)) {
                return false;
            }
            skip_whitespace();
            if (consume(close)) {
                return output_.new_line(depth) && output_.append(std::string_view(&close, 1));
            }
            if (!consume(',') || !output_.append(",")) {
                return false;
            }
            skip_whitespace();
        }
    }

    [[nodiscard]] bool member_name() {
        if (!string()) {
            return false;
        }
        skip_whitespace();
        return consume(':') && output_.append(" : ");
    }

    [[nodiscard]] bool digits() noexcept {
        const auto start = position_;
        while (is_digit(peek())) {
            ++position_;
        }
        return start != position_;
    }

    [[nodiscard]] bool number() {
        const auto start = position_;
        static_cast<void>(consume('-'));
        if (!consume('0') && !digits()) {
            return false;
        }
        if (consume('.') && !digits()) {
            return false;
        }
        if (consume('e') || consume('E')) {
            if (peek() == '+' || peek() == '-') {
                ++position_;
            }
            if (!digits()) {
                return false;
            }
        }
        return output_.append(source_.substr(start, position_ - start));
    }

    [[nodiscard]] std::optional<unsigned> unicode_unit() noexcept {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const auto digit = hex_digit(peek());
            if (digit < 0) {
                return std::nullopt;
            }
            ++position_;
            value = value * 16 + static_cast<unsigned>(digit);
        }
        return value;
    }

    [[nodiscard]] bool unicode_escape() noexcept {
        const auto first = unicode_unit();
        if (!first || (*first >= 0xdc00 && *first <= 0xdfff)) {
            return false;
        }
        if (*first < 0xd800 || *first > 0xdbff) {
            return true;
        }
        if (!consume('\\') || !consume('u')) {
            return false;
        }
        const auto second = unicode_unit();
        return second && *second >= 0xdc00 && *second <= 0xdfff;
    }

    [[nodiscard]] bool string() {
        auto start = position_;
        if (!consume('"')) {
            return false;
        }
        while (position_ < source_.size()) {
            const auto character = source_[position_++];
            if (character == '"') {
                return output_.append(source_.substr(start, position_ - start));
            }
            if (static_cast<unsigned char>(character) < 0x20) {
                return false;
            }
            if (character == '\\' && !escape(start)) {
                return false;
            }
        }
        return false;
    }

    [[nodiscard]] bool escape(std::size_t& start) {
        if (position_ == source_.size()) {
            return false;
        }
        const auto character = source_[position_++];
        if (character == 'u') {
            return unicode_escape();
        }
        if (character != '/') {
            return std::string_view("\"\\bfnrt").contains(character);
        }
        const auto prefix = source_.substr(start, position_ - start - 2);
        start = position_;
        return output_.append(prefix) && output_.append("/");
    }

    std::string_view source_;
    Output output_;
    std::size_t position_{};
    bool exceeded_depth_{};
};

} // namespace

std::unexpected<FormatError> formatting_limit() {
    return std::unexpected(FormatError{platform::tr(L"文档层级过深或格式化结果超出大小限制，原文已保留。")});
}

std::unexpected<FormatError> invalid_format(FormatKind kind) {
    return std::unexpected(FormatError{platform::tr(kind == FormatKind::json ? L"JSON 格式无效，原文已保留。" :
        L"XML 格式无效，原文已保留。")});
}

} // namespace formatting

std::optional<FormatKind> formatting_kind(const std::filesystem::path& path) {
    auto extension = path.extension().native();
    std::ranges::transform(extension, extension.begin(), [](wchar_t character) {
        return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character + L'a' - L'A') : character;
    });
    if (extension == L".json") {
        return FormatKind::json;
    }
    if (extension == L".xml" || extension == L".svg" || extension == L".plist") {
        return FormatKind::xml;
    }
    return std::nullopt;
}

formatting::FormatResult format_document(std::string_view source, FormatKind kind) {
    constexpr std::string_view utf8_bom = "\xef\xbb\xbf";
    if (source.size() > formatting::maximum_utf8_bytes) {
        return formatting::formatting_limit();
    }
    if (source.starts_with(utf8_bom)) {
        source.remove_prefix(utf8_bom.size());
    }
    if (source.empty() || source.find('\0') != std::string_view::npos ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source.data(),
            static_cast<int>(source.size()), nullptr, 0) == 0) {
        return formatting::invalid_format(kind);
    }
    return kind == FormatKind::json ? formatting::JsonFormatter(source).format() : formatting::format_xml(source);
}

} // namespace easymarkdown::document
