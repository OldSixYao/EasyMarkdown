#pragma once

#include "document/document_file.h"

#include <cstdint>

namespace easymarkdown::platform {

enum class ReadingPositionKind { source, reading };

struct ReadingPosition {
    std::intptr_t anchor{};
    std::intptr_t caret{};
    std::intptr_t top{};
    std::intptr_t horizontal_offset{};
    float rendered_top_offset{};

    bool operator==(const ReadingPosition&) const = default;
};

inline constexpr std::size_t maximum_reading_position_documents = 128;

class ReadingPositions {
public:
    explicit ReadingPositions(std::filesystem::path app_data);

    [[nodiscard]] std::expected<std::optional<ReadingPosition>, document::FileError> load(
        const std::filesystem::path& document, ReadingPositionKind kind) const;
    [[nodiscard]] std::expected<void, document::FileError> record(const std::filesystem::path& document,
        ReadingPositionKind kind, ReadingPosition position) const;

private:
    std::filesystem::path directory_;
};

} // namespace easymarkdown::platform
