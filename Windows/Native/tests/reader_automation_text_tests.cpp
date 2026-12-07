#include "reader/reader_automation_impl.h"

#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

using easymarkdown::document::BlockKind;
using easymarkdown::document::MarkdownBlock;
using easymarkdown::document::MarkdownDocument;
using easymarkdown::document::TextPosition;
using easymarkdown::reader::automation::OffsetRange;
using easymarkdown::reader::automation::TextIndex;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

MarkdownBlock block(std::wstring text, BlockKind kind = BlockKind::paragraph, unsigned level = 0) {
    MarkdownBlock result;
    result.text = std::move(text);
    result.kind = kind;
    result.level = level;
    return result;
}

void test_visible_text() {
    MarkdownDocument document;
    document.blocks = {block(L"标题 😀", BlockKind::heading, 1), block(L"alpha\nbeta\rgamma\r\nend", BlockKind::code),
        block(L"One\tTwo", BlockKind::table_row), block(L""), block(L"Last", BlockKind::heading, 2)};
    TextIndex index(document);
    const std::wstring_view expected = L"标题 😀\r\nalpha\r\nbeta\r\ngamma\r\nend\r\nOne\tTwo\r\n\r\nLast";
    require(index.size() == expected.size(), "The accessible text length omitted a newline.");
    require(index.copy({0, index.size()}) == expected, "Accessible text does not use the clipboard line and cell separators.");
    require(index.copy(index.offsets({{2, 7}, {1, 0}})) == L"alpha\r\nbeta\r\ngamma\r\nend\r\nOne\tTwo",
        "A reversed selection did not produce the same ordered text as the reader.");
    for (std::size_t row = 0; row < document.blocks.size(); ++row) {
        for (std::size_t column = 0; column <= document.blocks[row].text.size(); ++column) {
            const TextPosition source{row, column};
            require(index.position(index.offset(source)) == source, "A rendered block position did not round-trip.");
        }
    }
    for (std::size_t offset = 0; offset < expected.size(); ++offset) {
        require(index.copy({offset, offset + 1}) == expected.substr(offset, 1), "A slice differs from accessible document text.");
    }
}

void test_grapheme_navigation() {
    MarkdownDocument document;
    document.blocks = {block(L"e\u0301👩‍🔬"), block(L"终")};
    TextIndex index(document);
    int moved{};
    const auto accent = index.advance(0, TextUnit_Character, 1, moved);
    require(accent == 2 && moved == 1, "A combining sequence counted as more than one character.");
    const auto emoji = index.advance(accent, TextUnit_Character, 1, moved);
    require(index.copy({accent, emoji}) == L"👩‍🔬" && moved == 1, "A joined emoji counted as more than one character.");
    const auto newline = index.advance(emoji, TextUnit_Character, 1, moved);
    require(index.copy({emoji, newline}) == L"\r\n" && moved == 1, "A CRLF pair counted as two characters.");
    require(index.advance(index.size(), TextUnit_Character, -4, moved) == 0 && moved == -4,
        "Backward movement did not cross the codepoint and paragraph boundaries.");
    require(index.enclosing(newline, TextUnit_Paragraph) == OffsetRange{newline, index.size()},
        "A paragraph move did not return the last block.");
}

void test_styles_and_empty_document() {
    MarkdownDocument empty;
    TextIndex empty_index(empty);
    require(empty_index.copy({0, 0}).empty() && empty_index.position(0) == TextPosition{},
        "An empty accessible document returned a phantom range.");
    require(empty_index.enclosing(0, TextUnit_Paragraph) == OffsetRange{}, "An empty range expanded beyond the document.");

    MarkdownDocument document;
    document.blocks = {block(L"First", BlockKind::heading, 1), block(L"Body"), block(L"Second", BlockKind::heading, 1)};
    TextIndex index(document);
    require(!index.style({0, index.size()}), "A mixed text range reported a single heading style.");
    const auto first = index.find_style({0, index.size()}, StyleId_Heading1, false);
    const auto last = index.find_style({0, index.size()}, StyleId_Heading1, true);
    require(first && index.copy(*first) == L"First\r\n", "Forward heading search found the wrong block.");
    require(last && index.copy(*last) == L"Second", "Backward heading search found the wrong block.");
}

} // namespace

int main() {
    try {
        test_visible_text();
        test_grapheme_navigation();
        test_styles_and_empty_document();
        std::cout << "Accessible text ranges, Unicode movement and heading styles passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
