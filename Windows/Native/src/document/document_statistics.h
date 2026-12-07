#pragma once

#include "document/markdown_editing.h"

#include <span>
#include <vector>

namespace easymarkdown::document {

struct TextStatistics {
    std::size_t line_count{1};
    std::size_t character_count{};
    bool operator==(const TextStatistics&) const = default;
};

struct DocumentStatistics {
    TextStatistics total;
    std::optional<TextStatistics> selection;
    bool operator==(const DocumentStatistics&) const = default;
};

class StatisticsText {
public:
    using Read = std::string_view (*)(void* context, std::size_t offset, std::size_t maximum);

    explicit StatisticsText(std::string_view text) noexcept : size_(text.size()), cached_(text) {}
    StatisticsText(std::size_t size, void* context, Read read) noexcept : size_(size), context_(context), read_(read) {}

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] char operator[](std::size_t offset) {
        if (offset >= cached_offset_ && offset - cached_offset_ < cached_.size()) {
            return cached_[offset - cached_offset_];
        }
        return load(offset);
    }

private:
    [[nodiscard]] char load(std::size_t offset);

    std::size_t size_{};
    void* context_{};
    Read read_{};
    std::size_t cached_offset_{};
    std::string_view cached_;
};

class DocumentStatisticsIndex {
public:
    explicit DocumentStatisticsIndex(std::string_view text);
    explicit DocumentStatisticsIndex(StatisticsText text);

    [[nodiscard]] TextStatistics total() const noexcept;
    [[nodiscard]] std::size_t byte_size() const noexcept;
    void rebuild(std::string_view text);
    void rebuild(StatisticsText text);

    // The edited range describes the new UTF-8 bytes. removed_length describes the old bytes.
    void apply_edit(std::string_view new_text, ByteRange edited_range, std::size_t removed_length);
    void apply_edit(StatisticsText new_text, ByteRange edited_range, std::size_t removed_length);
    [[nodiscard]] DocumentStatistics statistics(std::string_view text, std::span<const ByteRange> selected_ranges);
    [[nodiscard]] DocumentStatistics statistics(StatisticsText text, std::span<const ByteRange> selected_ranges);

    [[nodiscard]] std::size_t last_edit_scanned_bytes() const noexcept { return last_edit_scanned_bytes_; }
    [[nodiscard]] std::size_t last_selection_scanned_bytes() const noexcept { return last_selection_scanned_bytes_; }

private:
    struct Checkpoint {
        std::size_t offset{};
        TextStatistics prefix;
    };

    struct Position {
        Checkpoint previous;
        Checkpoint next;
    };

    [[nodiscard]] std::size_t checkpoint_index(std::size_t offset) const noexcept;
    [[nodiscard]] Position locate(StatisticsText& text, std::size_t offset);
    [[nodiscard]] static Checkpoint advance(StatisticsText& text, Checkpoint point);
    static void remember(std::vector<Checkpoint>& checkpoints, Checkpoint point);

    std::vector<Checkpoint> checkpoints_;
    std::size_t last_edit_scanned_bytes_{};
    std::size_t last_selection_scanned_bytes_{};
};

} // namespace easymarkdown::document
