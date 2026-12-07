#pragma once

#include "document/document_file.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::document {

enum class MarkdownCommand {
    heading, paragraph, bold, italic, strikethrough,
    quote, bullet_list, ordered_list, task_list,
    inline_code, code_block, link, image, table, horizontal_rule,
};

enum class MarkdownEditingLanguage { simplified_chinese, traditional_chinese, english };

struct ByteRange {
    std::size_t start{};
    std::size_t length{};
    bool operator==(const ByteRange&) const = default;
};

struct MarkdownEdit {
    ByteRange range;
    std::string replacement;
    ByteRange selection;
};

// Ranges are UTF-8 byte offsets. The returned selection is relative to the resulting document.
[[nodiscard]] MarkdownEdit edit_markdown(MarkdownCommand command, std::string_view text, ByteRange selection,
    int heading_level = 1, std::optional<LineEnding> line_ending = std::nullopt,
    MarkdownEditingLanguage language = MarkdownEditingLanguage::simplified_chinese);

} // namespace easymarkdown::document
