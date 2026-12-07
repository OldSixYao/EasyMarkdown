#include "document/code_highlight.h"
#include "document/code_highlight_document.h"

#include <windows.h>

#include <memory>
#include <span>
#include <string>

namespace easymarkdown::document {
namespace {

using enum CodeLanguage;

struct LanguageName {
    std::wstring_view name;
    CodeLanguage language;
};

constexpr LanguageName file_extensions[] {
    {L"md", markdown}, {L"markdown", markdown}, {L"mdown", markdown}, {L"mkd", markdown},
    {L"json", json}, {L"jsonc", jsonc}, {L"xml", xml}, {L"svg", xml}, {L"plist", xml},
    {L"yaml", yaml}, {L"yml", yaml}, {L"toml", toml}, {L"ini", ini},
    {L"conf", configuration}, {L"cfg", configuration}, {L"cnf", configuration},
    {L"env", environment}, {L"properties", properties},
};

constexpr LanguageName fence_aliases[] {
    {L"html", html}, {L"xhtml", html}, {L"htm", html},
    {L"c", cpp}, {L"h", cpp}, {L"cpp", cpp}, {L"c++", cpp}, {L"cxx", cpp}, {L"hpp", cpp},
    {L"csharp", csharp}, {L"cs", csharp}, {L"c#", csharp}, {L"java", java},
    {L"javascript", javascript}, {L"js", javascript}, {L"jsx", javascript}, {L"mjs", javascript},
    {L"typescript", typescript}, {L"ts", typescript}, {L"tsx", typescript}, {L"swift", swift}, {L"go", go},
    {L"python", python}, {L"py", python}, {L"python3", python}, {L"rust", rust}, {L"rs", rust},
    {L"bash", shell}, {L"sh", shell}, {L"shell", shell}, {L"zsh", shell}, {L"shell-session", shell},
    {L"powershell", powershell}, {L"ps1", powershell}, {L"pwsh", powershell},
    {L"sql", sql}, {L"css", css}, {L"lua", lua}, {L"ruby", ruby}, {L"rb", ruby},
};

constexpr wchar_t ascii_lower(wchar_t character) noexcept {
    return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character + (L'a' - L'A')) : character;
}

bool matches_name(std::wstring_view input, std::wstring_view lower) noexcept {
    return std::ranges::equal(input, lower, [](wchar_t left, wchar_t right) { return ascii_lower(left) == right; });
}

CodeLanguage lookup(std::wstring_view name, std::span<const LanguageName> names) noexcept {
    const auto match = std::ranges::find_if(names, [name](const auto& entry) { return matches_name(name, entry.name); });
    return match == names.end() ? plain : match->language;
}

struct ReleaseLexer {
    void operator()(Scintilla::ILexer5* lexer) const noexcept { lexer->Release(); }
};

std::string bounded_utf8(std::wstring_view text) {
    if (text.empty() || text.size() > maximum_highlight_bytes) return {};
    const int units = static_cast<int>(text.size());
    const int capacity = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), units, nullptr, 0, nullptr, nullptr);
    if (capacity <= 0 || static_cast<std::size_t>(capacity) > maximum_highlight_bytes) return {};
    std::string bytes(static_cast<std::size_t>(capacity), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), units, bytes.data(), capacity, nullptr, nullptr)) {
        return {};
    }
    return bytes;
}

std::vector<CodeToken> extract_tokens(const HighlightDocument& source, std::string_view bytes, CodeLanguage language) {
    std::vector<CodeToken> tokens;
    std::size_t unit = 0;
    for (Sci_Position byte = 0; byte < source.Length();) {
        const auto first = static_cast<unsigned char>(bytes[static_cast<std::size_t>(byte)]);
        const auto width = HighlightDocument::character_width(first);
        const std::size_t units = width == 4 ? 2 : 1;
        const auto style = highlight_style(language, static_cast<unsigned char>(source.StyleAt(byte)));
        if (style != CodeStyle::plain) {
            if (!tokens.empty() && tokens.back().style == style && tokens.back().start + tokens.back().length == unit) {
                tokens.back().length += units;
            } else {
                tokens.push_back({unit, units, style});
            }
        }
        unit += units;
        byte += width;
    }
    return tokens;
}

} // namespace

CodeLanguage language_for_path(const std::filesystem::path& path) {
    const auto filename = path.filename().native();
    if (matches_name(filename, L".env") || matches_name(std::wstring_view(filename).substr(0, 5), L".env.")) {
        return environment;
    }
    const auto extension = path.extension().native();
    return extension.size() < 2 ? plain : lookup(std::wstring_view(extension).substr(1), file_extensions);
}

CodeLanguage language_for_fence(std::wstring_view info) noexcept {
    constexpr std::wstring_view whitespace = L" \t\r\n";
    const auto start = info.find_first_not_of(whitespace);
    if (start == std::wstring_view::npos) return plain;
    const auto token = info.substr(start, info.find_first_of(whitespace, start) - start);
    const auto alias = lookup(token, fence_aliases);
    return alias == plain ? lookup(token, file_extensions) : alias;
}

std::vector<CodeToken> highlight_code(std::wstring_view text, CodeLanguage language) {
    if (language == plain) return {};
    const auto bytes = bounded_utf8(text);
    if (bytes.empty()) return {};
    const std::unique_ptr<Scintilla::ILexer5, ReleaseLexer> lexer(create_code_lexer(language));
    if (!lexer) return {};
    HighlightDocument source(bytes);
    lexer->Lex(0, source.Length(), 0, &source);
    return source.ok() ? extract_tokens(source, bytes, language) : std::vector<CodeToken>{};
}

} // namespace easymarkdown::document
