#pragma once

#include "document/document_file.h"

#include <vector>

namespace easymarkdown::platform {

inline constexpr std::size_t maximum_recent_documents = 12;

class RecentDocuments {
public:
    explicit RecentDocuments(std::filesystem::path app_data);

    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, document::FileError> list() const;
    [[nodiscard]] std::expected<void, document::FileError> record(const std::filesystem::path& document) const;
    [[nodiscard]] std::expected<void, document::FileError> clear() const;

private:
    std::filesystem::path directory_;
};

} // namespace easymarkdown::platform
