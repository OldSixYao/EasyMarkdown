#include "document/markdown.h"

#include <windows.h>

#include <algorithm>
#include <limits>

namespace easymarkdown::document {
namespace {

struct DisplaySpan {
    std::size_t start{}, end{};
};

std::size_t display_offset(const MarkdownBlock& block, std::size_t source) noexcept {
    auto mapping = std::ranges::upper_bound(block.mapping, source, {}, &TextMapping::start);
    if (mapping == block.mapping.begin()) {
        return 0;
    }
    --mapping;
    if (source >= mapping->end) {
        return mapping->display_end;
    }
    if (mapping->source_stride == 0) {
        return mapping->display_start;
    }
    return mapping->display_start + (source - mapping->start) / mapping->source_stride * mapping->display_stride;
}

void search_text(std::vector<TextRange>& results, std::size_t block, std::wstring_view visible,
    std::size_t start, std::wstring_view query) {
    std::size_t position = 0;
    while (visible.size() - position >= query.size()) {
        const auto offset = FindStringOrdinal(FIND_FROMSTART, visible.data() + position,
            static_cast<int>(visible.size() - position), query.data(), static_cast<int>(query.size()), TRUE);
        if (offset < 0) {
            break;
        }
        const auto match_begin = position + static_cast<std::size_t>(offset);
        position = match_begin + query.size();
        results.push_back({{block, start + match_begin}, {block, start + position}});
    }
}

void search_region(std::vector<TextRange>& results, std::size_t block, std::wstring_view text, DisplaySpan range,
    std::wstring_view query, std::wstring_view separators) {
    auto content = text.substr(range.start, range.end - range.start);
    auto start = range.start;
    while (!content.empty()) {
        const auto end = content.find_first_of(separators);
        search_text(results, block, content.substr(0, end), start, query);
        if (end == content.npos) {
            break;
        }
        start += end + 1;
        content.remove_prefix(end + 1);
    }
}

std::vector<DisplaySpan> excluded_images(const MarkdownBlock& block, MarkdownMode presentation) {
    std::vector<DisplaySpan> images;
    if (presentation == MarkdownMode::full) {
        for (const auto& span : block.spans) {
            if (span.style == InlineStyle::image && span.length != 0) {
                images.push_back({span.start, span.start + span.length});
            }
        }
        std::ranges::sort(images, {}, &DisplaySpan::start);
    }
    return images;
}

void append_windows_text(std::wstring& output, std::wstring_view text) {
    for (std::size_t offset = 0; offset < text.size(); ++offset) {
        if (text[offset] == L'\r' || text[offset] == L'\n') {
            if (text[offset] == L'\r' && offset + 1 < text.size() && text[offset + 1] == L'\n') ++offset;
            output.append(L"\r\n");
        } else {
            output.push_back(text[offset]);
        }
    }
}

void search_block(std::vector<TextRange>& results, std::size_t index, const MarkdownBlock& block,
    std::wstring_view query, MarkdownMode presentation) {
    if (block.kind == BlockKind::plain_text) {
        search_text(results, index, block.text, 0, query);
        return;
    }
    const auto images = excluded_images(block, presentation);
    auto image = images.begin();
    const auto separators = block.kind == BlockKind::code ? L"" : block.kind == BlockKind::table_row ? L"\n\t" : L"\n";
    const auto search_visible = [&](DisplaySpan region) {
        auto start = region.start;
        while (image != images.end() && image->start < region.end) {
            if (image->start > start) {
                search_region(results, index, block.text, {start, image->start}, query, separators);
            }
            start = std::min(region.end, std::max(start, image->end));
            if (image->end > region.end) {
                break;
            }
            ++image;
        }
        search_region(results, index, block.text, {start, region.end}, query, separators);
    };
    if (block.kind == BlockKind::table_row) {
        for (const auto cell : block.cells) {
            search_visible({cell.start, cell.start + cell.length});
        }
    } else {
        search_visible({0, block.text.size()});
    }
}

} // namespace

TextPosition MarkdownDocument::display_position(std::size_t source_offset) const noexcept {
    if (blocks.empty()) {
        return {};
    }
    const auto offset = std::min(source_size, source_offset);
    const auto block = std::ranges::upper_bound(blocks, offset, {}, [](const MarkdownBlock& value) {
        return value.source.start;
    });
    if (block == blocks.begin()) {
        return {};
    }
    const auto previous = block - 1;
    return {static_cast<std::size_t>(previous - blocks.begin()), display_offset(*previous, offset)};
}

std::size_t MarkdownDocument::source_offset(TextPosition position) const noexcept {
    if (blocks.empty()) {
        return 0;
    }
    const auto& block = blocks[std::min(position.block, blocks.size() - 1)];
    const auto mapping = std::ranges::upper_bound(block.mapping, position.offset, {}, &TextMapping::display_start);
    if (mapping == block.mapping.begin()) {
        return block.source.start;
    }
    const auto& previous = *(mapping - 1);
    if (position.offset >= previous.display_end) {
        return previous.end;
    }
    if (previous.display_stride == 0) {
        return previous.start;
    }
    return previous.start + (position.offset - previous.display_start) / previous.display_stride * previous.source_stride;
}

std::optional<TextPosition> MarkdownDocument::anchor_position(std::wstring_view name) const noexcept {
    if (name.empty()) return std::nullopt;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        const auto& block = blocks[index];
        if (block.anchor == name) return TextPosition{index, 0};
        const auto anchor = std::ranges::find(block.html_anchors, name, &HtmlAnchor::name);
        if (anchor != block.html_anchors.end()) return TextPosition{index, std::min(anchor->offset, block.text.size())};
    }
    return std::nullopt;
}

std::wstring MarkdownDocument::selected_text(TextRange range, MarkdownMode presentation) const {
    if (blocks.empty() || range.start == range.end) return {};
    const auto [first, last] = std::minmax(range.start, range.end);
    std::wstring output;
    for (auto index = first.block; index < blocks.size() && index <= last.block; ++index) {
        if (index != first.block) output.append(L"\r\n");
        const auto& block = blocks[index];
        const std::wstring_view text = block.text;
        auto start = index == first.block ? std::min(first.offset, text.size()) : 0;
        const auto end = index == last.block ? std::min(last.offset, text.size()) : text.size();
        for (const auto image : excluded_images(block, presentation)) {
            if (image.start >= end) break;
            if (image.end <= start) continue;
            if (image.start > start) append_windows_text(output, text.substr(start, image.start - start));
            start = std::min(end, image.end);
        }
        append_windows_text(output, text.substr(start, end - start));
    }
    return output;
}

std::vector<TextRange> find_matches(const MarkdownDocument& document, std::wstring_view query) {
    return find_matches(document, query, document.mode);
}

std::vector<TextRange> find_matches(const MarkdownDocument& document, std::wstring_view query, MarkdownMode presentation) {
    std::vector<TextRange> results;
    if (query.empty() || query.size() > std::numeric_limits<int>::max()) {
        return results;
    }
    for (std::size_t index = 0; index < document.blocks.size(); ++index) {
        search_block(results, index, document.blocks[index], query, presentation);
    }
    return results;
}

bool is_markdown(const std::filesystem::path& path) {
    auto suffix = path.extension().native();
    std::ranges::transform(suffix, suffix.begin(), [](wchar_t value) {
        return value >= L'A' && value <= L'Z' ? static_cast<wchar_t>(value + L'a' - L'A') : value;
    });
    return suffix == L".md" || suffix == L".markdown" || suffix == L".mdown" || suffix == L".mkd";
}

} // namespace easymarkdown::document
