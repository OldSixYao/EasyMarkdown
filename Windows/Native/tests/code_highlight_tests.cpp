#include "document/code_highlight.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using easymarkdown::document::CodeLanguage;
using easymarkdown::document::CodeStyle;
using easymarkdown::document::CodeToken;
using easymarkdown::document::highlight_code;
using easymarkdown::document::language_for_fence;
using easymarkdown::document::language_for_path;

void expect(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void expect_style(std::wstring_view text, CodeLanguage language, std::wstring_view sample,
    CodeStyle style, const char* message) {
    const auto position = text.find(sample);
    expect(position != std::wstring_view::npos, "Missing highlight fixture");
    const auto tokens = highlight_code(text, language);
    for (std::size_t unit = position; unit < position + sample.size(); ++unit) {
        const auto token = std::ranges::find_if(tokens, [unit](const CodeToken& current) {
            return current.start <= unit && unit - current.start < current.length;
        });
        const auto actual = token == tokens.end() ? CodeStyle::plain : token->style;
        expect(actual == style, message);
    }
}

void test_languages() {
    expect(language_for_path(L".env.LOCAL") == CodeLanguage::environment, "Hidden environment file");
    expect(language_for_path(L"部署.YML") == CodeLanguage::yaml, "Case-insensitive file extension");
    expect(language_for_path(L"settings.JSONC") == CodeLanguage::jsonc, "JSON with comments");
    expect(language_for_path(L"Info.plist") == CodeLanguage::xml, "Property list in XML");
    expect(language_for_path(L"diagram.SVG") == CodeLanguage::xml, "SVG in XML");
    expect(language_for_path(L"layout.CNF") == CodeLanguage::configuration, "Configuration aliases");
    expect(language_for_path(L"names.Properties") == CodeLanguage::properties, "Java properties");
    expect(language_for_path(L"doc.mdown") == CodeLanguage::markdown, "Markdown aliases");
    expect(language_for_path(L"notes.txt") == CodeLanguage::plain, "Plain text file");
    expect(language_for_fence(L" C++ demo.cpp") == CodeLanguage::cpp, "Fence alias with options");
    expect(language_for_fence(L"\tJS") == CodeLanguage::javascript, "Case-insensitive fence alias");
    expect(language_for_fence(L"C#") == CodeLanguage::csharp, "C# alias");
    expect(language_for_fence(L"shell-session") == CodeLanguage::shell, "Shell alias");
    expect(language_for_fence(L"unknown") == CodeLanguage::plain, "Unknown fence language");
}

void test_unicode_json_and_xml() {
    using enum CodeStyle;
    const std::wstring_view json = L"{\r\n\"标题😀\": \"# 字符\", // 注释\r\n\"n\": 42, \"b\": true\r\n}";
    expect_style(json, CodeLanguage::jsonc, L"\"标题😀\"", property, "JSON property with emoji");
    expect_style(json, CodeLanguage::jsonc, L"# 字符", string, "String must not be a comment");
    expect_style(json, CodeLanguage::jsonc, L"// 注释", comment, "JSONC comment");
    expect_style(json, CodeLanguage::jsonc, L"42", number, "JSON number after Unicode and CRLF");
    expect_style(json, CodeLanguage::jsonc, L"true", keyword, "JSON keyword");
    const std::wstring_view jsonc = L"{\"键\\\"名\" /* comment */ // field\r\n : \"内容\", \"missingEnd\": \"first \\";
    expect_style(jsonc, CodeLanguage::jsonc, L"\"键\\\"名\"", property, "JSONC field across comments and CRLF");
    expect_style(jsonc, CodeLanguage::jsonc, L"/* comment */", comment, "JSONC block comment between field and value");
    expect_style(jsonc, CodeLanguage::jsonc, L"first \\", string, "Incomplete JSON string remains a string");
    const std::wstring_view xml = L"<entry key=\"值😀\">ordinary 42 text<!-- note --></entry>";
    expect_style(xml, CodeLanguage::xml, L"entry", markup, "XML tag");
    expect_style(xml, CodeLanguage::xml, L"key", property, "XML attribute");
    expect_style(xml, CodeLanguage::xml, L"值😀", string, "XML attribute value");
    expect_style(xml, CodeLanguage::xml, L"ordinary 42 text", string, "XML character data remains a whole value");
    expect_style(xml, CodeLanguage::xml, L"<!-- note -->", comment, "XML comment");
    expect_style(L"<entry><![CDATA[raw <tag> true 42]]></entry>", CodeLanguage::xml,
        L"raw <tag> true 42", string, "XML CDATA must not be reinterpreted");
}

void test_configuration() {
    using enum CodeStyle;
    const std::wstring_view ini = L"[section]\r\nport = 8443 ; port\r\nname = \"# inside\" # outside";
    expect_style(ini, CodeLanguage::ini, L"[section]", property, "INI section name");
    expect_style(ini, CodeLanguage::ini, L"8443", number, "INI numeric value");
    expect_style(ini, CodeLanguage::ini, L"# inside", string, "Hash inside a quoted value");
    expect_style(ini, CodeLanguage::ini, L"# outside", comment, "INI inline comment");
    const std::wstring_view env = L"export ROOT=/srv/app\r\nTOKEN=\"第一行\r\nsecond # line\" # note\r\nFLAG=true";
    expect_style(env, CodeLanguage::environment, L"ROOT", property, "Exported env key");
    expect_style(env, CodeLanguage::environment, L"second # line", string, "Multi-line env quote");
    expect_style(env, CodeLanguage::environment, L"# note", comment, "Env comment after quote");
    expect_style(env, CodeLanguage::environment, L"/srv/app", string, "Unquoted environment path");
    const std::wstring_view properties = L"escaped\\:key answer \\\r\n    # continued\r\n! comment";
    expect_style(properties, CodeLanguage::properties, L"escaped\\:key", property, "Escaped property separator");
    expect_style(properties, CodeLanguage::properties, L"# continued", string, "Properties continuation is data");
    expect_style(properties, CodeLanguage::properties, L"! comment", comment, "Properties comment");
    const std::wstring_view conf = L"port: 8443\r\n! comment\r\nbind = 192.0.2.1/24";
    expect_style(conf, CodeLanguage::configuration, L"port", property, "Configuration key");
    expect_style(conf, CodeLanguage::configuration, L"8443", number, "Configuration number");
    expect_style(conf, CodeLanguage::configuration, L"192.0.2.1/24", string, "Address stays intact");
    expect_style(conf, CodeLanguage::configuration, L"! comment", comment, "Configuration comment");
}

void test_yaml_and_toml() {
    using enum CodeStyle;
    const std::wstring_view yaml = L"name: demo\r\nenabled: true\r\ncount: 12\r\n# note";
    expect_style(yaml, CodeLanguage::yaml, L"name", property, "YAML property");
    expect_style(yaml, CodeLanguage::yaml, L"true", keyword, "YAML boolean");
    expect_style(yaml, CodeLanguage::yaml, L"12", number, "YAML number");
    expect_style(yaml, CodeLanguage::yaml, L"# note", comment, "YAML comment");
    const std::wstring_view complex = L"网址: https://example.com:8443/#part\r\n"
        L"flow: {enabled: false, \"ratio\": -2.6e+10, ip: 192.0.2.1}\r\n"
        L"script:\r\n  - \"block\": |- # header\r\n      # literal 42\r\n    name: 'it''s a value'\r\n"
        L"message: hello true 42\r\n  with true 42 and key: value\r\nflag: !!str 123\r\n";
    expect_style(complex, CodeLanguage::yaml, L"https://example.com:8443/#part", string, "YAML URL is one value");
    expect_style(complex, CodeLanguage::yaml, L"\"ratio\"", property, "YAML flow quoted key");
    expect_style(complex, CodeLanguage::yaml, L"-2.6e+10", number, "YAML exponent in a flow mapping");
    expect_style(complex, CodeLanguage::yaml, L"192.0.2.1", string, "YAML address is not a number");
    expect_style(complex, CodeLanguage::yaml, L"# header", comment, "YAML block header comment");
    expect_style(complex, CodeLanguage::yaml, L"      # literal 42\r\n", string, "YAML block scalar body");
    expect_style(complex, CodeLanguage::yaml, L"name", property, "YAML resumes after a sequence block scalar");
    expect_style(complex, CodeLanguage::yaml, L"'it''s a value'", string, "YAML quoted apostrophe");
    expect_style(complex, CodeLanguage::yaml, L"with true 42 and key: value", string, "YAML continued plain scalar");
    expect_style(complex, CodeLanguage::yaml, L"123", string, "YAML explicit string type");
    const std::wstring_view toml = L"[notes]\nname = \"a # string\"\ntries = 17\nuse = false # note";
    expect_style(toml, CodeLanguage::toml, L"name", property, "TOML property");
    expect_style(toml, CodeLanguage::toml, L"# string", string, "TOML comment inside string");
    expect_style(toml, CodeLanguage::toml, L"17", number, "TOML number");
    expect_style(toml, CodeLanguage::toml, L"false", keyword, "TOML keyword");
    expect_style(L"time = 2026-11-09T07:32:00Z", CodeLanguage::toml,
        L"2026-11-09T07:32:00Z", string, "TOML timestamp is one value");
}

void test_fenced_languages() {
    using enum CodeStyle;
    expect_style(L"def f():\n    return 3", CodeLanguage::python, L"return", keyword, "Python keyword");
    expect_style(L"int count = 10;", CodeLanguage::cpp, L"int", keyword, "C++ keyword");
    expect_style(L"const text = `中文 ${42}`;", CodeLanguage::javascript, L"中文", string, "JS template literal");
    expect_style(L"interface Entry { name: string }", CodeLanguage::typescript, L"interface", keyword, "TypeScript keyword");
    expect_style(L"public class Entry {}", CodeLanguage::java, L"public", keyword, "Java keyword");
    expect_style(L"let label = #\"raw\"#", CodeLanguage::swift, L"raw", string, "Swift raw string");
    expect_style(L"func main() { s := `raw` }", CodeLanguage::go, L"raw", string, "Go raw string");
    expect_style(L"fn main() { let n = 8; }", CodeLanguage::rust, L"fn", keyword, "Rust keyword");
    expect_style(L"SELECT name FROM example", CodeLanguage::sql, L"SELECT", keyword, "SQL keyword");
    expect_style(L"public record Item(string Name);", CodeLanguage::csharp, L"record", keyword, "C# keyword");
    expect_style(L"if true; then echo \"content\"; fi", CodeLanguage::shell, L"then", keyword, "Shell keyword");
    expect_style(L"if ($true) { # note\r\n  return 'yes' }", CodeLanguage::powershell, L"# note", comment, "PowerShell comment");
    expect_style(L"local text = [[long\nstring]]", CodeLanguage::lua, L"long\nstring", string, "Lua long string");
    expect_style(L"def greet\n  puts \"你好\"\nend", CodeLanguage::ruby, L"def", keyword, "Ruby keyword");
    expect_style(L"/* note */ .entry { display: grid; }", CodeLanguage::css, L"/* note */", comment, "CSS comment");
    expect_style(L"<article role=\"main\">A sample.</article>", CodeLanguage::html, L"\"main\"", string, "HTML attribute");
    expect_style(L"# Header\n\nBody with `inline`\n", CodeLanguage::markdown, L"inline", string, "Markdown inline code");
}

void test_budget_and_bounds() {
    using easymarkdown::document::maximum_highlight_bytes;
    expect(highlight_code(L"", CodeLanguage::markdown).empty(), "Empty source");
    expect(highlight_code(L"# ordinary true", CodeLanguage::plain).empty(), "Plain source");
    const std::wstring over_budget(maximum_highlight_bytes / 3 + 1, L'字');
    expect(highlight_code(over_budget, CodeLanguage::json).empty(), "UTF-8 budget applies to Chinese");
    auto maximum_source = std::wstring(maximum_highlight_bytes - 8, L' ') + L"db: true";
    expect_style(maximum_source, CodeLanguage::yaml, L"true", CodeStyle::keyword, "Exact application highlight budget");
    maximum_source.push_back(L' ');
    expect(highlight_code(maximum_source, CodeLanguage::yaml).empty(), "One byte over the highlight budget");
    const std::wstring unpaired{static_cast<wchar_t>(0xd800)};
    expect(highlight_code(unpaired, CodeLanguage::json).empty(), "Reject unpaired UTF-16 surrogate");
    for (const auto& token : highlight_code(L"1\r2\n3\r\n4", CodeLanguage::json)) {
        expect(token.length != 0 && token.start + token.length <= 8, "Style range extends past the document");
    }
}

} // namespace

int main() {
    try {
        test_languages();
        test_unicode_json_and_xml();
        test_configuration();
        test_yaml_and_toml();
        test_fenced_languages();
        test_budget_and_bounds();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Passed 6 code highlighting groups.\n";
}
