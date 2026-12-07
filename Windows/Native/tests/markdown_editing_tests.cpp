#include "document/document_statistics.h"
#include "document/markdown_editing.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <utility>

namespace {

namespace doc = easymarkdown::document;
using enum doc::MarkdownCommand;

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

doc::ByteRange selection_of(std::string_view text, std::string_view needle) {
    const auto position = text.find(needle);
    require(position != std::string_view::npos);
    return {position, needle.size()};
}

struct Result {
    std::string text;
    doc::ByteRange selection;
    [[nodiscard]] std::string_view selected() const {
        return std::string_view(text).substr(selection.start, selection.length);
    }
};

Result apply(doc::MarkdownCommand command, std::string_view text, doc::ByteRange selection,
    int level = 1, std::optional<doc::LineEnding> line_ending = std::nullopt,
    doc::MarkdownEditingLanguage language = doc::MarkdownEditingLanguage::simplified_chinese) {
    const auto edit = doc::edit_markdown(command, text, selection, level, line_ending, language);
    require(edit.range.start <= text.size() && edit.range.length <= text.size() - edit.range.start);
    auto result = std::string(text);
    result.replace(edit.range.start, edit.range.length, edit.replacement);
    require(edit.selection.start <= result.size() && edit.selection.length <= result.size() - edit.selection.start);
    return {std::move(result), edit.selection};
}

void inline_formatting_preserves_unicode_and_toggles() {
    constexpr std::string_view input = "前面 📝 中文内容 后面";
    const auto original = selection_of(input, "📝 中文内容");
    const auto formatted = apply(bold, input, original);
    require(formatted.text == "前面 **📝 中文内容** 后面");
    require(formatted.selected() == "📝 中文内容");
    const auto restored = apply(bold, formatted.text, formatted.selection);
    require(restored.text == input && restored.selection == original);

    const auto combined = apply(italic, formatted.text, formatted.selection);
    require(combined.text == "前面 ***📝 中文内容*** 后面");
    require(apply(italic, combined.text, combined.selection).text == formatted.text);

    const auto crossed = apply(strikethrough, input, original);
    require(crossed.text == "前面 ~~📝 中文内容~~ 后面");
    require(apply(strikethrough, crossed.text, selection_of(crossed.text, "~~📝 中文内容~~")).text == input);
    const auto empty = apply(bold, "前后", {std::string_view("前").size(), 0});
    require(empty.text == "前**粗体文字**后" && empty.selected() == "粗体文字");
}

void empty_selection_inserts_editable_placeholders() {
    const auto title = apply(heading, "", {}, 2);
    require(title.text == "## 标题" && title.selected() == "标题");
    const auto code = apply(inline_code, "文字", {std::string_view("文字").size(), 0});
    require(code.text == "文字`代码`" && code.selected() == "代码");
    const auto quoted = apply(quote, "甲\r\n\r\n乙", {std::string_view("甲\r\n").size(), 0});
    require(quoted.text == "甲\r\n> 引用文字\r\n乙" && quoted.selected() == "引用文字");
    const auto final_line = apply(task_list, "甲\n", {std::string_view("甲\n").size(), 0});
    require(final_line.text == "甲\n- [ ] 列表项" && final_line.selected() == "列表项");
}

void multiline_prefixes_exclude_next_unselected_line() {
    constexpr std::string_view input = "第一行\n第二行\n不选中的行\n";
    const auto formatted = apply(quote, input, selection_of(input, "第一行\n第二行\n"));
    require(formatted.text == "> 第一行\n> 第二行\n不选中的行\n");
    require(formatted.selected() == "> 第一行\n> 第二行");
    require(apply(quote, formatted.text, formatted.selection).text == input);

    const auto full = apply(quote, "one\nX", {0, 5});
    require(full.text == "> one\n> X");
}

void heading_and_list_conversion_does_not_stack_prefixes() {
    const auto title = apply(heading, "# 标题\n正文", {2, 0}, 3);
    require(title.text == "### 标题\n正文");
    require(title.selection == (doc::ByteRange{4, 0}));
    require(apply(paragraph, title.text, title.selection).text == "标题\n正文");
    require(apply(heading, title.text, title.selection, 3).text == "标题\n正文");
    require(apply(heading, "正文", {0, 0}, 10).text == "###### 正文");
    require(apply(heading, "正文", {0, 0}, -1).text == "# 正文");

    constexpr std::string_view input = "- [x] 第一项\n- 第二项\n\n- 第三项";
    const auto numbered = apply(ordered_list, input, {0, input.size()});
    require(numbered.text == "1. 第一项\n2. 第二项\n\n3. 第三项");
    require(apply(ordered_list, numbered.text, numbered.selection).text == "第一项\n第二项\n\n第三项");

    constexpr std::string_view mixed_lists = "\t2) 第一项\n  + [X] 第二项\n   * 第三项";
    require(apply(bullet_list, mixed_lists, {0, mixed_lists.size()}).text == "\t- 第一项\n  - 第二项\n   - 第三项");
    constexpr std::string_view task_items = " - [ ] 第一项\n - [X] 第二项";
    require(apply(task_list, task_items, {0, task_items.size()}).text == " 第一项\n 第二项");
}

void crlf_and_indentation_survive_line_commands() {
    constexpr std::string_view input = "  第一项\r\n  第二项\r\n第三项";
    const auto selected = selection_of(input, "  第一项\r\n  第二项\r\n");
    require(apply(task_list, input, selected).text == "  - [ ] 第一项\r\n  - [ ] 第二项\r\n第三项");
    constexpr std::string_view mixed = "甲\r\n乙\n丙\r终点";
    require(apply(quote, mixed, selection_of(mixed, "甲\r\n乙\n丙\r")).text == "> 甲\r\n> 乙\n> 丙\r终点");
    require(apply(horizontal_rule, "甲\r乙", {0, 0}).text == "甲\r\r---\r\r乙");
    require(apply(code_block, "甲", {0, 0}, 1, doc::LineEnding::crlf).text == "```\r\n甲\r\n```\r\n");
}

void code_uses_safe_delimiters() {
    const auto inline_text = apply(inline_code, "a`b", {0, 3});
    require(inline_text.text == "``a`b``" && inline_text.selected() == "a`b");
    const auto padding = apply(inline_code, "`a`", {0, 3});
    require(padding.text == "`` `a` ``" && padding.selected() == "`a`");
    require(apply(inline_code, "   ", {0, 3}).text == "`   `");
    require(apply(inline_code, " 文 ", {0, std::string_view(" 文 ").size()}).text == "`  文  `");

    constexpr std::string_view nested = "```swift\nprint(1)\n```";
    const auto block = apply(code_block, nested, {0, nested.size()});
    require(block.text == "````\n```swift\nprint(1)\n```\n````\n" && block.selected() == nested);
    const auto inside = apply(code_block, "甲\n\n乙\n后", {std::string_view("甲\n\n").size(), 0});
    require(inside.text == "甲\n\n```\n乙\n```\n后" && inside.selected() == "乙\n");
}

void links_tables_and_dividers_keep_user_content() {
    constexpr std::string_view label = "链接[一]";
    const auto link_text = apply(link, label, {0, label.size()});
    require(link_text.text == "[链接\\[一\\]](https://example.com)" && link_text.selected() == "https://example.com");
    constexpr std::string_view path = "[图\\像]";
    const auto image_text = apply(image, path, {0, path.size()});
    require(image_text.text == "![\\[图\\\\像\\]](图片路径)" && image_text.selected() == "图片路径");
    require(apply(image, "", {}).text == "![图片说明](图片路径)");
    constexpr std::string_view table_input = "A|B\r\nC\rD\n";
    const auto table_text = apply(table, table_input, {0, table_input.size()});
    require(table_text.text == "| 标题 1 | 标题 2 |\r\n| --- | --- |\r\n| A\\|B C D  | 内容 |\r\n\r\n");
    require(table_text.selected() == "A\\|B C D ");
    constexpr std::string_view prose = "保留这段\n下一段";
    const auto divider = apply(horizontal_rule, prose, selection_of(prose, "保留这段"));
    require(divider.text == "保留这段\n\n---\n\n下一段");
    require(divider.selection == (doc::ByteRange{std::string_view("保留这段\n\n---\n\n").size(), 0}));
}

void byte_ranges_never_split_unicode_or_crlf() {
    constexpr std::string_view input = "甲📝乙";
    const auto emoji = selection_of(input, "📝");
    const auto partial = apply(bold, input, {emoji.start + 1, 1});
    require(partial.text == "甲**📝**乙" && partial.selected() == "📝");
    require(apply(italic, input, {emoji.start + 1, 0}).text == "甲*斜体文字*📝乙");
    require(apply(bold, input, {std::string_view::npos, std::string_view::npos}).text == "甲📝乙**粗体文字**");
    require(apply(bold, "甲\r\n乙", {std::string_view("甲\r").size(), 0}).text == "甲**粗体文字**\r\n乙");

    const auto edit = doc::edit_markdown(quote, "上一行\n第二行\n尾行", {std::string_view("上一行\n").size(), 0});
    require(edit.range == selection_of("上一行\n第二行\n尾行", "第二行\n"));
    require(edit.replacement == "> 第二行\n");
}

void placeholders_follow_application_language() {
    using enum doc::MarkdownEditingLanguage;
    const auto english_image = apply(image, "", {}, 1, std::nullopt, english);
    require(english_image.text == "![Image description](Image path)" && english_image.selected() == "Image path");
    require(apply(ordered_list, "", {}, 1, std::nullopt, english).text == "1. List item");
    require(apply(heading, "", {}, 3, std::nullopt, english).text == "### Heading");
    require(apply(code_block, "", {}, 1, std::nullopt, english).text == "```\ncode\n```\n");
    require(apply(bold, "", {}, 1, std::nullopt, english).text == "**Bold text**");
    const auto traditional_table = apply(table, "", {}, 1, std::nullopt, traditional_chinese);
    require(traditional_table.text == "| 標題 1 | 標題 2 |\n| --- | --- |\n| 內容 | 內容 |\n\n");
    require(traditional_table.selected() == "內容");
    require(apply(italic, "", {}, 1, std::nullopt, traditional_chinese).text == "*斜體文字*");
}

void statistics_count_logical_lines_and_graphemes() {
    const auto expect = [](std::string_view text, std::size_t lines, std::size_t count) {
        auto index = doc::DocumentStatisticsIndex(text);
        require(index.statistics(text, {}) == (doc::DocumentStatistics{{lines, count}, std::nullopt}));
    };
    expect("", 1, 0);
    expect(" \t\n\r\n\u0085\u2028\u2029\u00A0\u3000", 6, 0);
    expect("甲\n乙\n", 3, 2);
    expect("甲\r\n乙\r尾", 3, 3);
    expect("🧑🏽‍💻👨‍👩‍👧‍👦🇨🇳e\u0301中文 #!", 1, 8);
    expect("🇨 🇳", 1, 2);
    expect("क्‍षक्ष", 1, 2);
    expect("\u1100\u1161\u11A8가\u11A8", 1, 2);
    expect("\u0600ا\u093F\r\n\t", 2, 1);
    expect("\xF0\x9F" "x", 1, 3);
}

void statistics_count_merged_selection_lines_and_graphemes() {
    constexpr std::string_view text = "甲\r\n乙\n \t\n🧑🏽‍💻e\u0301\n";
    auto index = doc::DocumentStatisticsIndex(text);
    const auto expect = [&](doc::ByteRange bytes, std::size_t lines, std::size_t graphemes) {
        require(index.statistics(text, std::span(&bytes, 1)).selection == (doc::TextStatistics{lines, graphemes}));
    };
    expect(selection_of(text, "甲\r\n"), 1, 1);
    expect(selection_of(text, "甲\r\n乙"), 2, 2);
    expect(selection_of(text, " \t\n"), 1, 0);
    expect(selection_of(text, "🧑🏽‍💻e\u0301"), 1, 2);
    expect({selection_of(text, "🧑🏽‍💻").start + 2, 1}, 1, 1);
    expect({1, std::string_view::npos}, 4, 4);
    expect({4, 1}, 1, 0);
    const doc::ByteRange empty[]{{4, 0}, {std::string_view::npos, 1}};
    require(!index.statistics(text, empty).selection);

    constexpr std::string_view joined = "甲乙丙\n丁戊\n己庚\n";
    index.rebuild(joined);
    const doc::ByteRange ranges[]{selection_of(joined, "乙丙\n丁"), selection_of(joined, "甲乙丙"),
        selection_of(joined, "戊"), selection_of(joined, "庚"), {std::string_view::npos, 10}};
    require(index.statistics(joined, ranges).selection == (doc::TextStatistics{3, 6}));
    const doc::ByteRange same_line[]{selection_of(joined, "丙"), selection_of(joined, "甲")};
    require(index.statistics(joined, same_line).selection == (doc::TextStatistics{1, 2}));
    const doc::ByteRange same_character[]{{2, 1}, {0, 1}};
    require(index.statistics(joined, same_character).selection == (doc::TextStatistics{1, 1}));
}

void statistics_incremental_updates_match_recount() {
    std::string text;
    for (int index = 0; index < 2'000; ++index) {
        text.append("甲🧑🏽‍💻e\u0301 🇨🇳\r\n");
    }
    const auto original = text;
    auto index = doc::DocumentStatisticsIndex(text);
    const std::string_view replacements[]{"", "\u0301", "\u200d👩", "🇨", "\r", "\n", "\t ", "中文👨‍👩‍👧‍👦"};
    std::vector<std::pair<doc::ByteRange, std::string>> undo;
    std::size_t random = 91;
    for (std::size_t step = 0; step < 160; ++step) {
        random = random * 6364136223846793005ULL + 1;
        auto start = random % text.size();
        while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) {
            --start;
        }
        auto end = start + (step % 3 == 0 ? 0 : 1);
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
            ++end;
        }
        const auto inserted = replacements[step % std::size(replacements)];
        const auto removed = end - start;
        undo.emplace_back(doc::ByteRange{start, inserted.size()}, text.substr(start, removed));
        text.replace(start, removed, inserted);
        index.apply_edit(text, {start, inserted.size()}, removed);
        auto rebuilt = doc::DocumentStatisticsIndex(text);
        require(index.total() == rebuilt.total());
        const doc::ByteRange selected[]{{start, 20}, {text.size() - 8, 8}};
        require(index.statistics(text, selected) == rebuilt.statistics(text, selected));
        require(index.last_edit_scanned_bytes() < 20'000);
        require(index.last_selection_scanned_bytes() < 20'000);
    }
    for (auto edit = undo.rbegin(); edit != undo.rend(); ++edit) {
        const auto& [range, replacement] = *edit;
        text.replace(range.start, range.length, replacement);
        index.apply_edit(text, {range.start, replacement.size()}, range.length);
        require(index.total() == doc::DocumentStatisticsIndex(text).total());
    }
    require(text == original);
    const auto old_size = text.size();
    text = "全部\r\n替换🧑🏽‍💻";
    index.apply_edit(text, {0, text.size()}, old_size);
    require(index.total() == (doc::TextStatistics{2, 5}));
    index.apply_edit("更长的纯文本", {0, 0}, 0);
    require(index.total() == (doc::TextStatistics{1, 6}));
}

void statistics_long_character_sequences_keep_correct_edit_boundaries() {
    std::string flags;
    for (std::size_t index = 0; index < 10'001; ++index) {
        flags += "🇨";
    }
    auto statistics = doc::DocumentStatisticsIndex(flags);
    require(statistics.total().character_count == 5'001);
    flags.insert(0, "🇳");
    statistics.apply_edit(flags, {0, 4}, 0);
    require(statistics.total() == doc::DocumentStatisticsIndex(flags).total());
    require(statistics.total().character_count == 5'001);

    std::string combined = "e";
    for (int index = 0; index < 10'000; ++index) {
        combined += "\u0301";
    }
    combined += "尾";
    statistics.rebuild(combined);
    require(statistics.total().character_count == 2);
    const doc::ByteRange middle[]{{9'001, 1}};
    require(statistics.statistics(combined, middle).selection == (doc::TextStatistics{1, 1}));
}

void statistics_scan_chunked_text_without_reading_the_document_suffix() {
    struct Chunks {
        std::string text;
        std::array<char, 23> scratch{};
        std::size_t bytes_loaded{};

        static std::string_view read(void* context, std::size_t position, std::size_t maximum) {
            auto& state = *static_cast<Chunks*>(context);
            const auto length = std::min(maximum, state.scratch.size());
            std::copy_n(state.text.data() + position, length, state.scratch.data());
            state.bytes_loaded += length;
            return {state.scratch.data(), length};
        }

        [[nodiscard]] doc::StatisticsText view() { return {text.size(), this, &read}; }
    } chunks;
    for (int row = 0; row < 10'000; ++row) {
        chunks.text.append("甲🧑🏽‍💻e\u0301\r\n");
    }
    auto index = doc::DocumentStatisticsIndex(chunks.view());
    require(index.total() == (doc::TextStatistics{10'001, 30'000}));
    chunks.text.insert(0, "前");
    chunks.bytes_loaded = 0;
    index.apply_edit(chunks.view(), {0, std::string_view("前").size()}, 0);
    const doc::ByteRange selections[]{{0, 6}, {chunks.text.size() - 2, 2}};
    const auto selected = index.statistics(chunks.view(), selections);
    require(selected == (doc::DocumentStatistics{{10'001, 30'001}, doc::TextStatistics{2, 2}}));
    require(chunks.bytes_loaded < 30'000);
}

} // namespace

int main() {
    const std::pair<const char*, void (*)()> cases[]{
        {"inline formatting and toggling", inline_formatting_preserves_unicode_and_toggles},
        {"editable placeholders", empty_selection_inserts_editable_placeholders},
        {"multiline prefixes", multiline_prefixes_exclude_next_unselected_line},
        {"heading and list conversion", heading_and_list_conversion_does_not_stack_prefixes},
        {"line ending and indentation preservation", crlf_and_indentation_survive_line_commands},
        {"safe code delimiters", code_uses_safe_delimiters},
        {"links, images, tables, and separators", links_tables_and_dividers_keep_user_content},
        {"Unicode and CRLF byte ranges", byte_ranges_never_split_unicode_or_crlf},
        {"localized editable placeholders", placeholders_follow_application_language},
        {"Unicode document statistics", statistics_count_logical_lines_and_graphemes},
        {"merged selection statistics", statistics_count_merged_selection_lines_and_graphemes},
        {"incremental statistics and undo", statistics_incremental_updates_match_recount},
        {"long grapheme sequences", statistics_long_character_sequences_keep_correct_edit_boundaries},
        {"incremental statistics over chunked source text", statistics_scan_chunked_text_without_reading_the_document_suffix},
    };
    for (const auto& [name, test] : cases) {
        try {
            test();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            return EXIT_FAILURE;
        }
    }
    return EXIT_SUCCESS;
}
