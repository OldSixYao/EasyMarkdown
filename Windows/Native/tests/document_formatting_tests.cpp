#include "document/document_formatting.h"
#include "document/document_file.h"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {

namespace doc = easymarkdown::document;
using enum doc::FormatKind;

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

std::string format(std::string_view source, doc::FormatKind kind,
                   const std::source_location& origin = std::source_location::current()) {
    const auto result = doc::format_document(source, kind);
    require(result.has_value(), origin);
    return *result;
}

void require_unformatted(std::string_view source, doc::FormatKind kind,
                         const std::source_location& origin = std::source_location::current()) {
    const std::string original(source);
    auto text = original;
    const auto result = doc::format_document(text, kind);
    require(!result.has_value(), origin);
    require(result.error().message.contains(L"原文已保留"), origin);
    require(text == original, origin);
}

void recognizes_document_formats() {
    require(doc::formatting_kind(L"文档.JSON") == json);
    require(doc::formatting_kind(L"文档.xml") == xml);
    require(doc::formatting_kind(L"图形.SvG") == xml);
    require(doc::formatting_kind(L"设置.PLIST") == xml);
    require(!doc::formatting_kind(L"文档.jsonc"));
    require(!doc::formatting_kind(L"文档.json.txt"));
    require(!doc::formatting_kind(L".env"));
}

void json_preserves_values_order_and_precision() {
    const auto source = R"({"标题":"你好 📝","nested":[true,1,null],"wide":9007199254740993,"big":1.23e+500})";
    const auto expected = "{\n  \"标题\" : \"你好 📝\",\n  \"nested\" : [\n    true,\n    1,\n    null\n  ],\n"
                          "  \"wide\" : 9007199254740993,\n  \"big\" : 1.23e+500\n}\n";
    const auto formatted = format(source, json);
    require(formatted == expected);
    require(format(formatted, json) == formatted);
    require(format(R"({"x":9,"x":8})", json) == "{\n  \"x\" : 9,\n  \"x\" : 8\n}\n");
}

void json_accepts_fragments_and_preserves_string_contents() {
    require(format(" \r\n-0.01E-2 \t", json) == "-0.01E-2\n");
    require(format("\xef\xbb\xbf true", json) == "true\n");
    require(format(R"("https:\/\/example.invalid\/a  b\t\\s\"\uD83D\uDE80")", json) ==
           std::string(R"("https://example.invalid/a  b\t\\s\"\uD83D\uDE80")") + '\n');
    const auto formatted = format(R"([{},[]])", json);
    require(format(formatted, json) == formatted);
}

void json_rejects_malformed_syntax_and_unicode() {
    for (const std::string_view invalid : {"", "{broken", "[1,]", "{\"a\":1,}", "[1 2]", "true false",
         "1e+", "01", "-", "+1", "1.", "NaN", "//comment\n5", "\"actual\nnewline\"", "\"\\x\"",
         "\"\\uQ234\"", "\"\\uDC00\"", "\"\\uD800\"", "\"\\uD800\\u1234\"", "\"\xc3\x28\""}) {
        require_unformatted(invalid, json);
    }
    require_unformatted(std::string_view("\"x\0\"", 4), json);
}

void xml_formats_nested_markup_and_keeps_metadata() {
    constexpr std::string_view source = R"(<?xml version="1.0" encoding="UTF-16" standalone="yes"?><!--top--><root xmlns:r="urn:sample" attribute="one > two"><r:item>你好 📝</r:item><next/></root><?x keep?>)";
    constexpr std::string_view expected = "<?xml version=\"1.0\" encoding=\"UTF-16\" standalone=\"yes\"?>\n<!--top-->\n"
        "<root xmlns:r=\"urn:sample\" attribute=\"one > two\">\n  <r:item>你好 📝</r:item>\n"
        "  <next/>\n</root>\n<?x keep?>\n";
    const auto formatted = format(source, xml);
    require(formatted == expected);
    require(format(formatted, xml) == formatted);
    require(format("<root><item>你好</item></root>", xml) ==
        "<?xml version=\"1.0\"?>\n<root>\n  <item>你好</item>\n</root>\n");
    require(format("\xef\xbb\xbf<root/>\n", xml) == "<?xml version=\"1.0\"?>\n<root/>\n");
}

void xml_preserves_mixed_text_references_and_cdata() {
    constexpr std::string_view mixed = "<greeting>前文 <strong><b>bold</b></strong> 尾文 <![CDATA[<b> \r\n <!DOCTYPE tag>]]> &amp; &#x1F680;</greeting>";
    constexpr std::string_view preserve = R"(<fixed xml:space="preserve"><a/><b/></fixed>)";
    constexpr std::string_view whitespace = "<prose><strong>word</strong> <em>word</em></prose>";
    constexpr std::string_view inline_comment = "<value>first <!--comment--> last</value>";
    constexpr std::string_view references = "<refs>&#x20;<child/> &#9;</refs>";
    constexpr std::string_view leaf = "<space> \r\n </space>";
    const auto input = std::string("<root>") + std::string(mixed) + std::string(preserve) +
        std::string(whitespace) + std::string(inline_comment) + std::string(references) + std::string(leaf) + "</root>";
    const auto formatted = format(input, xml);
    for (const auto original : {mixed, preserve, whitespace, inline_comment, references, leaf}) {
        require(formatted.contains(original));
    }
    require(format(formatted, xml) == formatted);
}

void xml_rejects_invalid_documents_and_external_entities() {
    for (const std::string_view invalid : {"", "<a><b></a>", "before<a/>", "<a/><b/>", "<a>&unknown;</a>",
         "<a x='1' x='2'/>", "<p:x/>", "<a><!--a--b--></a>", "<a>\xc3\x28</a>",
         "<a x='&unknown;'/>", "<a x='&#xD800;'/>", "<a x='&#0;'/>", "<a x='one < two'/>",
         "<a x='plain & syntax'/>", "<a>value &#xFFFF;</a>",
         "<!DOCTYPE x SYSTEM 'https://example.invalid/never-load.dtd'><x/>",
         "<!DOCTYPE x [<!ENTITY sample SYSTEM 'file:///nonexistent/internal-only.txt'>]><x>&sample;</x>",
         "<!DOCTYPE x [<!ENTITY internal 'value'>]><x>&internal;</x>"}) {
        require_unformatted(invalid, xml);
    }
    const auto include = format("<root xmlns:xi='http://www.w3.org/2001/XInclude'><xi:include href='file:///nonexistent/keep.xml'/></root>", xml);
    require(include.contains("<xi:include href='file:///nonexistent/keep.xml'/>"));
    const auto stylesheet = format(R"(<?xml-stylesheet type="text/xsl" href="file:///nonexistent/sample.xsl"?><root/>)", xml);
    require(stylesheet.contains(R"(<?xml-stylesheet type="text/xsl" href="file:///nonexistent/sample.xsl"?>)"));
}

void excessive_nesting_and_output_leave_original_untouched() {
    require_unformatted(std::string(530, '[') + "0" + std::string(530, ']'), json);
    std::string value(250, '[');
    const auto rows = doc::maximum_file_bytes * 3 / 2 / 500 + 1;
    for (std::size_t i = 0; i < rows; ++i) {
        value.append("0,");
    }
    value.append("0").append(250, ']');
    require_unformatted(value, json);
    std::string nested_xml;
    for (int i = 0; i < 530; ++i) nested_xml.append("<x>");
    for (int i = 0; i < 530; ++i) nested_xml.append("</x>");
    require_unformatted(nested_xml, xml);
}

struct Test {
    const char* name;
    void (*run)();
};

} // namespace

int main() {
    constexpr Test tests[] = {
        {"document formats", recognizes_document_formats},
        {"JSON order and precision", json_preserves_values_order_and_precision},
        {"JSON strings and fragments", json_accepts_fragments_and_preserves_string_contents},
        {"invalid JSON and Unicode", json_rejects_malformed_syntax_and_unicode},
        {"XML nesting and metadata", xml_formats_nested_markup_and_keeps_metadata},
        {"mixed XML, references and CDATA", xml_preserves_mixed_text_references_and_cdata},
        {"invalid XML and external entities", xml_rejects_invalid_documents_and_external_entities},
        {"formatting bounds", excessive_nesting_and_output_leave_original_untouched},
    };
    bool failed = false;
    for (const auto& test : tests) {
        try {
            test.run();
            std::cout << "PASS " << test.name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << " " << error.what() << '\n';
            failed = true;
        }
    }
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
