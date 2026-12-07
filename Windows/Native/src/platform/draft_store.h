#pragma once

#include "document/document_file.h"

#include <chrono>

namespace easymarkdown::platform {

using DraftRevision = std::array<unsigned char, 16>;

struct RecoveryDraft {
    document::FileVersion baseline;
    document::DocumentFormat format;
    std::string text;
    std::chrono::sys_seconds saved_at;
    DraftRevision revision;
};

inline constexpr std::size_t maximum_draft_text_bytes = document::maximum_file_bytes * 2;

struct DraftStoreLimits {
    std::uintmax_t total_bytes{128 * 1024 * 1024};
    std::chrono::days expiration{30};
    std::size_t entries{64};
};

[[nodiscard]] std::expected<std::filesystem::path, document::FileError> workspace_data_directory();

class DraftStore {
public:
    explicit DraftStore(std::filesystem::path app_data, DraftStoreLimits limits = {});

    [[nodiscard]] std::expected<std::optional<RecoveryDraft>, document::FileError> load(
        const std::filesystem::path& document) const;
    [[nodiscard]] std::expected<DraftRevision, document::FileError> save(const std::filesystem::path& document,
        std::string_view text, document::DocumentFormat format, const document::FileVersion& baseline,
        std::chrono::sys_seconds saved_at = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())) const;
    [[nodiscard]] std::expected<bool, document::FileError> remove(const std::filesystem::path& document,
        const DraftRevision& revision) const;

private:
    std::filesystem::path directory_;
    DraftStoreLimits limits_;
};

} // namespace easymarkdown::platform
