#include "document/document_statistics.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace easymarkdown::document {
namespace {

constexpr std::size_t checkpoint_stride = 4096;
constexpr std::size_t preferred_read_size = 2 * checkpoint_stride;

enum class GraphemeBreak : std::uint8_t {
    other, cr, lf, control, extend, zwj, regional_indicator, prepend, spacing_mark,
    leading_jamo, vowel_jamo, trailing_jamo, hangul_lv, hangul_lvt,
};

enum class IndicBreak : std::uint8_t { none, consonant, extend, linker };

struct PropertyRange {
    char32_t first;
    char32_t last;
    std::uint8_t flags;
};

#include "document_statistics.unicode.inc"

struct Properties {
    GraphemeBreak grapheme;
    IndicBreak indic;
    bool pictograph;
    bool whitespace;
};

Properties properties(char32_t scalar) noexcept {
    using enum GraphemeBreak;
    if (scalar < 0x80) {
        const bool whitespace = (scalar >= '\t' && scalar <= '\r') || scalar == ' ';
        const auto kind = scalar == '\r' ? cr : scalar == '\n' ? lf : scalar < 0x20 || scalar == 0x7f ? control : other;
        return {kind, IndicBreak::none, false, whitespace};
    }
    if (scalar >= 0xac00 && scalar <= 0xd7a3) {
        return {(scalar - 0xac00) % 28 == 0 ? hangul_lv : hangul_lvt, IndicBreak::none, false, false};
    }
    const auto range = std::ranges::lower_bound(unicode_properties, scalar, {}, &PropertyRange::last);
    const auto flags = (range != std::end(unicode_properties) && scalar >= range->first) ? range->flags : 0;
    return {static_cast<GraphemeBreak>(flags & 0x0f), static_cast<IndicBreak>((flags >> 4) & 0x03),
        (flags & 0x40) != 0, (flags & 0x80) != 0};
}

struct DecodedScalar {
    char32_t value;
    std::size_t width;
};

DecodedScalar decode_utf8(StatisticsText& text, std::size_t offset) {
    const auto first = static_cast<unsigned char>(text[offset]);
    if (first < 0x80) {
        return {first, 1};
    }
    constexpr DecodedScalar invalid{0xfffd, 1};
    if (first < 0xc2 || first > 0xf4) {
        return invalid;
    }
    const std::size_t width = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    if (width > text.size() - offset) {
        return invalid;
    }
    constexpr char32_t lead_masks[]{0, 0, 0x1f, 0x0f, 0x07};
    constexpr char32_t minimums[]{0, 0, 0x80, 0x800, 0x10000};
    char32_t value = first & lead_masks[width];
    for (std::size_t index = 1; index < width; ++index) {
        const auto next = static_cast<unsigned char>(text[offset + index]);
        if ((next & 0xc0) != 0x80) {
            return invalid;
        }
        value = (value << 6) | (next & 0x3f);
    }
    if (value < minimums[width] || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
        return invalid;
    }
    return {value, width};
}

bool is_control(GraphemeBreak kind) noexcept {
    using enum GraphemeBreak;
    return kind == control || kind == cr || kind == lf;
}

bool joins_hangul(GraphemeBreak left, GraphemeBreak right) noexcept {
    using enum GraphemeBreak;
    if (left == leading_jamo) {
        return right == leading_jamo || right == vowel_jamo || right == hangul_lv || right == hangul_lvt;
    }
    if (left == hangul_lv || left == vowel_jamo) {
        return right == vowel_jamo || right == trailing_jamo;
    }
    return (left == hangul_lvt || left == trailing_jamo) && right == trailing_jamo;
}

// Context for UAX #29 rules GB9c, GB11, and GB12–13 inside the current cluster.
class GraphemeContext {
public:
    [[nodiscard]] bool joins(Properties next) const noexcept {
        using enum GraphemeBreak;
        if (previous_ == cr && next.grapheme == lf) {
            return true;
        }
        if (is_control(previous_) || is_control(next.grapheme)) {
            return false;
        }
        return joins_hangul(previous_, next.grapheme) || next.grapheme == extend || next.grapheme == zwj ||
            next.grapheme == spacing_mark || previous_ == prepend ||
            (indic_ == IndicBreak::linker && next.indic == IndicBreak::consonant) ||
            (pictograph_joiner_ && next.pictograph) ||
            (odd_regional_count_ && next.grapheme == regional_indicator);
    }

    void push(Properties next) noexcept {
        using enum GraphemeBreak;
        if (next.indic == IndicBreak::consonant || (next.indic == IndicBreak::linker && indic_ != IndicBreak::none)) {
            indic_ = next.indic;
        } else if (next.indic != IndicBreak::extend) {
            indic_ = IndicBreak::none;
        }
        pictograph_joiner_ = next.grapheme == zwj && pictograph_before_extenders_;
        pictograph_before_extenders_ = next.pictograph || (next.grapheme == extend && pictograph_before_extenders_);
        odd_regional_count_ = next.grapheme == regional_indicator && !odd_regional_count_;
        previous_ = next.grapheme;
    }

private:
    GraphemeBreak previous_{};
    IndicBreak indic_{};
    bool pictograph_before_extenders_{};
    bool pictograph_joiner_{};
    bool odd_regional_count_{};
};

bool is_line_break(char32_t scalar) noexcept {
    return scalar == '\n' || scalar == '\r' || scalar == 0x85 || scalar == 0x2028 || scalar == 0x2029;
}

bool ends_with_line_break(StatisticsText& text, std::size_t end) {
    if (end == 0) {
        return false;
    }
    const auto last = static_cast<unsigned char>(text[end - 1]);
    if (last == '\r' || last == '\n') {
        return true;
    }
    if (last == 0x85 && end >= 2 && static_cast<unsigned char>(text[end - 2]) == 0xc2) {
        return true;
    }
    return (last == 0xa8 || last == 0xa9) && end >= 3 &&
        static_cast<unsigned char>(text[end - 2]) == 0x80 && static_cast<unsigned char>(text[end - 3]) == 0xe2;
}

struct Grapheme {
    std::size_t end;
    bool whitespace;
    bool line_break;
};

Grapheme grapheme_at(StatisticsText& text, std::size_t start) {
    const auto first = decode_utf8(text, start);
    auto end = start + first.width;
    const auto beginning = properties(first.value);
    const auto line_break = is_line_break(first.value);
    if (first.value < 0x80 && (end == text.size() || static_cast<unsigned char>(text[end]) < 0x80)) {
        if (first.value == '\r' && end < text.size() && text[end] == '\n') {
            ++end;
        }
        return {end, beginning.whitespace, line_break};
    }
    GraphemeContext context;
    context.push(beginning);
    while (end < text.size()) {
        const auto next = decode_utf8(text, end);
        const auto next_properties = properties(next.value);
        if (!context.joins(next_properties)) {
            break;
        }
        context.push(next_properties);
        end += next.width;
    }
    return {end, beginning.whitespace, line_break};
}

std::vector<ByteRange> merged(std::span<const ByteRange> ranges, std::size_t length) {
    std::vector<ByteRange> result;
    result.reserve(ranges.size());
    for (const auto range : ranges) {
        if (range.length != 0 && range.start < length) {
            result.push_back({range.start, std::min(range.length, length - range.start)});
        }
    }
    std::ranges::sort(result, {}, &ByteRange::start);
    std::size_t count = 0;
    for (const auto range : result) {
        if (count != 0 && range.start <= result[count - 1].start + result[count - 1].length) {
            auto& previous = result[count - 1];
            previous.length = std::max(previous.length, range.start + range.length - previous.start);
        } else {
            result[count++] = range;
        }
    }
    result.resize(count);
    return result;
}

} // namespace

char StatisticsText::load(std::size_t offset) {
    if (!read_ || offset >= size_) {
        throw std::out_of_range("Invalid document statistics offset");
    }
    cached_offset_ = offset;
    const auto maximum = std::min(preferred_read_size, size_ - offset);
    cached_ = read_(context_, offset, maximum).substr(0, maximum);
    if (cached_.empty()) {
        throw std::runtime_error("Unable to read document statistics text");
    }
    return cached_.front();
}

DocumentStatisticsIndex::DocumentStatisticsIndex(std::string_view text) : DocumentStatisticsIndex(StatisticsText(text)) {}

DocumentStatisticsIndex::DocumentStatisticsIndex(StatisticsText text) {
    rebuild(text);
}

TextStatistics DocumentStatisticsIndex::total() const noexcept {
    return checkpoints_.empty() ? TextStatistics{} : checkpoints_.back().prefix;
}

std::size_t DocumentStatisticsIndex::byte_size() const noexcept {
    return checkpoints_.empty() ? 0 : checkpoints_.back().offset;
}

DocumentStatisticsIndex::Checkpoint DocumentStatisticsIndex::advance(StatisticsText& text, Checkpoint point) {
    const auto next = grapheme_at(text, point.offset);
    point.offset = next.end;
    point.prefix.line_count += next.line_break;
    point.prefix.character_count += !next.whitespace;
    return point;
}

void DocumentStatisticsIndex::remember(std::vector<Checkpoint>& checkpoints, Checkpoint point) {
    if (point.offset == checkpoints.back().offset) {
        return;
    }
    if (checkpoints.size() > 1 && point.offset - checkpoints[checkpoints.size() - 2].offset < checkpoint_stride) {
        checkpoints.back() = point;
    } else {
        checkpoints.push_back(point);
    }
}

void DocumentStatisticsIndex::rebuild(std::string_view text) {
    rebuild(StatisticsText(text));
}

void DocumentStatisticsIndex::rebuild(StatisticsText text) {
    Checkpoint point;
    std::vector<Checkpoint> next{point};
    next.reserve(text.size() / checkpoint_stride + 2);
    while (point.offset < text.size()) {
        point = advance(text, point);
        if (point.offset - next.back().offset >= checkpoint_stride) {
            remember(next, point);
        }
    }
    remember(next, point);
    checkpoints_ = std::move(next);
    last_edit_scanned_bytes_ = text.size();
    last_selection_scanned_bytes_ = 0;
}

std::size_t DocumentStatisticsIndex::checkpoint_index(std::size_t offset) const noexcept {
    const auto past = std::ranges::upper_bound(checkpoints_, offset, {}, &Checkpoint::offset);
    return static_cast<std::size_t>(std::distance(checkpoints_.begin(), past) - 1);
}

void DocumentStatisticsIndex::apply_edit(std::string_view text, ByteRange edited, std::size_t removed) {
    apply_edit(StatisticsText(text), edited, removed);
}

void DocumentStatisticsIndex::apply_edit(StatisticsText text, ByteRange edited, std::size_t removed) {
    const auto old_size = byte_size();
    if (checkpoints_.empty() || edited.start > old_size || edited.start > text.size() ||
        removed > old_size - edited.start || edited.length > text.size() - edited.start ||
        text.size() - edited.length != old_size - removed) {
        rebuild(text);
        return;
    }

    // An inserted extender, joiner, or LF can start a cluster before the edit.
    const auto left = checkpoint_index(edited.start == 0 ? 0 : edited.start - 1);
    const auto old_end = edited.start + removed;
    const auto earliest_suffix = old_end + std::min(checkpoint_stride, old_size - old_end);
    auto suffix = std::ranges::lower_bound(checkpoints_, earliest_suffix, {}, &Checkpoint::offset);
    const auto new_offset = [old_size, size = text.size()](Checkpoint point) {
        return size - (old_size - point.offset);
    };

    auto point = checkpoints_[left];
    const auto scan_start = point.offset;
    std::vector<Checkpoint> next(checkpoints_.begin(), checkpoints_.begin() + static_cast<std::ptrdiff_t>(left + 1));
    next.reserve(checkpoints_.size() + edited.length / checkpoint_stride + 2);
    while (point.offset < text.size()) {
        point = advance(text, point);
        if (point.offset - next.back().offset >= checkpoint_stride) {
            remember(next, point);
        }
        // A previous checkpoint is reusable only where the new grapheme sequence has a real boundary.
        while (suffix != checkpoints_.end() && new_offset(*suffix) < point.offset) {
            ++suffix;
        }
        if (suffix != checkpoints_.end() && new_offset(*suffix) == point.offset) {
            break;
        }
    }
    remember(next, point);
    last_edit_scanned_bytes_ = point.offset - scan_start;
    if (suffix != checkpoints_.end() && new_offset(*suffix) == point.offset) {
        const auto old = suffix->prefix;
        for (++suffix; suffix != checkpoints_.end(); ++suffix) {
            remember(next, {new_offset(*suffix), {point.prefix.line_count + suffix->prefix.line_count - old.line_count,
                point.prefix.character_count + suffix->prefix.character_count - old.character_count}});
        }
    }
    checkpoints_ = std::move(next);
}

DocumentStatisticsIndex::Position DocumentStatisticsIndex::locate(StatisticsText& text, std::size_t offset) {
    auto point = checkpoints_[checkpoint_index(offset)];
    const auto start = point.offset;
    while (point.offset < offset) {
        const auto next = advance(text, point);
        if (next.offset > offset) {
            last_selection_scanned_bytes_ += next.offset - start;
            return {point, next};
        }
        point = next;
    }
    last_selection_scanned_bytes_ += point.offset - start;
    return {point, point};
}

DocumentStatistics DocumentStatisticsIndex::statistics(std::string_view text, std::span<const ByteRange> selections) {
    return statistics(StatisticsText(text), selections);
}

DocumentStatistics DocumentStatisticsIndex::statistics(StatisticsText text, std::span<const ByteRange> selections) {
    if (checkpoints_.empty() || text.size() != checkpoints_.back().offset) {
        rebuild(text);
    }
    last_selection_scanned_bytes_ = 0;
    const auto ranges = merged(selections, text.size());
    if (ranges.empty()) {
        return {total(), std::nullopt};
    }

    TextStatistics selected{0, 0};
    std::size_t last_line = 0;
    Checkpoint last_character;
    for (const auto range : ranges) {
        const auto start = locate(text, range.start);
        const auto end_offset = range.start + range.length;
        const auto end = locate(text, end_offset);
        const auto start_line = std::max(last_line + 1, start.previous.prefix.line_count);
        const auto end_line = end.previous.prefix.line_count -
            (end.previous.offset == end_offset && ends_with_line_break(text, end_offset));
        if (end_line >= start_line) {
            selected.line_count += end_line - start_line + 1;
            last_line = end_line;
        }
        if (end.next.offset > last_character.offset) {
            const auto left = start.previous.offset >= last_character.offset ? start.previous : last_character;
            selected.character_count += end.next.prefix.character_count - left.prefix.character_count;
            last_character = end.next;
        }
    }
    return {total(), selected};
}

} // namespace easymarkdown::document
