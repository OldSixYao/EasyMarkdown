#pragma once

#include "platform/draft_store.h"
#include "platform/recent_documents.h"

#include <windows.h>

#include <functional>
#include <future>

namespace easymarkdown::app {

class WorkspaceHistory {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    using Schedule = std::optional<TimePoint>;
    using Snapshot = std::function<std::string()>;

    explicit WorkspaceHistory(std::filesystem::path app_data);
    WorkspaceHistory(const WorkspaceHistory&) = delete;
    WorkspaceHistory& operator=(const WorkspaceHistory&) = delete;

    void attach(std::filesystem::path path, document::DocumentFormat format, document::FileVersion baseline,
        std::optional<platform::DraftRevision> revision = std::nullopt);
    [[nodiscard]] Schedule edited(bool modified, TimePoint now = std::chrono::steady_clock::now());
    [[nodiscard]] Schedule next_flush(TimePoint now = std::chrono::steady_clock::now()) const noexcept;
    [[nodiscard]] std::expected<Schedule, document::FileError> flush_if_due(TimePoint now, const Snapshot& snapshot);
    [[nodiscard]] std::expected<void, document::FileError> discard();
    [[nodiscard]] std::expected<void, document::FileError> saved(std::filesystem::path new_path,
        document::DocumentFormat format, document::FileVersion baseline);
    void detach();

    [[nodiscard]] const platform::DraftStore& drafts() const noexcept { return drafts_; }
    [[nodiscard]] const platform::RecentDocuments& recent() const noexcept { return recent_; }
    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, document::FileError> populate_recent_menu(HMENU menu,
        unsigned short first_id, unsigned short clear_id) const;

private:
    struct Document {
        std::filesystem::path path;
        document::DocumentFormat format;
        document::FileVersion baseline;
        std::optional<platform::DraftRevision> revision;
    };

    using DraftResult = std::expected<std::optional<platform::DraftRevision>, document::FileError>;

    [[nodiscard]] std::expected<void, document::FileError> settle();
    void reset_schedule() noexcept;

    platform::DraftStore drafts_;
    platform::RecentDocuments recent_;
    std::optional<Document> current_;
    Schedule first_edit_;
    Schedule due_;
    bool modified_{};
    std::future<DraftResult> pending_;
};

} // namespace easymarkdown::app
