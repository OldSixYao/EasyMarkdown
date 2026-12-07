#include "reader/reader_automation_impl.h"

#include <icu.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace easymarkdown::reader::automation {
namespace {

constexpr std::wstring_view block_separator = L"\r\n";

bool character_or_word(TextUnit unit) noexcept {
    return unit == TextUnit_Character || unit == TextUnit_Word || unit == TextUnit_Format;
}

void append_boundaries(std::wstring_view value, TextUnit unit, std::vector<std::size_t>& result) {
    UErrorCode error = U_ZERO_ERROR;
    const auto break_type = unit == TextUnit_Character ? UBRK_CHARACTER : UBRK_WORD;
    const std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> iterator(
        ubrk_open(break_type, nullptr, reinterpret_cast<const UChar*>(value.data()),
            static_cast<int32_t>(value.size()), &error), &ubrk_close);
    if (U_FAILURE(error) || !iterator) {
        return;
    }
    for (int32_t next = ubrk_next(iterator.get()); next != UBRK_DONE; next = ubrk_next(iterator.get())) {
        result.push_back(static_cast<std::size_t>(next));
    }
}

void append_line_boundaries(std::wstring_view value, std::vector<std::size_t>& result) {
    for (std::size_t start = 0; start < value.size();) {
        const auto end = value.find(block_separator, start);
        if (end == std::wstring_view::npos) {
            break;
        }
        start = end + block_separator.size();
        result.push_back(start);
    }
}

} // namespace

TextIndex::TextIndex(const document::MarkdownDocument& model) : model_(model) {
    blocks_.reserve(model.blocks.size());
    for (std::size_t block = 0; block < model.blocks.size(); ++block) {
        const std::wstring_view text = model.blocks[block].text;
        Block index{length_, text.size(), {}};
        for (std::size_t position = 0; position < text.size(); ++position) {
            const auto normalized = position + index.added_characters.size();
            if (text[position] == L'\n' && (position == 0 || text[position - 1] != L'\r')) {
                index.added_characters.push_back({position, normalized, L'\r'});
            } else if (text[position] == L'\r' && (position + 1 == text.size() || text[position + 1] != L'\n')) {
                index.added_characters.push_back({position, normalized + 1, L'\n'});
            }
        }
        index.length += index.added_characters.size();
        length_ += index.length + (block + 1 < model.blocks.size() ? block_separator.size() : 0);
        blocks_.push_back(std::move(index));
    }
}

LONG TextIndex::block_style(std::size_t block) const noexcept {
    const auto& item = model_.blocks[block];
    if (item.kind == document::BlockKind::heading && item.level >= 1 && item.level <= 6) {
        return StyleId_Heading1 + static_cast<LONG>(item.level - 1);
    }
    return StyleId_Normal;
}

std::optional<LONG> TextIndex::style(OffsetRange range) const noexcept {
    if (blocks_.empty()) {
        return StyleId_Normal;
    }
    const auto first = block_at(range.start);
    const auto last = block_at(range.end == range.start ? range.start : range.end - 1);
    const auto style = block_style(first);
    for (auto block = first + 1; block <= last; ++block) {
        if (block_style(block) != style) {
            return std::nullopt;
        }
    }
    return style;
}

std::optional<OffsetRange> TextIndex::find_style(OffsetRange range, LONG wanted, bool backward) const noexcept {
    if (range.start == range.end) {
        return style(range) == wanted ? std::optional<OffsetRange>(range) : std::nullopt;
    }
    const auto first = block_at(range.start);
    const auto last = block_at(range.end - 1);
    for (std::size_t step = 0; step <= last - first; ++step) {
        const auto block = backward ? last - step : first + step;
        if (block_style(block) == wanted) {
            return OffsetRange{std::max(range.start, blocks_[block].start), std::min(range.end, next_block(block))};
        }
    }
    return std::nullopt;
}

std::size_t TextIndex::offset(document::TextPosition point) const noexcept {
    if (point.block >= blocks_.size()) {
        return length_;
    }
    const auto& block = blocks_[point.block];
    const auto raw = std::min(point.offset, model_.blocks[point.block].text.size());
    const auto extra = std::ranges::lower_bound(block.added_characters, raw, {}, &LineUnit::source);
    return block.start + raw + static_cast<std::size_t>(extra - block.added_characters.begin());
}

OffsetRange TextIndex::offsets(document::TextRange range) const noexcept {
    const auto start = offset(range.start);
    const auto end = offset(range.end);
    return {std::min(start, end), std::max(start, end)};
}

std::size_t TextIndex::block_at(std::size_t offset) const noexcept {
    const auto next = std::ranges::upper_bound(blocks_, offset, {}, &Block::start);
    return next == blocks_.begin() ? 0 : static_cast<std::size_t>(next - blocks_.begin() - 1);
}

std::size_t TextIndex::next_block(std::size_t block) const noexcept {
    return block + 1 < blocks_.size() ? blocks_[block + 1].start : length_;
}

document::TextPosition TextIndex::position(std::size_t offset) const noexcept {
    if (blocks_.empty()) {
        return {};
    }
    const auto at = block_at(offset);
    const auto& block = blocks_[at];
    const auto local = std::min(offset - block.start, block.length);
    const auto extra = std::ranges::lower_bound(block.added_characters, local, {}, &LineUnit::normalized);
    return {at, local - static_cast<std::size_t>(extra - block.added_characters.begin())};
}

document::TextRange TextIndex::positions(OffsetRange range) const noexcept {
    return {position(range.start), position(range.end)};
}

void TextIndex::append_block_slice(std::wstring& result, std::size_t block, OffsetRange local) const {
    const auto& index = blocks_[block];
    const std::wstring_view raw = model_.blocks[block].text;
    const auto end = std::min(local.end, index.length);
    auto extra = std::ranges::lower_bound(index.added_characters, local.start, {}, &LineUnit::normalized);
    auto cursor = local.start;
    while (cursor < end) {
        const auto excluded = static_cast<std::size_t>(extra - index.added_characters.begin());
        const auto next = extra != index.added_characters.end() ? std::min(extra->normalized, end) : end;
        result.append(raw.substr(cursor - excluded, next - cursor));
        cursor = next;
        if (cursor != end) {
            result.push_back(extra->value);
            ++extra;
            ++cursor;
        }
    }
    if (local.end > index.length) {
        const auto start = std::max(local.start, index.length);
        result.append(block_separator.substr(start - index.length, local.end - start));
    }
}

std::wstring TextIndex::copy(OffsetRange range) const {
    std::wstring result;
    if (range.start >= range.end || range.start >= length_) {
        return result;
    }
    const auto end = std::min(range.end, length_);
    result.reserve(end - range.start);
    auto block = block_at(range.start);
    auto start = range.start;
    while (start < end) {
        const auto first = blocks_[block].start;
        const auto limit = std::min(end, next_block(block));
        append_block_slice(result, block, {start - first, limit - first});
        start = limit;
        ++block;
    }
    return result;
}

const std::vector<std::size_t>& TextIndex::boundaries(std::size_t block, TextUnit unit) {
    if (block == boundary_block_ && unit == boundary_unit_) {
        return boundary_cache_;
    }
    const auto start = blocks_[block].start;
    const auto end = next_block(block);
    std::vector<std::size_t> range{0};
    if (character_or_word(unit) || unit == TextUnit_Line) {
        const auto value = copy({start, end});
        if (character_or_word(unit)) {
            append_boundaries(value, unit, range);
        } else {
            append_line_boundaries(value, range);
        }
    }
    if (range.back() != end - start) {
        range.push_back(end - start);
    }
    for (auto& offset : range) {
        offset += start;
    }
    boundary_cache_ = std::move(range);
    boundary_block_ = block;
    boundary_unit_ = unit;
    return boundary_cache_;
}

OffsetRange TextIndex::enclosing(std::size_t offset, TextUnit unit) {
    if (length_ == 0 || unit == TextUnit_Document || unit == TextUnit_Page) {
        return {0, length_};
    }
    const auto at = std::min(offset, length_ - 1);
    const auto& points = boundaries(block_at(at), unit);
    const auto next = std::ranges::upper_bound(points, at);
    return {*std::prev(next), *next};
}

std::size_t TextIndex::advance(std::size_t offset, TextUnit unit, int count, int& moved) {
    moved = 0;
    if (unit == TextUnit_Document || unit == TextUnit_Page) {
        if (count < 0 && offset != 0) {
            moved = -1;
            return 0;
        }
        if (count > 0 && offset < length_) {
            moved = 1;
            return length_;
        }
        return offset;
    }
    while (moved < count && offset < length_) {
        const auto& points = boundaries(block_at(offset), unit);
        const auto first = std::ranges::upper_bound(points, offset);
        const auto steps = std::min<int>(count - moved, static_cast<int>(points.end() - first));
        offset = first[steps - 1];
        moved += steps;
    }
    while (moved > count && offset != 0) {
        const auto& points = boundaries(block_at(offset - 1), unit);
        const auto first = std::ranges::lower_bound(points, offset);
        const auto steps = static_cast<int>(std::min<long long>(static_cast<long long>(moved) - count,
            first - points.begin()));
        offset = first[-steps];
        moved -= steps;
    }
    return offset;
}

} // namespace easymarkdown::reader::automation
