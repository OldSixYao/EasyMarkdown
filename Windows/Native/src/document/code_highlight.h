#pragma once

#include <cstddef>
#include <filesystem>
#include <string_view>
#include <vector>

namespace Scintilla {
class ILexer5;
}

namespace easymarkdown::document {

enum class CodeLanguage {
    plain, markdown, json, jsonc, xml, html, yaml, toml, ini, configuration, environment, properties,
    cpp, csharp, java, javascript, typescript, swift, python, rust, shell, powershell, sql, css, lua, ruby, go,
};

enum class CodeStyle { plain, comment, keyword, string, number, property, markup, punctuation, error };

struct CodeToken {
    std::size_t start{};
    std::size_t length{};
    CodeStyle style{};
    bool operator==(const CodeToken&) const = default;
};

inline constexpr std::size_t maximum_highlight_bytes = 200'000;

[[nodiscard]] CodeLanguage language_for_path(const std::filesystem::path& path);
[[nodiscard]] CodeLanguage language_for_fence(std::wstring_view info) noexcept;
[[nodiscard]] CodeStyle highlight_style(CodeLanguage language, unsigned lexilla_style) noexcept;

// Transfers the lexer to Scintilla with SCI_SETILEXER, or calls Release() when unused.
[[nodiscard]] Scintilla::ILexer5* create_code_lexer(CodeLanguage language);

// Returns non-default style runs in UTF-16 code units.
[[nodiscard]] std::vector<CodeToken> highlight_code(std::wstring_view text, CodeLanguage language);

} // namespace easymarkdown::document
