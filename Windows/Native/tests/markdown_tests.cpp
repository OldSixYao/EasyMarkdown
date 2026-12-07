#include "document/markdown.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <random>
#include <source_location>
#include <stdexcept>

namespace {

namespace doc = easymarkdown::document;

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

doc::MarkdownDocument read(std::string_view source, doc::MarkdownMode mode = doc::MarkdownMode::lightweight) {
    auto document = doc::parse_markdown(source, mode);
    require(document.has_value());
    return std::move(*document);
}

const doc::InlineSpan& style(const doc::MarkdownBlock& block, doc::InlineStyle expected) {
    const auto item = std::ranges::find(block.spans, expected, &doc::InlineSpan::style);
    require(item != block.spans.end());
    return *item;
}

std::string repeated(std::string_view content, std::size_t times) {
    std::string result;
    result.reserve(content.size() * times);
    while (times-- != 0) {
        result.append(content);
    }
    return result;
}

void structured_markdown() {
    const auto document = read("# **中文** 标题\r\n\r\n> A quote\r\n\r\n"
        "| 列一 | 列二 |\r\n| :---: | ---: |\r\n| 甲 | 乙 |\r\n\r\n"
        "- [x] 完成\r\n  - 子项\r\n- [ ] 待做\r\n\r\n"
        "3. third\r\n4. fourth\r\n\r\n---\r\n\r\n```cpp\r\n一行代码\r\n```\r\n");
    const auto& blocks = document.blocks;
    require(blocks.size() == 11);
    require(blocks[0].kind == doc::BlockKind::heading && blocks[0].level == 1);
    require(blocks[0].text == L"中文 标题" && blocks[0].anchor == L"中文-标题");
    require(style(blocks[0], doc::InlineStyle::strong).length == 2);
    require(blocks[1].quoted && blocks[1].text == L"A quote");
    require(blocks[2].table_header && blocks[2].text == L"列一\t列二");
    require(blocks[2].cells.size() == 2);
    require(blocks[2].cells[0].alignment == doc::TableAlignment::centered);
    require(blocks[3].kind == doc::BlockKind::table_row && blocks[3].text == L"甲\t乙");
    require(blocks[3].cells[1].alignment == doc::TableAlignment::trailing);
    require(blocks[4].text == L"完成" && blocks[4].marker == L"☑");
    require(blocks[5].text == L"子项" && blocks[5].indent > blocks[4].indent);
    require(blocks[6].text == L"待做" && blocks[6].marker == L"☐");
    require(blocks[7].marker == L"3." && blocks[8].marker == L"4.");
    require(blocks[9].kind == doc::BlockKind::separator);
    require(blocks[10].kind == doc::BlockKind::code && blocks[10].info == L"cpp");
    require(blocks[10].text == L"一行代码\n");
}

void visible_positions() {
    constexpr std::string_view source = "# **中🚀** &amp; \\*\r\n\r\n"
        "x  \r\ny\rz\n\n> A `q\r\nr`\r\n";
    const auto document = read(source);
    require(document.blocks.size() == 3);
    require(document.blocks[0].text == L"中🚀 & *");
    require(document.blocks[1].text == L"x\ny z");
    require(document.blocks[2].text == L"A q r");

    const auto chinese = source.find("中");
    const auto emoji = source.find("🚀");
    const auto ampersand = source.find("&amp;");
    const auto escaped = source.find("\\*") + 1;
    require(document.display_position(0) == doc::TextPosition{0, 0});
    require(document.source_offset({0, 0}) == chinese);
    require(document.source_offset({0, 1}) == emoji);
    require(document.source_offset({0, 2}) == emoji);
    require(document.source_offset({0, 4}) == ampersand);
    require(document.source_offset({0, 6}) == escaped);
    require(document.display_position(emoji + 2) == doc::TextPosition{0, 1});
    require(document.display_position(ampersand + 3) == doc::TextPosition{0, 4});
    const auto explicit_break = source.find("  \r\ny") + 2;
    require(document.source_offset({1, 1}) == explicit_break);
    require(document.source_offset({1, 2}) == source.find('y'));
    require(document.source_offset({1, 3}) == source.find('y') + 1);
    require(document.source_offset({2, 3}) == source.find("q\r\n") + 1);
    require(document.source_offset({2, 4}) == source.find("r`"));
}

void headings_anchors_and_link_payloads() {
    constexpr std::string_view source = "# Hello & 世界\n# Hello 世界\n# Hello 世界-1\n"
        "# Hello 世界\n# 世界 🚀\n# 🚀\n\n[跳转](#hello-世界) [中文](https://example.test/?a=1&amp;b=2) "
        "![说明](<图库/本地 图片.png>) ![](icon%20one.png)\n";
    const auto document = read(source);
    require(document.blocks.size() == 7);
    require(document.blocks[0].anchor == L"hello-世界");
    require(document.blocks[1].anchor == L"hello-世界-1");
    require(document.blocks[2].anchor == L"hello-世界-1-1");
    require(document.blocks[3].anchor == L"hello-世界-2");
    require(document.blocks[4].anchor == L"世界-");
    require(document.blocks[5].anchor == L"section");
    const auto& block = document.blocks.back();
    require(style(block, doc::InlineStyle::link).target == L"#hello-世界");
    require(std::ranges::any_of(block.spans, [](const auto& span) { return span.target == L"https://example.test/?a=1&b=2"; }));
    require(std::ranges::any_of(block.spans, [](const auto& span) {
        return span.style == doc::InlineStyle::image && span.target == L"图库/本地 图片.png" && span.length == 2;
    }));
    require(std::ranges::any_of(block.spans, [](const auto& span) {
        return span.style == doc::InlineStyle::image && span.target == L"icon%20one.png" && span.length != 0;
    }));
}

void search_across_inline_styles() {
    const auto document = read("## Title\n\nBe**ta** [测试](https://example.test) BETA\n"
        "下一行\n\n分开\n\n搜索\n\n> `βeta` É\n");
    const auto latin = doc::find_matches(document, L"beta");
    require(latin == std::vector<doc::TextRange>{{{1, 0}, {1, 4}}, {{1, 8}, {1, 12}}});
    require(doc::find_matches(document, L"ta 测试") == std::vector<doc::TextRange>{{{1, 2}, {1, 7}}});
    require(doc::find_matches(document, L"分开搜索").empty());
    require(doc::find_matches(document, L"é") == std::vector<doc::TextRange>{{{4, 5}, {4, 6}}});
    require(doc::find_matches(document, L"").empty());
}

void search_respects_presentation_boundaries() {
    constexpr std::string_view source = "be**ta** be![ta](one.png) appear![图](two.png)ance Beta\n\n"
        "| 左一 | 右一 |\n| --- | --- |\n| Be**ta** | Beta |\n\n"
        "hidden <span hidden>Beta</span> only.";
    const auto light = read(source);
    const auto full = read(source, doc::MarkdownMode::full);
    require(doc::find_matches(light, L"beta").size() == 6);
    require(doc::find_matches(full, L"beta", doc::MarkdownMode::full).size() == 4);
    require(doc::find_matches(light, L"beta", doc::MarkdownMode::full).size() == 5);
    require(doc::find_matches(full, L"图", doc::MarkdownMode::full).empty());
    require(doc::find_matches(full, L"appearance", doc::MarkdownMode::full).empty());
    require(doc::find_matches(full, L"ta\tBe", doc::MarkdownMode::full).empty());
    require(doc::find_matches(full, L"左一\t右一", doc::MarkdownMode::full).empty());
}

void limits_are_independent() {
    using Mode = doc::MarkdownMode;
    require(doc::parse_markdown(std::string(160'000, 'x'), Mode::lightweight).has_value());
    require(!doc::parse_markdown(std::string(160'001, 'x'), Mode::lightweight));
    const auto long_document = read(std::string(500'000, 'x'), Mode::full);
    require(!long_document.fits_lightweight && long_document.fits_full);
    require(!read(std::string(500'001, 'x'), Mode::full).fits_full);
    require(!doc::parse_markdown(repeated("🚀", 80'001), Mode::lightweight));
    require(read(repeated("🚀", 80'000)).fits_lightweight);
    require(read(repeated("x\r\n", 12'000), Mode::full).fits_full);
    require(read(repeated("\r\n", 12'001)).fits_lightweight);
    require(read(repeated("\r\n", 12'001)).fits_full);
    require(!doc::parse_markdown(repeated("**字** **词**\n\n", 1500), Mode::lightweight));
    require(!read(repeated("**字** **词**\n\n", 1500), Mode::full).fits_lightweight);
    require(!doc::parse_markdown("\xF0\x80", Mode::lightweight));
}

void oversized_preview_keeps_literal_text_and_whole_scalars() {
    constexpr std::string_view header = "# 甲\r\n\r\n**预览边界**\r\n";
    constexpr auto header_units = std::wstring_view(L"# 甲\r\n\r\n**预览边界**\r\n").size();
    const auto prefix = std::string(header) + std::string(doc::full_utf16_limit - header_units - 1, 'x');
    const auto source = prefix + "🚀文件尾";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 1);
    const auto& literal = document.blocks.front();
    require(literal.text.size() == doc::full_utf16_limit - 1);
    require(literal.kind != doc::BlockKind::heading && literal.spans.empty());
    require(literal.text.starts_with(L"# 甲\r\n\r\n**预览边界**\r\n"));
    require(doc::find_matches(document, L"**预览边界**").size() == 1);
    require(doc::find_matches(document, L"文件尾").empty());
    require(document.source_offset({0, literal.text.size()}) == prefix.size());
    require(document.display_position(source.size()) == doc::TextPosition{0, literal.text.size()});
    const auto complete_pair = read(std::string(doc::full_utf16_limit - 2, 'x') + "🚀y", doc::MarkdownMode::full);
    require(complete_pair.blocks.front().text.ends_with(L"🚀"));
}

void raw_html_and_path_types() {
    constexpr std::string_view source = "<section>原文</section>\n\n行内 <em>效果</em>。\n";
    const auto light = read(source);
    require(light.has_raw_html && light.fits_lightweight && light.fits_full);
    require(light.blocks[0].text.starts_with(L"<section>原文</section>"));
    require(light.blocks[1].text == L"行内 <em>效果</em>。");
    const auto full = read(source, doc::MarkdownMode::full);
    require(full.has_raw_html && full.blocks[0].text == L"原文");
    require(full.blocks[1].text == L"行内 效果。");
    require(style(full.blocks[1], doc::InlineStyle::emphasis).length == 2);
    require(doc::is_markdown(L"文件.Md"));
    require(doc::is_markdown(L"文件.markdown"));
    require(doc::is_markdown(L"文件.MDOWN"));
    require(doc::is_markdown(L"文件.mkd"));
    require(!doc::is_markdown(L"文件.md.txt"));
}

void safe_static_html() {
    constexpr std::string_view source = "<section>甲 &amp; <strong>乙</strong><br>丙</section>\n\n"
        "a <span hidden='hidden' data-flag='x'>看不见</span> b\n\n"
        "<script>alert('no');</script><style>body {display:none}</style>\n\n"
        "<div><img alt='图 &amp; 字' src='图片.png' onerror='go()'>"
        "<a href='#part' onclick='go()'>链接</a></div>\n";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 3);
    require(document.blocks[0].text == L"甲 & 乙\n丙");
    require(style(document.blocks[0], doc::InlineStyle::strong).length == 1);
    require(document.blocks[1].text == L"a b");
    require(document.blocks[2].text == L"图 & 字链接");
    require(style(document.blocks[2], doc::InlineStyle::image).target == L"图片.png");
    require(style(document.blocks[2], doc::InlineStyle::link).target == L"#part");
    require(doc::find_matches(document, L"no").empty());
    require(doc::find_matches(document, L"乙\n丙").empty());
}

void html_tables_preserve_cells_and_source_ranges() {
    constexpr std::string_view source = "<table><caption>表格</caption><thead>\n"
        "<tr><th colspan='2'>Group</th><th>Total</th></tr></thead><tbody>\n"
        "<tr><td rowspan='2'>Left</td><td><strong>中🚀</strong></td><td align='right'>123</td></tr>\n"
        "<tr><td>Tail<br>wrap</td><td>456</td></tr></tbody></table>\n\nOutside.";
    const auto document = read(source, doc::MarkdownMode::full);
    const auto& blocks = document.blocks;
    require(blocks.size() == 5 && blocks[0].text == L"表格" && blocks.back().text == L"Outside.");
    require(blocks[1].kind == doc::BlockKind::table_row && blocks[1].table_header && blocks[1].cells.size() == 2);
    require(blocks[1].text == L"Group\tTotal");
    require(blocks[1].table_columns == 3 && blocks[1].cells[0].column_span == 2 && blocks[1].cells[1].column == 2);
    require(blocks[2].kind == doc::BlockKind::table_row && blocks[2].text == L"Left\t中🚀\t123");
    require(blocks[2].cells[2].alignment == doc::TableAlignment::trailing);
    require(blocks[3].kind == doc::BlockKind::table_row && blocks[3].text == L"Tail\nwrap\t456");
    require(blocks[3].table_columns == 3 && blocks[3].cells.size() == 3);
    require(blocks[3].cells[0].column == 1 && blocks[3].cells[1].column == 2 &&
        blocks[3].cells[2].continued && blocks[3].cells[2].column == 0 && blocks[3].cells[2].row_offset == 1);
    require(style(blocks[2], doc::InlineStyle::strong).length == 3);
    const auto query = doc::find_matches(document, L"中🚀");
    require(query.size() == 1 && query[0].start.block == 2);
    require(document.source_offset(query[0].start) == source.find("中🚀"));
    require(document.display_position(source.find("🚀")) == doc::TextPosition{2, query[0].start.offset + 1});
    require(doc::find_matches(document, L"Group\tTotal").empty());
    const auto lightweight = read(source);
    require(lightweight.blocks[0].text.starts_with(L"<table>"));

    const auto empty_row = read("<table><tr><td rowspan='2'>Cell</td></tr><tr></tr></table>", doc::MarkdownMode::full);
    require(empty_row.blocks.size() == 2 && empty_row.blocks[0].table_columns == 1);
    require(empty_row.blocks[1].table_columns == 1 && empty_row.blocks[1].cells.size() == 1 && empty_row.blocks[1].cells[0].continued);
    const auto mixed = read("<table><tr><td rowspan='2'>Body</td><td>Text</td></tr><tr><th>Header</th></tr></table>",
        doc::MarkdownMode::full);
    require(mixed.blocks.size() == 2 && !mixed.blocks[1].table_header && mixed.blocks[1].cells[0].header && !mixed.blocks[1].cells[1].header);
}

void html_nested_tables_keep_cell_ownership_and_source_order() {
    constexpr std::string_view source = "<table><tr><td rowspan='2'>Before <table id='inner'>"
        "<caption>Inner caption</caption><tbody><tr><th colspan='2'>Group</th></tr>"
        "<tr><td rowspan='2'>左🚀</td><td>Right</td></tr><tr><td id='last-inner'>Tail</td></tr></tbody></table> After"
        "</td><td>Side</td></tr><tr><td>Under</td></tr></table>";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 2);
    const auto& row = document.blocks[0];
    require(row.kind == doc::BlockKind::table_row && row.table_columns == 2 && row.cells.size() == 2);
    require(row.text == L"Before\nInner caption\nGroup\n左🚀\tRight\nTail\nAfter\tSide");
    require(row.nested_tables.size() == 1);
    const auto& inner = row.nested_tables.front();
    require(inner.columns == 2 && inner.rows.size() == 3 && inner.parent == doc::no_table);
    require(inner.rows[0].cells[0].column_span == 2 && inner.rows[0].cells[0].header);
    require(inner.rows[2].cells.size() == 2 && inner.rows[2].cells[0].column == 1 && inner.rows[2].cells[1].continued);
    require(document.blocks[1].cells[1].continued && document.blocks[1].cells[1].column == 0);
    const auto name = document.anchor_position(L"last-inner");
    require(name == doc::TextPosition{0, row.text.find(L"Tail")});
    require(document.source_offset(*name) == source.find("Tail"));
    require(document.display_position(source.find("🚀")) == doc::TextPosition{0, row.text.find(L"🚀")});
    require(doc::find_matches(document, L"左🚀\tRight").empty());
    require(doc::find_matches(document, L"Right").size() == 1);
    require(doc::find_matches(document, L"Tail\nAfter").empty());
    const auto selected = document.selected_text({{0, 0}, {0, row.text.size()}}, doc::MarkdownMode::full);
    require(selected == L"Before\r\nInner caption\r\nGroup\r\n左🚀\tRight\r\nTail\r\nAfter\tSide");

    const auto deep = read("<table><tr><td><table><tr><td>A<table><tr><td>Leaf</td></tr></table>B</td>"
        "<td>C</td></tr></table>D</td><td>E</td></tr></table>", doc::MarkdownMode::full);
    require(deep.blocks.size() == 1 && deep.blocks[0].text == L"A\nLeaf\nB\tC\nD\tE");
    require(deep.blocks[0].nested_tables.size() == 2 && deep.blocks[0].nested_tables[1].parent == 0);
}

void table_disclosures_project_text_and_nested_grids() {
    constexpr std::string_view source = "<table><tr><td>Before<details id='outer'><summary>More <b>information</b></summary>"
        "<table><tr><td id='answer'>秘密🚀</td><td>Separate</td></tr></table>"
        "<details open><summary>Second</summary><p id='deep'>Deep body</p></details>"
        "</details>After</td><td><details><p>Implicit secret</p></details>Side</td></tr></table>";
    const auto full = read(source, doc::MarkdownMode::full);
    require(full.blocks.size() == 1 && full.disclosures.size() == 3);
    require(full.blocks.front().cell_disclosures.size() == 3 && full.blocks.front().nested_tables.size() == 1);
    const auto folded = full.with_visible_disclosures({false, true, false}, L"Details");
    const auto& row = folded.blocks.front();
    require(row.text == L"Before\nMore information\nAfter\t详细信息\nSide");
    require(row.cells.size() == 2 && row.cells[1].start == row.text.find(L"详细信息"));
    require(row.cell_disclosures.size() == 2 && row.cell_disclosures.back().id == 2);
    require(!folded.anchor_position(L"answer") && !folded.anchor_position(L"deep"));
    require(doc::find_matches(folded, L"秘密").empty() && doc::find_matches(folded, L"Implicit secret").empty());
    require(folded.anchor_position(L"outer") == doc::TextPosition{0, row.text.find(L"More")});
    const auto after = doc::TextPosition{0, row.text.find(L"After")};
    require(folded.source_offset(after) == source.find("After"));
    require(folded.display_position(source.find("After")) == after);
    const auto opened = full.with_visible_disclosures({true, false, true}, L"Details");
    const auto answer = opened.anchor_position(L"answer");
    require(answer && opened.source_offset(*answer) == source.find("秘密"));
    require(doc::find_matches(opened, L"秘密🚀").size() == 1 && doc::find_matches(opened, L"Deep body").empty());
    require(opened.blocks[0].nested_tables[0].columns == 2);
    require(opened.blocks[0].text.find(L"Implicit secret") != std::wstring::npos);
}

void table_disclosures_survive_blank_lines_and_hide_end_anchors() {
    constexpr std::string_view source = "# Above\r\n\r\n<table>\r\n<tr><td rowspan='2'>\r\n"
        "<details><summary>Summary</summary>\r\n\r\n<p>Hidden body<span id='end-of-body'></span></p>\r\n\r\n"
        "</details>After answer</td><td>First side</td></tr>\r\n\r\n"
        "<tr><td>Second side</td></tr>\r\n</table>\r\n\r\n# Below";
    const auto full = read(source, doc::MarkdownMode::full);
    require(full.blocks.size() == 4 && full.disclosures.size() == 1);
    require(full.blocks[1].kind == doc::BlockKind::table_row && full.blocks[2].cells.back().continued);
    require(full.anchor_position(L"end-of-body").has_value());
    require(full.disclosures_at_anchor(L"end-of-body") == std::vector<std::uint32_t>{0});
    const auto hidden = full.with_visible_disclosures({false}, L"Details");
    require(!hidden.anchor_position(L"end-of-body") && doc::find_matches(hidden, L"Hidden body").empty());
    const auto tail = doc::find_matches(hidden, L"After answer");
    require(tail.size() == 1 && hidden.source_offset(tail.front().start) == source.find("After answer"));
    require(full.blocks.front().kind == doc::BlockKind::heading && full.blocks.back().kind == doc::BlockKind::heading);

    const auto fenced = read("```html\n<table>\n\n<tr><td>literal</td></tr></table>\n```\n\n"
        "<table><tr><td>Unclosed\n\n# Following Markdown", doc::MarkdownMode::full);
    require(fenced.blocks.front().kind == doc::BlockKind::code && fenced.blocks.front().text.contains(L"<table>\n\n"));
    require(fenced.blocks.back().kind == doc::BlockKind::heading && fenced.blocks.back().text == L"Following Markdown");
}

void html_tables_cross_blank_lines_inside_markdown_containers() {
    constexpr std::string_view source = "> <table>\r\n"
        "> <tr><td rowspan='2'>首行</td><td>One</td></tr>\r\n"
        ">  \r\n"
        "> <tr><td id='quoted-cell'>Two🚀</td></tr>\r\n"
        "> </table>\r\n>\r\n> After quote\r\n\r\n"
        "3. <table>\r\n   <tr><td>A</td></tr>\r\n\r\n"
        "   <tr><td>B</td></tr></table>\r\n\r\n"
        "4. Sibling\r\n\r\n"
        "> - <table><tr><td><details><summary>More</summary>\r\n"
        ">\r\n>   <p id='mixed-cell'>Body</p></details></td></tr></table>";
    const auto full = read(source, doc::MarkdownMode::full);
    const auto& blocks = full.blocks;
    require(blocks.size() == 7);
    require(blocks[0].kind == doc::BlockKind::table_row && blocks[0].quoted && blocks[0].text == L"首行\tOne");
    require(blocks[1].kind == doc::BlockKind::table_row && blocks[1].table == blocks[0].table && blocks[1].quoted);
    require(blocks[1].cells.size() == 2 && blocks[1].cells.back().continued && blocks[1].text == L"Two🚀");
    const auto quote = full.anchor_position(L"quoted-cell");
    require(quote && full.source_offset(*quote) == source.find("Two🚀"));
    require(blocks[2].quoted && blocks[2].text == L"After quote");
    require(blocks[3].marker == L"3." && blocks[3].indent == 1 && blocks[3].text == L"A");
    require(blocks[4].table == blocks[3].table && blocks[4].indent == 1 && blocks[4].text == L"B");
    require(blocks[5].marker == L"4." && blocks[5].text == L"Sibling" && !blocks[5].quoted);
    require(blocks[6].kind == doc::BlockKind::table_row && blocks[6].quoted && blocks[6].marker == L"•");
    require(full.disclosures_at_anchor(L"mixed-cell") == std::vector<std::uint32_t>{0});
    require(!full.with_visible_disclosures({false}, L"Details").anchor_position(L"mixed-cell"));
    const auto mixed = full.anchor_position(L"mixed-cell");
    require(mixed && full.source_offset(*mixed) == source.find("Body"));

    const auto list_quote = read("- > <table>\n  > <tr><td>Nested quote</td></tr>\n  >\n"
        "  > <tr><td>Second row</td></tr>\n  > </table>", doc::MarkdownMode::full);
    require(list_quote.blocks.size() == 2 && list_quote.blocks[0].table == list_quote.blocks[1].table);
    require(list_quote.blocks[1].quoted && list_quote.blocks[1].indent == 1);
}

void html_table_continuations_respect_markdown_boundaries() {
    constexpr std::string_view source = "- <table><tr><td>Unclosed item\n\n"
        "  ## Still in first item\n\n- Sibling item\n\n  </table>\n\n"
        "> <table><tr><td>Unclosed quote\n>\n> ## Still quoted\n\n"
        "</table>\n\n# Outside\n\n"
        "<table><tr><td>Before fence\n\n```html\n</table>\n```\n\n# After fence";
    const auto full = read(source, doc::MarkdownMode::full);
    const auto first = full.anchor_position(L"still-in-first-item");
    const auto quoted = full.anchor_position(L"still-quoted");
    const auto outside = full.anchor_position(L"outside");
    require(first && full.blocks[first->block].indent == 1);
    require(quoted && full.blocks[quoted->block].quoted);
    require(outside && !full.blocks[outside->block].quoted && full.blocks[outside->block].indent == 0);
    require(doc::find_matches(full, L"Sibling item").size() == 1);
    require(full.blocks[full.blocks.size() - 2].kind == doc::BlockKind::code);
    require(full.blocks.back().kind == doc::BlockKind::heading && full.blocks.back().text == L"After fence");

    const auto inline_code = read("> <table><tr><td>Unclosed\n>\n> `</table>`\n>\n> ## After code", doc::MarkdownMode::full);
    require(inline_code.blocks.size() == 3 && inline_code.blocks[1].text == L"</table>");
    require(inline_code.blocks[1].spans.size() == 1 && inline_code.blocks[1].spans[0].style == doc::InlineStyle::code);
    require(inline_code.blocks[2].kind == doc::BlockKind::heading && inline_code.blocks[2].quoted);
}

void incomplete_tables_leave_later_table_continuations_available() {
    const auto source = "<table><tr><td>Unclosed one</td></tr>\n\n"
        "<table><tr><td>Unclosed two</td></tr>\n\n"
        "<table><tr><td rowspan='2'>First</td><td>One</td></tr>\n\n"
        "<tr><td>" + std::string(16'384, 'x') + "</td></tr></table>";
    const auto full = read(source, doc::MarkdownMode::full);
    require(full.blocks.size() == 4 && full.blocks[2].text == L"First\tOne");
    require(full.blocks[2].table != full.blocks[1].table && full.blocks[3].table == full.blocks[2].table);
    require(full.blocks[3].cells.back().continued && full.blocks[3].text.size() == 16'384);
}

void html_lists_and_quotes_preserve_structure() {
    constexpr std::string_view source = "<blockquote><h2>Quote</h2><ol reversed>\n"
        "<li>First<ul><li>Nested</li></ul></li>\n"
        "<li value='7'><p>Second</p><p>Continuation</p></li>\n"
        "<li>Third</li></ol><hr><p>End of quote</p></blockquote>\n\nOutside.";
    const auto document = read(source, doc::MarkdownMode::full);
    const auto& blocks = document.blocks;
    require(blocks.size() == 9);
    require(blocks[0].kind == doc::BlockKind::heading && blocks[0].quoted && blocks[0].anchor == L"quote");
    require(blocks[1].text == L"First" && blocks[1].marker == L"3.");
    require(blocks[2].text == L"Nested" && blocks[2].marker == L"•" && blocks[2].indent > blocks[1].indent);
    require(blocks[3].text == L"Second" && blocks[3].marker == L"7.");
    require(blocks[4].text == L"Continuation" && blocks[4].marker.empty() && blocks[4].indent == blocks[3].indent);
    require(blocks[5].text == L"Third" && blocks[5].marker == L"6.");
    require(blocks[6].kind == doc::BlockKind::separator && blocks[6].quoted);
    require(blocks[7].text == L"End of quote" && blocks[7].quoted && !blocks[8].quoted);
}

void html_preformatted_code_preserves_literal_whitespace_and_mapping() {
    constexpr std::string_view source = "<div><pre><code class='label language-cpp'>  int x = 1;\r\n"
        "\t&lt;&amp;&gt; 中文  \r\n</code></pre></div>\r\n\r\n"
        "<pre>\n   raw\n\tline  </pre>\r\n\r\nAfter.";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 3 && document.blocks[0].kind == doc::BlockKind::code);
    const auto& code = document.blocks[0];
    require(code.info == L"cpp" && code.text == L"  int x = 1;\n\t<&> 中文  \n");
    require(code.spans.empty());
    require(document.blocks[1].kind == doc::BlockKind::code && document.blocks[1].text == L"   raw\n\tline  ");
    const auto match = doc::find_matches(document, L"<&> 中文");
    require(match.size() == 1 && document.source_offset(match.front().start) == source.find("&lt;"));
    require(document.blocks[2].text == L"After.");
}

void html_inline_symbols_and_named_fragments() {
    const auto document = read("<a id='intro'></a>\n\nText H<sub>2</sub>O and x<sup>2</sup> <mark>Important</mark> "
        "<small>Note</small> at <span id='target-中文'>here</span>.\n\n"
        "<details id='fold'><summary id='summary'>More</summary><p id='inner'>Nested</p></details>", doc::MarkdownMode::full);
    require(document.blocks.size() == 4);
    const auto& text = document.blocks[1];
    require(style(text, doc::InlineStyle::subscript).length == 1 && style(text, doc::InlineStyle::superscript).length == 1);
    require(style(text, doc::InlineStyle::highlight).length == 9 && style(text, doc::InlineStyle::small_text).length == 4);
    require(document.anchor_position(L"intro") == doc::TextPosition{0, 0});
    require(document.anchor_position(L"target-中文") == doc::TextPosition{1, text.text.find(L"here")});
    require(document.anchor_position(L"fold") == doc::TextPosition{2, 0});
    require(document.anchor_position(L"summary") == doc::TextPosition{2, 0});
    require(document.anchor_position(L"inner") == doc::TextPosition{3, 0});
    require(!document.anchor_position(L"missing"));
}

void multiline_html_tags_and_comments_form_complete_tokens() {
    constexpr std::string_view source = "<div>Visible<!-- comment\ncontinued --> text<img\n"
        "  alt='Example image'\n  src='diagram.png' width='120' height='60'> after.</div>\n\nEnd.";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 2);
    require(document.blocks[0].text == L"Visible textExample image after.");
    const auto& image = style(document.blocks[0], doc::InlineStyle::image);
    require(image.target == L"diagram.png" && image.length == 13);
    require(image.image_width == 120 && image.image_height == 60);
    require(document.source_offset({0, image.start}) == source.find("<img"));
    require(document.blocks[1].text == L"End.");
}

void html_breaks_and_visible_image_selection() {
    const auto document = read("<div><p>Before<br><br>After<br></p>"
        "<p>Left<img src='photo.png' alt='alternative'>Right</p></div>", doc::MarkdownMode::full);
    require(document.blocks.size() == 2);
    require(document.blocks[0].text == L"Before\n\nAfter\n");
    const auto& second = document.blocks[1];
    const auto& image = style(second, doc::InlineStyle::image);
    require(second.text == L"LeftalternativeRight");
    const doc::TextRange selection{{1, 0}, {1, second.text.size()}};
    require(document.selected_text(selection, doc::MarkdownMode::full) == L"LeftRight");
    require(document.selected_text(selection, doc::MarkdownMode::lightweight) == second.text);
    require(document.selected_text({{1, image.start + 1}, {1, image.start + image.length}}, doc::MarkdownMode::full).empty());
    require(document.selected_text({{0, 0}, {0, document.blocks[0].text.size()}}, doc::MarkdownMode::full) == L"Before\r\n\r\nAfter\r\n");
}

void html_disclosures_preserve_separate_summary_and_body_blocks() {
    constexpr std::string_view source = "Intro.\n\n<details><summary>Extra <em>information</em></summary>"
        "<p>Hidden body</p><details open><summary>Nested</summary><p>Nested body</p></details></details>\n\n"
        "<details open><p>Opened without a summary</p></details>\n\nAfter.\n\n"
        "```html\n<details><summary>Literal</summary></details>\n```\n";
    const auto model = read(source, doc::MarkdownMode::full);
    require(model.blocks.size() == 9);
    require(model.disclosures.size() == 3 && model.disclosures[0].summary == 1 && model.disclosures[0].end == 5 &&
        !model.disclosures[0].open && model.disclosures[1].open && model.disclosures[2].open);
    require(model.blocks[1].text == L"Extra information" && model.blocks[2].text == L"Hidden body");
    require(model.blocks[3].text == L"Nested" && model.blocks[4].text == L"Nested body");
    require(model.blocks[6].text == L"Opened without a summary" && model.blocks[7].text == L"After.");
    require(model.blocks[8].kind == doc::BlockKind::code && model.blocks[8].text.find(L"<details>") != std::wstring::npos);
    for (std::size_t index = 1; index < model.blocks.size(); ++index) {
        require(model.blocks[index - 1].source.start < model.blocks[index].source.start);
    }
    const auto raw = read(source);
    require(raw.disclosures.empty() && raw.blocks[1].text.find(L"<details>") != std::wstring::npos);

    constexpr std::string_view multiline = "<details>\n<summary>List</summary>\n\n- First item\n- Second item\n\n</details>\n\nOutside";
    const auto with_list = read(multiline, doc::MarkdownMode::full);
    require(with_list.disclosures.size() == 1 && with_list.disclosures.front().end == 3);
    require(with_list.blocks[1].text == L"First item" && !with_list.blocks[1].marker.empty() &&
        with_list.blocks[3].text == L"Outside");
}

void source_blocks_and_unused_whitespace() {
    constexpr std::string_view source = "\r\n# A\r\n\r\n***\r\n\r\n~~~\r\n\r\n~~~\r\n"
        "\r\n| \t | b |\r\n| --- | --- |\r\n| a | |\r\n\r\n# B\r\n";
    const auto document = read(source);
    require(document.blocks.size() == 6);
    require(document.blocks[0].source.start == 2);
    require(document.blocks[1].source.start == source.find("***"));
    require(document.blocks[1].source.end == source.find("***") + 3);
    require(document.blocks[2].source.start == source.find("~~~"));
    require(document.blocks[2].source.end == source.rfind("~~~") + 3);
    require(document.blocks[3].cells[0].length == 0);
    require(document.blocks[4].cells[1].length == 0);
    require(document.display_position(source.find("| --- |")) == doc::TextPosition{3, 2});
    require(document.display_position(source.size() + 999) == doc::TextPosition{5, 1});
    require(read("").blocks.empty());
    require(read("").source_offset({8, 90}) == 0);
    require(read(" \r\n\t\r\n").display_position(5) == doc::TextPosition{});
}

void empty_images_and_code_breaks() {
    constexpr std::string_view source = "before\r\n\r\n![](pic.png)\r\n\r\nA `q  \r\nr`\r\n";
    const auto document = read(source, doc::MarkdownMode::full);
    require(document.blocks.size() == 3);
    require(document.blocks[1].text == L"\ufffc");
    require(document.source_offset({1, 0}) == source.find("![]"));
    require(document.display_position(source.find("![]")) == doc::TextPosition{1, 0});
    require(document.blocks[2].text == L"A q   r");
    require(document.source_offset({2, 5}) == source.find("q  \r\n") + 3);
}

void mappings_stay_ordered() {
    std::mt19937 random(83);
    constexpr std::string_view pieces[] {"# ", "中文", "🚀", "**", "`", "\\", " ", "\r", "\n", "![](x)",
        " | ", "---", "<div>", "</div>", "<em>", "&#x1f680;", "> ", "\n~~~\n", "- ", "hello", "\n\n"};
    for (std::size_t run = 0; run < 600; ++run) {
        std::string source;
        for (unsigned piece = 0; piece < 60; ++piece) {
            source.append(pieces[random() % std::size(pieces)]);
        }
        for (const auto mode : {doc::MarkdownMode::lightweight, doc::MarkdownMode::full}) {
            const auto document = read(source, mode);
            std::size_t source_previous = 0;
            for (const auto& block : document.blocks) {
                require(block.source.start >= source_previous && block.source.start <= block.source.end);
                require(block.source.end <= source.size());
                source_previous = block.source.start;
                std::size_t input_end = 0, output_end = 0;
                for (const auto& mapping : block.mapping) {
                    if (mapping.start < input_end) {
                        std::cerr << "Source mapping moved backwards at generated case " << run
                            << " from " << input_end << " to " << mapping.start << " in block "
                            << static_cast<unsigned>(block.kind) << " with bounds " << block.source.start << "-"
                            << block.source.end << ":\n";
                        for (const unsigned char byte : source) {
                            std::cerr << std::hex << static_cast<unsigned>(byte) << ' ';
                        }
                        std::cerr << '\n';
                        for (const auto& segment : block.mapping) {
                            std::cerr << std::dec << segment.start << '-' << segment.end << '@'
                                << segment.display_start << '-' << segment.display_end << ' ';
                        }
                        std::cerr << '\n';
                    }
                    require(mapping.start >= input_end && mapping.start <= mapping.end && mapping.end <= source.size());
                    require(mapping.display_start == output_end && mapping.display_end > mapping.display_start);
                    input_end = mapping.end;
                    output_end = mapping.display_end;
                }
                require(output_end == block.text.size());
            }
        }
    }
}

int run_tests() {
    const struct { const char* name; void (*run)(); } tests[]{
        {"structured markdown", structured_markdown},
        {"UTF-8 source and UTF-16 display ranges", visible_positions},
        {"anchors and URI payloads", headings_anchors_and_link_payloads},
        {"search across inline styles", search_across_inline_styles},
        {"search respects presentation boundaries", search_respects_presentation_boundaries},
        {"independent preview limits", limits_are_independent},
        {"oversized preview preserves literal text and whole Unicode scalars", oversized_preview_keeps_literal_text_and_whole_scalars},
        {"raw HTML and markdown file types", raw_html_and_path_types},
        {"safe static HTML", safe_static_html},
        {"HTML table cells and source positions", html_tables_preserve_cells_and_source_ranges},
        {"HTML nested tables preserve cell and source order", html_nested_tables_keep_cell_ownership_and_source_order},
        {"HTML cell disclosures project visible ranges", table_disclosures_project_text_and_nested_grids},
        {"HTML table whitespace and folded end anchors", table_disclosures_survive_blank_lines_and_hide_end_anchors},
        {"HTML tables continue through blank lines inside Markdown containers", html_tables_cross_blank_lines_inside_markdown_containers},
        {"HTML table continuations keep sibling items, quotes and fences separate", html_table_continuations_respect_markdown_boundaries},
        {"Unclosed HTML tables leave later tables available", incomplete_tables_leave_later_table_continuations_available},
        {"HTML list and quotation structure", html_lists_and_quotes_preserve_structure},
        {"HTML preformatted code and literal whitespace", html_preformatted_code_preserves_literal_whitespace_and_mapping},
        {"HTML inline symbols and named fragments", html_inline_symbols_and_named_fragments},
        {"multiline HTML tags and comments", multiline_html_tags_and_comments_form_complete_tokens},
        {"HTML line breaks and visible image selection", html_breaks_and_visible_image_selection},
        {"HTML details keep summaries, nested bodies and source anchors", html_disclosures_preserve_separate_summary_and_body_blocks},
        {"source ranges around empty blocks", source_blocks_and_unused_whitespace},
        {"empty image anchors and literal code spaces", empty_images_and_code_breaks},
        {"ordered input and display ranges", mappings_stay_ordered},
    };
    bool passed = true;
    for (const auto& test : tests) {
        try {
            test.run();
            std::cout << "PASS " << test.name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << " at " << error.what() << '\n';
            passed = false;
        }
    }
    return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace

int main() { return run_tests(); }
