#include "document/code_highlight.h"

#include <ILexer.h>
#include <SciLexer.h>
#include <LexerModule.h>

#include <array>
#include <initializer_list>
#include <memory>

extern const Lexilla::LexerModule lmBash, lmCPP, lmCss, lmHTML, lmLua, lmMarkdown, lmPowerShell;
extern const Lexilla::LexerModule lmPython, lmRuby, lmRust, lmSQL, lmTOML, lmXML;

namespace easymarkdown::document {

Scintilla::ILexer5* create_configuration_lexer(CodeLanguage language);

namespace {

using LexerModule = Lexilla::LexerModule;
using enum CodeStyle;
using Styles = std::array<CodeStyle, 256>;

struct StyleGroup {
    CodeStyle style;
    std::initializer_list<unsigned> ids;
};

constexpr Styles classify(std::initializer_list<StyleGroup> groups) {
    Styles styles{};
    for (const auto& [style, ids] : groups) {
        for (const auto id : ids) styles[id] = style;
    }
    return styles;
}

constexpr auto cpp_styles = classify({
    {comment, {SCE_C_COMMENT, SCE_C_COMMENTLINE, SCE_C_COMMENTDOC, SCE_C_COMMENTLINEDOC,
        SCE_C_PREPROCESSORCOMMENT, SCE_C_PREPROCESSORCOMMENTDOC, SCE_C_TASKMARKER, SCE_C_COMMENTDOCKEYWORD}},
    {keyword, {SCE_C_WORD, SCE_C_WORD2, SCE_C_PREPROCESSOR, SCE_C_GLOBALCLASS}},
    {string, {SCE_C_STRING, SCE_C_CHARACTER, SCE_C_VERBATIM, SCE_C_REGEX, SCE_C_STRINGRAW,
        SCE_C_TRIPLEVERBATIM, SCE_C_HASHQUOTEDSTRING, SCE_C_ESCAPESEQUENCE}},
    {number, {SCE_C_NUMBER, SCE_C_USERLITERAL}}, {punctuation, {SCE_C_OPERATOR}},
    {error, {SCE_C_STRINGEOL, SCE_C_COMMENTDOCKEYWORDERROR}},
});
constexpr auto markdown_styles = classify({
    {markup, {SCE_MARKDOWN_HEADER1, SCE_MARKDOWN_HEADER2, SCE_MARKDOWN_HEADER3, SCE_MARKDOWN_HEADER4,
        SCE_MARKDOWN_HEADER5, SCE_MARKDOWN_HEADER6, SCE_MARKDOWN_HRULE, SCE_MARKDOWN_BLOCKQUOTE,
        SCE_MARKDOWN_ULIST_ITEM, SCE_MARKDOWN_OLIST_ITEM, SCE_MARKDOWN_PRECHAR, SCE_MARKDOWN_FRONT_MARK}},
    {keyword, {SCE_MARKDOWN_STRONG1, SCE_MARKDOWN_STRONG2, SCE_MARKDOWN_EM1, SCE_MARKDOWN_EM2, SCE_MARKDOWN_STRIKEOUT}},
    {string, {SCE_MARKDOWN_CODE, SCE_MARKDOWN_CODE2, SCE_MARKDOWN_CODEBK}},
    {property, {SCE_MARKDOWN_LINK, SCE_MARKDOWN_FRONT_KEY}},
});
constexpr auto html_styles = classify({
    {markup, {SCE_H_TAG, SCE_H_TAGUNKNOWN, SCE_H_TAGEND, SCE_H_OTHER, SCE_H_XMLSTART, SCE_H_XMLEND,
        SCE_H_QUESTION, SCE_H_SGML_COMMAND, SCE_H_SGML_SPECIAL, SCE_HJ_START}},
    {property, {SCE_H_ATTRIBUTE, SCE_H_ATTRIBUTEUNKNOWN, SCE_H_SGML_1ST_PARAM}},
    {number, {SCE_H_NUMBER, SCE_HJ_NUMBER}},
    {string, {SCE_H_DOUBLESTRING, SCE_H_SINGLESTRING, SCE_H_VALUE, SCE_H_ENTITY, SCE_H_CDATA, SCE_H_SGML_DOUBLESTRING,
        SCE_H_SGML_SIMPLESTRING, SCE_H_SGML_ENTITY, SCE_HJ_DOUBLESTRING, SCE_HJ_SINGLESTRING, SCE_HJ_TEMPLATELITERAL}},
    {comment, {SCE_H_COMMENT, SCE_H_SGML_COMMENT, SCE_H_SGML_1ST_PARAM_COMMENT, SCE_H_XCCOMMENT,
        SCE_HJ_COMMENT, SCE_HJ_COMMENTDOC, SCE_HJ_COMMENTLINE}},
    {keyword, {SCE_HJ_KEYWORD}}, {error, {SCE_H_SGML_ERROR, SCE_HJ_STRINGEOL}},
});
constexpr auto xml_styles = [] {
    auto result = html_styles;
    result[SCE_H_DEFAULT] = string;
    return result;
}();
constexpr auto toml_styles = classify({
    {comment, {SCE_TOML_COMMENT}}, {property, {SCE_TOML_KEY, SCE_TOML_TABLE}}, {keyword, {SCE_TOML_KEYWORD}},
    {number, {SCE_TOML_NUMBER}}, {punctuation, {SCE_TOML_OPERATOR}},
    {string, {SCE_TOML_STRING_SQ, SCE_TOML_STRING_DQ, SCE_TOML_TRIPLE_STRING_SQ,
        SCE_TOML_TRIPLE_STRING_DQ, SCE_TOML_ESCAPECHAR, SCE_TOML_DATETIME}}, {error, {SCE_TOML_ERROR, SCE_TOML_STRINGEOL}},
});
constexpr auto python_styles = classify({
    {comment, {SCE_P_COMMENTLINE, SCE_P_COMMENTBLOCK}}, {number, {SCE_P_NUMBER}}, {keyword, {SCE_P_WORD, SCE_P_WORD2}},
    {property, {SCE_P_CLASSNAME, SCE_P_DEFNAME, SCE_P_DECORATOR}}, {punctuation, {SCE_P_OPERATOR}},
    {string, {SCE_P_STRING, SCE_P_CHARACTER, SCE_P_TRIPLE, SCE_P_TRIPLEDOUBLE,
        SCE_P_FSTRING, SCE_P_FCHARACTER, SCE_P_FTRIPLE, SCE_P_FTRIPLEDOUBLE}}, {error, {SCE_P_STRINGEOL}},
});
constexpr auto rust_styles = classify({
    {comment, {SCE_RUST_COMMENTBLOCK, SCE_RUST_COMMENTLINE, SCE_RUST_COMMENTBLOCKDOC, SCE_RUST_COMMENTLINEDOC}},
    {keyword, {SCE_RUST_WORD, SCE_RUST_WORD2, SCE_RUST_MACRO}}, {number, {SCE_RUST_NUMBER}},
    {string, {SCE_RUST_STRING, SCE_RUST_STRINGR, SCE_RUST_CHARACTER, SCE_RUST_BYTESTRING,
        SCE_RUST_BYTESTRINGR, SCE_RUST_BYTECHARACTER, SCE_RUST_CSTRING, SCE_RUST_CSTRINGR}},
    {property, {SCE_RUST_LIFETIME}}, {punctuation, {SCE_RUST_OPERATOR}}, {error, {SCE_RUST_LEXERROR}},
});
constexpr auto shell_styles = classify({
    {comment, {SCE_SH_COMMENTLINE}}, {number, {SCE_SH_NUMBER}}, {keyword, {SCE_SH_WORD}},
    {string, {SCE_SH_STRING, SCE_SH_CHARACTER, SCE_SH_HERE_DELIM, SCE_SH_HERE_Q}},
    {property, {SCE_SH_SCALAR, SCE_SH_PARAM, SCE_SH_BACKTICKS}}, {punctuation, {SCE_SH_OPERATOR}}, {error, {SCE_SH_ERROR}},
});
constexpr auto powershell_styles = classify({
    {comment, {SCE_POWERSHELL_COMMENT, SCE_POWERSHELL_COMMENTSTREAM, SCE_POWERSHELL_COMMENTDOCKEYWORD}},
    {number, {SCE_POWERSHELL_NUMBER}}, {property, {SCE_POWERSHELL_VARIABLE}}, {punctuation, {SCE_POWERSHELL_OPERATOR}},
    {keyword, {SCE_POWERSHELL_KEYWORD, SCE_POWERSHELL_ALIAS, SCE_POWERSHELL_CMDLET, SCE_POWERSHELL_FUNCTION}},
    {string, {SCE_POWERSHELL_STRING, SCE_POWERSHELL_CHARACTER, SCE_POWERSHELL_HERE_STRING, SCE_POWERSHELL_HERE_CHARACTER}},
});
constexpr auto sql_styles = classify({
    {comment, {SCE_SQL_COMMENT, SCE_SQL_COMMENTLINE, SCE_SQL_COMMENTDOC, SCE_SQL_COMMENTLINEDOC, SCE_SQL_COMMENTDOCKEYWORD}},
    {number, {SCE_SQL_NUMBER}}, {keyword, {SCE_SQL_WORD, SCE_SQL_WORD2}},
    {string, {SCE_SQL_STRING, SCE_SQL_CHARACTER, SCE_SQL_QOPERATOR}},
    {property, {SCE_SQL_QUOTEDIDENTIFIER}}, {punctuation, {SCE_SQL_OPERATOR}},
});
constexpr auto css_styles = classify({
    {comment, {SCE_CSS_COMMENT}}, {property, {SCE_CSS_IDENTIFIER, SCE_CSS_IDENTIFIER2, SCE_CSS_IDENTIFIER3,
        SCE_CSS_EXTENDED_IDENTIFIER, SCE_CSS_UNKNOWN_IDENTIFIER, SCE_CSS_VARIABLE}},
    {markup, {SCE_CSS_TAG, SCE_CSS_CLASS, SCE_CSS_ID, SCE_CSS_ATTRIBUTE, SCE_CSS_PSEUDOCLASS, SCE_CSS_PSEUDOELEMENT}},
    {keyword, {SCE_CSS_IMPORTANT, SCE_CSS_DIRECTIVE, SCE_CSS_GROUP_RULE}},
    {string, {SCE_CSS_VALUE, SCE_CSS_DOUBLESTRING, SCE_CSS_SINGLESTRING}}, {punctuation, {SCE_CSS_OPERATOR}},
});
constexpr auto lua_styles = classify({
    {comment, {SCE_LUA_COMMENT, SCE_LUA_COMMENTLINE, SCE_LUA_COMMENTDOC}}, {number, {SCE_LUA_NUMBER}},
    {keyword, {SCE_LUA_WORD, SCE_LUA_WORD2}}, {string, {SCE_LUA_STRING, SCE_LUA_CHARACTER, SCE_LUA_LITERALSTRING}},
    {property, {SCE_LUA_LABEL}}, {punctuation, {SCE_LUA_OPERATOR}}, {error, {SCE_LUA_STRINGEOL}},
});
constexpr auto ruby_styles = classify({
    {comment, {SCE_RB_COMMENTLINE, SCE_RB_POD}}, {number, {SCE_RB_NUMBER}}, {keyword, {SCE_RB_WORD}},
    {property, {SCE_RB_CLASSNAME, SCE_RB_DEFNAME, SCE_RB_GLOBAL, SCE_RB_SYMBOL, SCE_RB_INSTANCE_VAR, SCE_RB_CLASS_VAR}},
    {string, {SCE_RB_STRING, SCE_RB_CHARACTER, SCE_RB_REGEX, SCE_RB_BACKTICKS, SCE_RB_HERE_DELIM,
        SCE_RB_HERE_Q, SCE_RB_HERE_QQ, SCE_RB_HERE_QX, SCE_RB_STRING_Q, SCE_RB_STRING_QQ, SCE_RB_STRING_QX,
        SCE_RB_STRING_QR, SCE_RB_STRING_QW, SCE_RB_STRING_W, SCE_RB_STRING_I, SCE_RB_STRING_QI, SCE_RB_STRING_QS}},
    {punctuation, {SCE_RB_OPERATOR}}, {error, {SCE_RB_ERROR}},
});

struct LanguageRules {
    const LexerModule* module;
    const Styles* styles;
    const char* keywords{};
};

constexpr char js_keywords[] =
    "async await break case catch class const continue debugger default delete do else enum export extends false finally "
    "for function if implements import in instanceof interface let new null of package private protected public return "
    "static super switch this throw true try typeof undefined var void while with yield";
constexpr char ts_keywords[] =
    "abstract any as asserts async await bigint boolean break case catch class const constructor continue debugger "
    "declare default delete do else enum export extends false finally for from function get global if implements import "
    "in infer instanceof interface is keyof let module namespace never new null number object of out override private "
    "protected public readonly require return satisfies set static string super switch symbol this throw true try type "
    "typeof undefined unique unknown var void while with yield";

LanguageRules language_rules(CodeLanguage language) noexcept {
    using enum CodeLanguage;
    switch (language) {
    case markdown: return {&lmMarkdown, &markdown_styles};
    case xml: return {&lmXML, &xml_styles};
    case html: return {&lmHTML, &html_styles};
    case toml: return {&lmTOML, &toml_styles, "false true inf nan"};
    case cpp: return {&lmCPP, &cpp_styles,
        "alignas alignof and asm auto bool break case char char8_t char16_t char32_t class concept const constexpr consteval "
        "constinit const_cast continue co_await co_return co_yield decltype default delete do double dynamic_cast else enum "
        "explicit export extern false float for friend goto if inline int long mutable namespace new noexcept not nullptr "
        "operator or private protected public register reinterpret_cast requires return short signed sizeof static static_assert "
        "static_cast struct switch template this thread_local throw true try typedef typeid typename union unsigned using "
        "virtual void volatile wchar_t while xor"};
    case csharp: return {&lmCPP, &cpp_styles,
        "abstract as async await base bool break byte case catch char checked class const continue decimal default delegate do "
        "double else enum event explicit extern false finally fixed float for foreach goto if implicit in int interface internal "
        "is lock long namespace new null object operator out override params private protected public readonly record ref return "
        "sbyte sealed short sizeof stackalloc static string struct switch this throw true try typeof uint ulong unchecked unsafe "
        "ushort using var virtual void volatile while with yield"};
    case java: return {&lmCPP, &cpp_styles,
        "abstract assert boolean break byte case catch char class const continue default do double else enum exports extends false "
        "final finally float for goto if implements import instanceof int interface long module native new null package permits "
        "private protected public record requires return sealed short static super switch synchronized this throw throws transient "
        "true try var void volatile while yield"};
    case javascript: return {&lmCPP, &cpp_styles, js_keywords};
    case typescript: return {&lmCPP, &cpp_styles, ts_keywords};
    case swift: return {&lmCPP, &cpp_styles,
        "actor any as async await break case catch class continue default defer deinit do else enum extension fallthrough false "
        "fileprivate for func guard if import in init inout internal is let nil nonisolated open operator override private protocol "
        "public repeat rethrows return self Self some static struct subscript super switch throw throws true try typealias var where while"};
    case go: return {&lmCPP, &cpp_styles,
        "break case chan const continue default defer else fallthrough false for func go goto if import interface map nil package "
        "range return select struct switch true type var"};
    case python: return {&lmPython, &python_styles,
        "and as assert async await break case class continue def del elif else except False finally for from global if import in "
        "is lambda match None nonlocal not or pass raise return True try type while with yield"};
    case rust: return {&lmRust, &rust_styles,
        "as async await break const continue crate dyn else enum extern false fn for gen if impl in let loop match mod move mut "
        "pub ref return self Self static struct super trait true type unsafe use where while"};
    case shell: return {&lmBash, &shell_styles,
        "alias break case cd command continue declare do done echo elif else esac eval exec exit export fi for function if in "
        "local printf read return select set shift source test then time trap typeset umask unset until wait while"};
    case powershell: return {&lmPowerShell, &powershell_styles,
        "begin break catch class continue data do dynamicparam else elseif end enum exit filter finally for foreach from function "
        "if in param process return switch throw trap try until using var while workflow"};
    case sql: return {&lmSQL, &sql_styles,
        "all alter and any as asc begin between by case check commit create cross default delete desc distinct drop else end "
        "exists false fetch foreign from full grant group having in index inner insert into is join key left like limit not null "
        "offset on or order outer primary references right rollback select set table then true union unique update values view when where with"};
    case css: return {&lmCss, &css_styles};
    case lua: return {&lmLua, &lua_styles,
        "and break do else elseif end false for function goto if in local nil not or repeat return then true until while"};
    case ruby: return {&lmRuby, &ruby_styles,
        "alias and begin break case class def defined do else elsif end ensure false for if in module next nil not or redo rescue "
        "retry return self super then true undef unless until when while yield"};
    default: return {};
    }
}

bool configuration_language(CodeLanguage language) noexcept {
    using enum CodeLanguage;
    return language == ini || language == configuration || language == environment || language == properties ||
        language == yaml || language == json || language == jsonc;
}

void configure_lexer(Scintilla::ILexer5& lexer, CodeLanguage language, const LanguageRules& rules) {
    using enum CodeLanguage;
    if (rules.keywords) lexer.WordListSet(0, rules.keywords);
    if (rules.module == &lmCPP) {
        lexer.PropertySet("lexer.cpp.track.preprocessor", "0");
        lexer.PropertySet("lexer.cpp.update.preprocessor", "0");
        if (language != cpp && language != csharp) {
            lexer.PropertySet("lexer.cpp.enable.preprocessor", "0");
            lexer.PropertySet("lexer.cpp.digit.separator", "_");
        }
        if (language == javascript || language == typescript || language == go) {
            lexer.PropertySet("lexer.cpp.backquoted.strings", language == go ? "1" : "2");
        }
        if (language == java || language == swift || language == csharp) {
            lexer.PropertySet("lexer.cpp.triplequoted.strings", "1");
        }
        if (language == swift) lexer.PropertySet("lexer.cpp.hashquoted.strings", "1");
        if (language != csharp) lexer.PropertySet("lexer.cpp.verbatim.strings.allow.escapes", "1");
    }
    if (language == html) lexer.WordListSet(1, js_keywords);
}

} // namespace

CodeStyle highlight_style(CodeLanguage language, unsigned style) noexcept {
    if (configuration_language(language)) {
        return style <= static_cast<unsigned>(CodeStyle::error) ? static_cast<CodeStyle>(style) : plain;
    }
    const auto* table = language_rules(language).styles;
    return table && style < table->size() ? (*table)[style] : plain;
}

Scintilla::ILexer5* create_code_lexer(CodeLanguage language) {
    if (configuration_language(language)) return create_configuration_lexer(language);
    const auto rules = language_rules(language);
    if (!rules.module) return nullptr;
    const auto release = [](Scintilla::ILexer5* lexer) { lexer->Release(); };
    std::unique_ptr<Scintilla::ILexer5, decltype(release)> lexer(rules.module->Create(), release);
    if (lexer) configure_lexer(*lexer, language, rules);
    return lexer.release();
}

} // namespace easymarkdown::document
