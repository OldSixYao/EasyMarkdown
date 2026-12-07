#pragma once

#include "document/document_file.h"
#include "document/document_formatting.h"

#include <utility>

namespace easymarkdown::document::formatting {

using FormatResult = std::expected<std::string, FormatError>;

inline constexpr std::size_t maximum_utf8_bytes = maximum_file_bytes * 3 / 2;
inline constexpr std::size_t maximum_depth = 512;
inline constexpr std::string_view syntax_whitespace = " \t\r\n";

[[nodiscard]] std::unexpected<FormatError> formatting_limit();
[[nodiscard]] std::unexpected<FormatError> invalid_format(FormatKind kind);
[[nodiscard]] FormatResult format_xml(std::string_view source);

class Output {
public:
    explicit Output(std::size_t input_size) { text_.reserve(input_size); }

    [[nodiscard]] bool append(std::string_view text) {
        if (!can_append(text.size())) {
            return false;
        }
        text_.append(text);
        return true;
    }

    [[nodiscard]] bool new_line(std::size_t depth = 0) {
        const auto spaces = depth * 2;
        if (!can_append(1 + spaces)) {
            return false;
        }
        text_.push_back('\n');
        text_.append(spaces, ' ');
        return true;
    }

    [[nodiscard]] bool exceeded_limit() const noexcept { return exceeded_limit_; }
    [[nodiscard]] std::string take() && { return std::move(text_); }

private:
    [[nodiscard]] bool can_append(std::size_t bytes) noexcept {
        exceeded_limit_ = exceeded_limit_ || bytes > maximum_utf8_bytes - text_.size();
        return !exceeded_limit_;
    }

    std::string text_;
    bool exceeded_limit_{};
};

} // namespace easymarkdown::document::formatting
