#include "document/markdown.h"
#include "reader/document_link.h"
#include "reader/reader_layout.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

namespace document = easymarkdown::document;
namespace reader = easymarkdown::reader;

void check(bool condition, const char* scenario) {
    if (!condition) throw std::runtime_error(scenario);
}

void check_viewport_layout() {
    std::string markdown = "# Start\n\n";
    for (int index = 0; index < 900; ++index) {
        markdown += "Separate words wrap across an ordinary reading page, especially with a narrow window.\n\n";
    }
    const auto model = document::parse_markdown(markdown, document::MarkdownMode::lightweight);
    check(model && model->blocks.size() == 901, "parse a long document");
    reader::ReaderLayout layout(*model);
    check(layout.ready(), "create the DirectWrite factory");
    layout.resize(620);
    const auto start = layout.prepare(0, 600);
    check(start == 0 && layout.cache_size() < 50, "only lay out the first viewport and its surroundings");

    const auto target = layout.first_unit(610);
    auto scroll = layout.prepare(layout.top(target), 600);
    check(layout.unit_at(scroll) == target, "jump to the requested block outside the viewport");
    check(layout.cache_size() < 50 && !layout.cached(0), "evict the previous viewport after jumping");
    const auto anchor = layout.anchor_at(scroll);
    layout.resize(370);
    scroll = layout.prepare(layout.offset_of(anchor), 520);
    check(layout.unit_at(scroll) == target && layout.cache_size() < 50, "retain the block anchor when width changes");
    check(layout.cached(target) && layout.cached(target)->runs.front().text, "lay out the current text with DirectWrite");
}

void check_tables_and_full_presentation() {
    const std::string markdown = "# 中文 🚀\n\n| A | B | C |\n| :-- | :-: | --: |\n| 左 | 居中 | 右 |\n\n"
        "```cpp\nint main() { return 3; }\n```\n\n![小图](cat.png)\n";
    const auto model = document::parse_markdown(markdown, document::MarkdownMode::full);
    check(model && model->blocks.size() == 5, "parse the heading, table, code and image");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.resize(550);
    static_cast<void>(layout.prepare(0, 600));
    const auto& header = layout.measure(layout.first_unit(1));
    const auto& row = layout.measure(layout.first_unit(2));
    check(header.runs.size() == 3 && row.runs.size() == 3, "create three DirectWrite table cells per row");
    for (std::size_t column = 0; column < row.runs.size(); ++column) {
        check(header.runs[column].x == row.runs[column].x && row.runs[column].text, "keep column boundaries aligned");
    }
    check(row.runs[0].text->GetTextAlignment() == DWRITE_TEXT_ALIGNMENT_LEADING, "keep the first column left-aligned");
    check(row.runs[1].text->GetTextAlignment() == DWRITE_TEXT_ALIGNMENT_CENTER, "keep the middle column centered");
    check(row.runs[2].text->GetTextAlignment() == DWRITE_TEXT_ALIGNMENT_TRAILING, "keep the last column right-aligned");

    const auto& code = layout.measure(layout.first_unit(3));
    check(code.copy_button.right > code.copy_button.left && !code.runs.front().colors.empty(),
        "give fenced code a copy target and syntax colors in full presentation");
    const auto image_unit = layout.first_unit(4);
    const float old_height = layout.measure(image_unit).height;
    layout.set_image_size(L"cat.png", D2D1::SizeF(100, 80));
    const auto& image = layout.measure(image_unit);
    check(image.images.size() == 1 && image.height > old_height && image.body_height >= 80,
        "measured image height participates in document flow");

    layout.set_full(false);
    const auto& plain_code = layout.measure(layout.first_unit(3));
    check(plain_code.copy_button.right == 0 && plain_code.runs.front().colors.empty(), "omit code tools in lightweight reading");
    check(layout.measure(image_unit).images.empty(), "retain only alternative text in lightweight reading");
}

bool uses_font(const reader::TextRunLayout& run, UINT32 position, std::wstring_view expected) {
    wchar_t name[128]{};
    return run.text && SUCCEEDED(run.text->GetFontFamilyName(position, name, static_cast<UINT32>(std::size(name)))) && name == expected;
}

void check_reading_font() {
    const std::string markdown = "# Heading\n\nBody has `code` here.\n\n```\nplain code\n```";
    auto model = document::parse_markdown(markdown, document::MarkdownMode::full);
    check(model && model->blocks.size() == 3, "parse a heading, ordinary text, inline code and fenced code");
    reader::ReaderLayout layout(*model);
    layout.resize(480);
    const auto paragraph = layout.first_unit(1);
    const auto code = layout.first_unit(2);
    check(uses_font(layout.measure(paragraph).runs.front(), 0, L"Segoe UI"), "start in the default reading font");
    check(layout.set_formatting(16, 760, L"Times New Roman") && !layout.cached(paragraph), "reflow when only the family changes");
    check(uses_font(layout.measure(0).runs.front(), 0, L"Times New Roman"), "apply the reading family to headings");
    const auto& run = layout.measure(paragraph).runs.front();
    check(uses_font(run, 0, L"Times New Roman") && uses_font(run, 9, L"Consolas"), "keep inline code monospaced in the new font");
    check(uses_font(layout.measure(code).runs.front(), 0, L"Consolas"), "keep code blocks monospaced");
    check(!layout.set_formatting(16, 760, L"Times New Roman"), "reuse layouts for unchanged preferences");
    auto replacement = document::parse_markdown(markdown + "\n\nAnother paragraph.", document::MarkdownMode::full);
    check(replacement && layout.replace_document(*model, std::move(*replacement)), "refresh the document layout");
    check(uses_font(layout.measure(paragraph).runs.front(), 0, L"Times New Roman"), "keep the reading font after refresh");
    check(layout.set_formatting(16, 760, L"EasyMarkdown Missing Test Font"), "reflow when the configured font is unavailable");
    check(uses_font(layout.measure(paragraph).runs.front(), 0, L"Segoe UI"), "fall back to the default reading font");

    document::MarkdownDocument plain;
    plain.blocks.push_back({.kind = document::BlockKind::plain_text, .text = L"Plain preview text"});
    reader::ReaderLayout preview(plain);
    preview.resize(480);
    check(uses_font(preview.measure(0).runs.front(), 0, L"Segoe UI"), "use the default document font in the plain preview");
    check(preview.set_formatting(16, 760, L"Times New Roman") &&
        uses_font(preview.measure(0).runs.front(), 0, L"Times New Roman"), "use the configured document font in the plain preview");
}

void check_image_feedback_geometry() {
    const auto model = document::parse_markdown("![one](one.png)\n\n![two](two.png)\n", document::MarkdownMode::full);
    check(model && model->blocks.size() == 2, "parse both image references");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.set_image_feedback(true);
    layout.resize(450);
    const auto& pending = layout.measure(0);
    check(pending.images.size() == 1 && pending.images.front().bitmap_size.width == 0 && pending.body_height >= 64,
        "reserve visible status space before an image is decoded");
    const auto prior_height = pending.height;
    layout.set_image_size(L"one.png", D2D1::SizeF(10, 3));
    const auto& loaded = layout.measure(0);
    check(loaded.height < prior_height && loaded.images.front().bitmap_size.width == 10 && loaded.images.front().bitmap_size.height == 3,
        "small loaded images retain their real aspect ratio without the placeholder space");
    layout.set_image_size(L"one.png", D2D1::SizeF(10, 80));
    const auto& changed = layout.measure(0);
    check(changed.images.front().bitmap_size.height == 80 && changed.body_height >= 80,
        "remeasure a decoded image when its intrinsic dimensions change");
    layout.set_image_size(L"one.png", D2D1::SizeF(120, 1'800));
    const auto& long_image = layout.measure(0);
    check(long_image.images.front().bitmap_size.width == 120 && long_image.images.front().bitmap_size.height == 1'800 &&
        long_image.body_height >= 1'800, "preserve the natural width and scrollable height of a long image");
}

void check_html_image_cell_geometry() {
    const auto model = document::parse_markdown("<table><tr><td>Before <img src='photo.png' alt='photo' width='80'> After</td>"
        "<td><img src='photo.png' height='30' alt='another'></td></tr></table>", document::MarkdownMode::full);
    check(model && model->blocks.size() == 1, "parse images inside individual HTML cells");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.resize(600);
    layout.set_image_size(L"photo.png", D2D1::SizeF(100, 50));
    const auto& row = layout.measure(0);
    check(row.images.size() == 2 && row.table_cells.size() == 2, "retain two independent inline placements");
    const auto& first = row.images[0];
    const auto& second = row.images[1];
    check(first.bitmap_size.width == 80 && first.bitmap_size.height == 40 && second.bitmap_size.width == 60 && second.bitmap_size.height == 30,
        "respect author-specified image dimensions and preserve aspect ratio when one dimension is absent");
    check(first.bounds.left >= row.table_cells[0].left && first.bounds.right <= row.table_cells[0].right &&
        second.bounds.left >= row.table_cells[1].left && second.bounds.right <= row.table_cells[1].right,
        "lay out each image inside its own table cell");
    check(first.bounds.top >= 0.0F && second.bounds.top >= 0.0F && first.bounds.bottom <= row.body_height &&
        second.bounds.bottom <= row.body_height, "include inline image height in the table row");
    FLOAT before_x{}, before_y{}, after_x{}, after_y{};
    DWRITE_HIT_TEST_METRICS metrics{};
    const auto& block = model->blocks.front();
    const auto& run = row.runs.front();
    check(SUCCEEDED(run.text->HitTestTextPosition(0, FALSE, &before_x, &before_y, &metrics)) &&
        SUCCEEDED(run.text->HitTestTextPosition(static_cast<UINT32>(block.text.find(L"After")), FALSE, &after_x, &after_y, &metrics)) &&
        run.x + before_x < first.bounds.left && (run.x + after_x >= first.bounds.right || after_y > before_y),
        "preserve inline source order around the image");
}

void check_html_table_spans_align_and_do_not_split_text() {
    const auto model = document::parse_markdown("<table><tr><th colspan='2'>Group</th><th>Total</th></tr>"
        "<tr><td rowspan='2'>Left</td><td>Middle</td><td>1</td></tr><tr><td>Next</td><td>2</td></tr></table>",
        document::MarkdownMode::full);
    check(model && model->blocks.size() == 3, "parse all HTML table rows");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.resize(550);
    static_cast<void>(layout.prepare(0, 600));
    const auto& header = layout.measure(0);
    const auto& row = layout.measure(1);
    const auto& continuation = layout.measure(2);
    check(header.runs.size() == 2 && row.runs.size() == 3 && continuation.runs.size() == 3, "preserve the spanned column layout");
    check(header.runs[0].width > row.runs[0].width * 1.8F && header.runs[1].x == row.runs[2].x,
        "a colspan occupies two aligned columns");
    check(continuation.runs[0].x == row.runs[1].x && continuation.runs[1].x == row.runs[2].x,
        "a continuing rowspan reserves its original column");
    check(!continuation.runs[2].text, "rowspan continuation has no duplicate text layout");

    const auto wide = document::parse_markdown("<table><tr><td>" + std::string(460000, 'x') +
        "</td><td>Short</td></tr></table>", document::MarkdownMode::full);
    check(wide && wide->blocks.size() == 1, "parse an oversized table cell");
    reader::ReaderLayout wide_layout(*wide);
    wide_layout.resize(600);
    check(wide_layout.size() == 1, "keep even a long table row in one horizontal band");
    const auto& long_row = wide_layout.measure(0);
    check(long_row.runs.size() >= 2 && long_row.runs.front().text && long_row.runs.back().text &&
        long_row.runs.back().y == long_row.runs.front().y && long_row.runs.back().start == wide->blocks[0].cells[1].start,
        "a long first cell must not move the short cell beneath it");
    for (const auto& run : long_row.runs) {
        check(run.end - run.start <= 2048, "keep individual DirectWrite layouts bounded");
    }

    const auto mixed = document::parse_markdown("<table><tr><td rowspan='2'>Body</td><td>Text</td></tr>"
        "<tr><th><strong>Header</strong></th></tr></table>", document::MarkdownMode::full);
    check(mixed && mixed->blocks.size() == 2, "parse a header beside a normal rowspan");
    reader::ReaderLayout mixed_layout(*mixed);
    const auto& mixed_row = mixed_layout.measure(1);
    check(mixed_row.table_cells.size() == 2 && mixed_row.table_cells[0].header && !mixed_row.table_cells[1].header,
        "preserve individual table cell backgrounds in a mixed row");
    DWRITE_FONT_WEIGHT weight{};
    check(mixed_row.runs[0].text && SUCCEEDED(mixed_row.runs[0].text->GetFontWeight(0, &weight)) &&
        weight == DWRITE_FONT_WEIGHT_BOLD, "a bold span in a mixed header retains its own font weight");
}

void check_html_inline_typography() {
    const auto model = document::parse_markdown("H<sub>2</sub>O x<sup>2</sup> <mark>Highlight</mark> <small>Note</small>",
        document::MarkdownMode::full);
    check(model && model->blocks.size() == 1, "parse HTML inline typography");
    reader::ReaderLayout layout(*model);
    const auto& run = layout.measure(0).runs.front();
    Microsoft::WRL::ComPtr<IDWriteTypography> sub, super;
    check(run.text && SUCCEEDED(run.text->GetTypography(1, &sub)) && SUCCEEDED(run.text->GetTypography(5, &super)),
        "configure DirectWrite's subscript and superscript typography");
    DWRITE_FONT_FEATURE feature{};
    check(sub && SUCCEEDED(sub->GetFontFeature(0, &feature)) && feature.nameTag == DWRITE_FONT_FEATURE_TAG_SUBSCRIPT,
        "use subscript glyphs");
    check(super && SUCCEEDED(super->GetFontFeature(0, &feature)) && feature.nameTag == DWRITE_FONT_FEATURE_TAG_SUPERSCRIPT,
        "use superscript glyphs");
    const auto text = model->blocks.front().text;
    FLOAT reduced{}, normal{};
    check(SUCCEEDED(run.text->GetFontSize(static_cast<UINT32>(text.find(L"Note")), &reduced)) &&
        SUCCEEDED(run.text->GetFontSize(0, &normal)) && reduced < normal, "small text uses a reduced font size");
    check(run.highlights.size() == 1 && run.highlights.front().length == 9, "retain the mark range for the paint layer");
}

void check_nested_table_geometry() {
    const auto model = document::parse_markdown("<table><tr><td>Before<table><tr><th>One</th><th>Two</th></tr>"
        "<tr><td>Three</td><td>Four</td></tr></table>After</td><td>Outside</td></tr></table>", document::MarkdownMode::full);
    check(model && model->blocks.size() == 1, "a nested table lives inside its parent row");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.resize(650);
    const auto& row = layout.measure(0);
    check(row.runs.size() == 7 && row.table_cells.size() == 6, "make individual text and border geometry for both grids");
    const auto& before = row.runs[0];
    const auto& one = row.runs[1];
    const auto& two = row.runs[2];
    const auto& three = row.runs[3];
    const auto& four = row.runs[4];
    const auto& after = row.runs[5];
    const auto& outside = row.runs[6];
    check(before.y < one.y && one.y == two.y && one.y < three.y && three.y == four.y && four.y < after.y,
        "place the inner rows between the cell's own paragraphs");
    check(before.y == outside.y && one.x == three.x && two.x == four.x && two.x + two.width < outside.x,
        "align nested columns within their containing cell");
    layout.resize(340);
    const auto& narrow = layout.measure(0);
    const auto inner_view = layout.horizontal_geometry(0, narrow, 0);
    const auto outer_view = layout.horizontal_geometry(0, narrow, document::no_table);
    check(layout.horizontal_range(0) == 0 && layout.horizontal_range(0, 0) > 20,
        "a wide nested table has its own horizontal range inside the parent cell");
    check(layout.set_horizontal_offset(0, 35, 0), "move only the nested table's contents");
    const auto moved = layout.horizontal_geometry(0, narrow, 0);
    check(moved.left == inner_view.left && moved.right == inner_view.right && moved.offset == 35 && outer_view.offset == 0,
        "clip nested content to the cell without shifting its parent or its sibling");
    const auto height = layout.total_height();
    layout.discard_viewport();
    check(layout.cache_size() == 0 && layout.total_height() == height, "reclaim DirectWrite layouts without discarding measured heights");
    const auto& resumed = layout.measure(0);
    const auto restored = layout.horizontal_geometry(0, resumed, 0);
    check(restored.offset == moved.offset && restored.left == moved.left && restored.right == moved.right,
        "keep the inner table's independent horizontal position when rebuilding the viewport");
}

void check_distant_nested_table() {
    std::string source = "[Jump to the fragment](#named-destination)\r\n\r\n";
    for (int index = 0; index < 110; ++index) source += "A paragraph before the named destination.\r\n\r\n";
    source += "<table><tr><td><details><summary>More</summary>\r\n\r\n"
        "<table><tr><th>First</th><th>Second</th></tr><tr><td>Cell needle<span id=\"named-destination\"></span></td>"
        "<td>Separate entry</td></tr></table>\r\n\r\n</details></td><td>Outer side</td></tr></table>";
    const auto full = document::parse_markdown(source, document::MarkdownMode::full);
    check(full && full->blocks.size() == 112, "parse a distant nested table after ordinary paragraphs");
    const auto folded = full->with_visible_disclosures({false}, L"Details");
    reader::ReaderLayout layout(folded);
    layout.set_full(true);
    layout.set_image_feedback(true);
    layout.resize(900);
    static_cast<void>(layout.prepare(0, 640));
    const auto unit = layout.first_unit(111);
    check(layout.measure(unit).disclosures.size() == 1, "lay out the folded nested table after the first viewport");
}

void check_unicode_fragment_boundaries() {
    document::MarkdownDocument model;
    document::MarkdownBlock block;
    block.kind = document::BlockKind::paragraph;
    block.text = std::wstring(2047, L'x') + L"🚀" + std::wstring(4000, L'x');
    model.blocks.push_back(std::move(block));
    reader::ReaderLayout layout(model);
    check(layout.size() == 3 && layout.flow(0).end == 2047, "never split an Emoji surrogate pair between layouts");
    check(layout.unit_for({0, 2047}) == 1 && layout.unit_for({0, 2049}) == 1, "find the correct layout for a UTF-16 position");
}

void check_horizontal_reading() {
    const auto model = document::parse_markdown("```cpp\nint " + std::string(6200, 'x') + " = 17;\nshort line\n```\n\n"
        "| First | Second | Third | Fourth | Fifth | Sixth |\n| --- | --- | --- | --- | --- | --- |\n"
        "| one | two | three | four | five | six |\n\n| Separate | Table |\n| --- | --- |\n| a | b |\n",
        document::MarkdownMode::full);
    check(model && model->blocks.size() == 5, "parse the long code line and independent tables");
    reader::ReaderLayout layout(*model);
    layout.set_full(true);
    layout.resize(350);
    const auto& code = layout.measure(0);
    check(code.runs.size() >= 3 && layout.flow(0).end == model->blocks[0].text.find(L'\n') + 1,
        "a long logical code line stays on one visual line across bounded fragments");
    for (std::size_t index = 1; index < code.runs.size(); ++index) {
        check(code.runs[index].y == code.runs.front().y && code.runs[index].x >= code.runs[index - 1].x + code.runs[index - 1].width - 0.1F,
            "code fragments extend horizontally without synthetic line breaks");
    }
    check(layout.horizontal_range(0) > 1000 && code.runs.front().text->GetWordWrapping() == DWRITE_WORD_WRAPPING_NO_WRAP,
        "expose the entire original code line through horizontal scrolling");
    const auto following = layout.unit_for({0, layout.flow(0).end});
    static_cast<void>(layout.measure(following));
    check(layout.set_horizontal_offset(0, 500), "scroll the long code line");
    check(layout.horizontal_offset(following) == 500, "keep a common horizontal position within one code block");

    const auto head = layout.first_unit(1), body = layout.first_unit(2), separate = layout.first_unit(3);
    const auto& row = layout.measure(head);
    static_cast<void>(layout.measure(body));
    static_cast<void>(layout.measure(separate));
    check(layout.horizontal_range(head) > 0 && row.table_cells.back().right > row.x + row.width,
        "allow a wide table to exceed the reading column");
    check(layout.set_horizontal_offset(head, 10000), "scroll across the wide table");
    check(layout.horizontal_offset(head) == layout.horizontal_range(head) && layout.horizontal_offset(head) == layout.horizontal_offset(body),
        "clamp the scroll position and keep all table rows aligned");
    check(layout.horizontal_offset(separate) == 0, "do not scroll an independent table");
    layout.set_full(false);
    check(layout.horizontal_range(head) == 0 && layout.horizontal_offset(head) == 0, "retain lightweight wrapping mode");
}

void check_local_document_resolution() {
    const auto folder = std::filesystem::temp_directory_path() / L"Relative document test";
    const auto source = folder / L"chapters" / L"index.md";
    const auto destination = folder / L"图 #1.md";
    const auto relative = reader::resolve_document_link(source, L"../%E5%9B%BE%20%231.md?hint=true#%E5%9B%BE");
    check(relative && relative->path == destination && relative->fragment == L"#%E5%9B%BE", "decode paths and retain the anchor");
    const auto local_url = L"file://localhost/" + (folder / L"local.md").generic_wstring();
    const auto absolute = reader::resolve_document_link(source, local_url);
    check(absolute && absolute->path == folder / L"local.md", "accept a drive-local file URL");
    for (const auto target : {L"file://server/share/guide.md", L"//server/share/guide.md", L"C:relative.md",
             L"%2f%2fserver/guide.md", L"file:////server/share/guide.md", L"notes.md%3adata", L"NUL.md",
             L"a/%00name.md", L"broken%f.md", L"https://example.net/guide.md", L"#heading"}) {
        check(!reader::resolve_document_link(source, target), "reject non-document target forms before opening them");
    }
}

} // namespace

int main() {
    try {
        check_viewport_layout();
        check_tables_and_full_presentation();
        check_reading_font();
        check_html_table_spans_align_and_do_not_split_text();
        check_html_inline_typography();
        check_nested_table_geometry();
        check_distant_nested_table();
        check_image_feedback_geometry();
        check_html_image_cell_geometry();
        check_unicode_fragment_boundaries();
        check_horizontal_reading();
        check_local_document_resolution();
        std::cout << "12 headless reader checks passed.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
