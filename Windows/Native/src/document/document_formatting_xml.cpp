#include "document/document_formatting_impl.h"
#include "platform/localization.h"

#include <windows.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <vector>

namespace easymarkdown::document::formatting {
namespace {

using Microsoft::WRL::ComPtr;

struct XmlElement {
    bool preserve_space{};
    bool has_text{};
    bool has_markup{};

    [[nodiscard]] bool keep_contents() const noexcept {
        return preserve_space || has_text || !has_markup;
    }
};

std::unexpected<FormatError> reader_error(IXmlReader& reader, HRESULT status) {
    if (status == static_cast<HRESULT>(WC_E_DTDPROHIBITED)) {
        return std::unexpected(FormatError{platform::tr(L"包含 DTD 或实体声明的 XML 暂不支持格式化，原文已保留。")});
    }
    if (status == static_cast<HRESULT>(SC_E_MAXELEMENTDEPTH)) {
        return formatting_limit();
    }
    UINT line{};
    UINT column{};
    if (SUCCEEDED(reader.GetLineNumber(&line)) && line != 0 && SUCCEEDED(reader.GetLinePosition(&column))) {
        return std::unexpected(FormatError{platform::tr_format(L"XML 格式无效（第 {0} 行，第 {1} 列），原文已保留。",
            {std::to_wstring(line), std::to_wstring(column)})});
    }
    return invalid_format(FormatKind::xml);
}

std::expected<bool, FormatError> preserves_space(IXmlReader& reader) {
    bool preserve = false;
    auto status = reader.MoveToFirstAttribute();
    const bool has_attributes = status == S_OK;
    while (status == S_OK) {
        const wchar_t* name{};
        UINT name_size{};
        if (FAILED(status = reader.GetQualifiedName(&name, &name_size))) {
            return reader_error(reader, status);
        }
        if (name && std::wstring_view(name, name_size) == L"xml:space") {
            const wchar_t* value{};
            UINT value_size{};
            if (FAILED(status = reader.GetValue(&value, &value_size))) {
                return reader_error(reader, status);
            }
            preserve = value && std::wstring_view(value, value_size) == L"preserve";
        }
        status = reader.MoveToNextAttribute();
    }
    if (FAILED(status) || (has_attributes && (status = reader.MoveToElement()) != S_OK)) {
        return reader_error(reader, status);
    }
    return preserve;
}

std::expected<std::vector<XmlElement>, FormatError> read_elements(std::string_view source) {
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(source.data()), static_cast<UINT>(source.size())));
    ComPtr<IXmlReader> reader;
    ComPtr<IXmlReaderInput> input;
    // The file layer already decoded the source, so the declared on-disk encoding
    // cannot replace the UTF-8 encoding of this stream.
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) ||
        FAILED(CreateXmlReaderInputWithEncodingCodePage(stream.Get(), nullptr, CP_UTF8, FALSE, nullptr, &input)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_ConformanceLevel, XmlConformanceLevel_Document)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_XmlResolver, 0)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, maximum_depth)) ||
        FAILED(reader->SetInput(input.Get()))) {
        return invalid_format(FormatKind::xml);
    }

    std::vector<XmlElement> result;
    XmlNodeType type{};
    HRESULT status{};
    while ((status = reader->Read(&type)) == S_OK) {
        if (type == XmlNodeType_Element) {
            const auto preserve = preserves_space(*reader.Get());
            if (!preserve) {
                return std::unexpected(preserve.error());
            }
            result.push_back(XmlElement{.preserve_space = *preserve});
        }
    }
    if (status != S_FALSE || result.empty()) {
        return reader_error(*reader.Get(), status);
    }
    return result;
}

enum class XmlTokenKind { start, end, empty, declaration, markup, cdata, text };

struct XmlToken {
    XmlTokenKind kind;
    std::string_view text;
};

bool starts_declaration(std::string_view source) noexcept {
    constexpr std::string_view declaration_start = "<?xml";
    return source.starts_with(declaration_start) && source.size() > declaration_start.size() &&
        syntax_whitespace.contains(source[declaration_start.size()]);
}

std::optional<XmlToken> take_token(std::string_view& source, XmlTokenKind kind, std::size_t length) noexcept {
    if (length > source.size()) {
        return std::nullopt;
    }
    const auto text = source.substr(0, length);
    source.remove_prefix(length);
    return XmlToken{kind, text};
}

std::optional<XmlToken> take_delimited(std::string_view& source, XmlTokenKind kind,
                                      std::string_view close, std::size_t start) noexcept {
    const auto last = source.find(close, start);
    return last == std::string_view::npos ? std::nullopt : take_token(source, kind, last + close.size());
}

std::optional<XmlToken> next_token(std::string_view& source) noexcept {
    if (source.empty()) {
        return std::nullopt;
    }
    if (source.front() != '<') {
        return take_token(source, XmlTokenKind::text, std::min(source.size(), source.find('<')));
    }
    if (source.starts_with("<!--")) {
        return take_delimited(source, XmlTokenKind::markup, "-->", 4);
    }
    if (source.starts_with("<![CDATA[")) {
        return take_delimited(source, XmlTokenKind::cdata, "]]>", 9);
    }
    if (source.starts_with("<?")) {
        return take_delimited(source, starts_declaration(source) ? XmlTokenKind::declaration : XmlTokenKind::markup, "?>", 2);
    }

    char quote{};
    for (std::size_t i = 1; i < source.size(); ++i) {
        const auto character = source[i];
        if (quote != 0) {
            if (character == quote) {
                quote = 0;
            }
        } else if (character == '\'' || character == '"') {
            quote = character;
        } else if (character == '>') {
            const auto kind = source.starts_with("</") ? XmlTokenKind::end :
                source[i - 1] == '/' ? XmlTokenKind::empty : XmlTokenKind::start;
            return take_token(source, kind, i + 1);
        }
    }
    return std::nullopt;
}

bool classify_contents(std::string_view source, std::vector<XmlElement>& elements) {
    std::vector<std::size_t> open_elements;
    std::size_t next_element{};
    while (const auto token = next_token(source)) {
        if (token->kind == XmlTokenKind::end) {
            if (open_elements.empty()) {
                return false;
            }
            open_elements.pop_back();
            continue;
        }

        const bool text = token->kind == XmlTokenKind::text || token->kind == XmlTokenKind::cdata;
        if (!open_elements.empty()) {
            auto& parent = elements[open_elements.back()];
            if (text) {
                // A space between inline elements is visible text. Only line
                // breaks with surrounding whitespace are treated as indentation.
                parent.has_text = parent.has_text || token->kind == XmlTokenKind::cdata ||
                    token->text.find_first_not_of(syntax_whitespace) != std::string_view::npos ||
                    token->text.find_first_of("\r\n") == std::string_view::npos;
            } else {
                parent.has_markup = true;
            }
        }
        if (token->kind == XmlTokenKind::start || token->kind == XmlTokenKind::empty) {
            if (next_element == elements.size()) {
                return false;
            }
            if (token->kind == XmlTokenKind::start) {
                open_elements.push_back(next_element);
            }
            ++next_element;
        }
    }
    return source.empty() && open_elements.empty() && next_element == elements.size();
}

bool write_xml(std::string_view source, const std::vector<XmlElement>& elements, Output& output) {
    constexpr std::string_view default_declaration = "<?xml version=\"1.0\"?>";
    if (!starts_declaration(source) && !output.append(default_declaration)) {
        return false;
    }
    std::vector<bool> preserved;
    std::size_t next_element{};
    while (const auto token = next_token(source)) {
        const bool preserve = !preserved.empty() && preserved.back();
        switch (token->kind) {
        case XmlTokenKind::start: {
            if ((!preserve && !output.new_line(preserved.size())) || !output.append(token->text)) {
                return false;
            }
            const auto& element = elements[next_element++];
            preserved.push_back(preserve || element.keep_contents());
            break;
        }
        case XmlTokenKind::end:
            preserved.pop_back();
            if ((!preserve && !output.new_line(preserved.size())) || !output.append(token->text)) {
                return false;
            }
            break;
        case XmlTokenKind::empty:
            ++next_element;
            [[fallthrough]];
        case XmlTokenKind::markup:
            if (!preserve && !output.new_line(preserved.size())) {
                return false;
            }
            [[fallthrough]];
        case XmlTokenKind::declaration:
        case XmlTokenKind::cdata:
            if (!output.append(token->text)) {
                return false;
            }
            break;
        case XmlTokenKind::text:
            if (preserve && !output.append(token->text)) {
                return false;
            }
            break;
        }
    }
    return output.new_line();
}

} // namespace

FormatResult format_xml(std::string_view source) {
    auto elements = read_elements(source);
    if (!elements) {
        return std::unexpected(std::move(elements.error()));
    }
    // Classify the original tokens so mixed content, entity spellings and literal
    // newlines in a CDATA section survive formatting byte for byte.
    if (!classify_contents(source, *elements)) {
        return invalid_format(FormatKind::xml);
    }
    Output output(source.size());
    if (!write_xml(source, *elements, output)) {
        return formatting_limit();
    }
    return std::move(output).take();
}

} // namespace easymarkdown::document::formatting
