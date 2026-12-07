#pragma once

#include "document/document_formatting.h"
#include "document/markdown_editing.h"

#include <windows.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::editor {

[[nodiscard]] bool apply_markdown(HWND editor, document::MarkdownCommand command, int heading_level,
    std::optional<document::LineEnding> line_ending, document::MarkdownEditingLanguage language);
[[nodiscard]] std::expected<bool, document::FormatError> apply_formatted_text(HWND editor,
    std::string_view source_snapshot, std::string_view formatted, std::string_view before_compact,
    std::string_view after_compact);
[[nodiscard]] bool replace_selected(HWND editor, const std::string& query, std::string_view replacement);
[[nodiscard]] std::expected<std::size_t, document::FormatError> replace_all(HWND editor, const std::string& query,
    std::string_view replacement);

} // namespace easymarkdown::editor
