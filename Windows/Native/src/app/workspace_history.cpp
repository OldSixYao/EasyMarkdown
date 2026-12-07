#include "app/workspace_history.h"
#include "platform/localization.h"

#include <algorithm>
#include <span>

namespace easymarkdown::app {
namespace {

using namespace std::chrono_literals;

constexpr auto quiet_period = 500ms;
constexpr auto maximum_delay = 2s;
constexpr auto worker_poll_interval = 100ms;

std::unexpected<document::FileError> draft_failure() {
    return std::unexpected(document::FileError{document::FileErrorKind::io,
        platform::tr(L"无法暂存编辑草稿。"), std::nullopt});
}

std::unexpected<document::FileError> menu_failure() {
    return std::unexpected(document::FileError{document::FileErrorKind::io,
        platform::tr(L"无法更新最近文件菜单。"), std::nullopt});
}

std::wstring recent_label(const std::filesystem::path& path, std::span<const std::filesystem::path> list) {
    auto title = path.filename().native();
    const auto matches = std::ranges::count_if(list, [&](const auto& candidate) {
        const auto name = candidate.filename().native();
        return CompareStringOrdinal(title.data(), static_cast<int>(title.size()),
            name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
    });
    if (matches > 1) {
        title.append(L" — ").append(path.parent_path().native());
    }
    constexpr std::size_t max_visible_units = 160;
    if (title.size() > max_visible_units) {
        std::size_t end = max_visible_units - 1;
        if (IS_HIGH_SURROGATE(title[end - 1])) {
            --end;
        }
        title.resize(end);
        title.push_back(L'…');
    }
    std::wstring escaped;
    escaped.reserve(title.size());
    for (const auto character : title) {
        escaped.push_back(character);
        if (character == L'&') {
            escaped.push_back(character);
        }
    }
    return escaped;
}

} // namespace

WorkspaceHistory::WorkspaceHistory(std::filesystem::path app_data)
    : drafts_(app_data), recent_(std::move(app_data)) {}

void WorkspaceHistory::attach(std::filesystem::path path, document::DocumentFormat format,
    document::FileVersion baseline, std::optional<platform::DraftRevision> revision) {
    detach();
    current_ = Document{std::move(path), format, baseline, revision};
}

WorkspaceHistory::Schedule WorkspaceHistory::edited(bool modified, TimePoint now) {
    if (!current_) {
        return std::nullopt;
    }
    modified_ = modified;
    if (!modified && !current_->revision && !pending_.valid()) {
        reset_schedule();
        return std::nullopt;
    }
    if (!first_edit_) {
        first_edit_ = now;
    }
    due_ = std::min(now + quiet_period, *first_edit_ + maximum_delay);
    return pending_.valid() ? std::min(*due_, now + worker_poll_interval) : *due_;
}

WorkspaceHistory::Schedule WorkspaceHistory::next_flush(TimePoint now) const noexcept {
    return pending_.valid() ? Schedule(now + worker_poll_interval) : due_;
}

std::expected<WorkspaceHistory::Schedule, document::FileError> WorkspaceHistory::flush_if_due(
    TimePoint now, const Snapshot& snapshot) {
    if (pending_.valid()) {
        if (pending_.wait_for(0ms) != std::future_status::ready) {
            return next_flush(now);
        }
        if (const auto completed = settle(); !completed) {
            return std::unexpected(completed.error());
        }
    }

    if (!current_ || !due_ || now < *due_) {
        return due_;
    }
    reset_schedule();
    if (!modified_ && !current_->revision) {
        return std::nullopt;
    }
    try {
        auto text = modified_ ? std::optional(snapshot()) : std::nullopt;
        pending_ = std::async(std::launch::async, [store = drafts_, binding = *current_, text = std::move(text)]() -> DraftResult {
            if (text) {
                return store.save(binding.path, *text, binding.format, binding.baseline);
            }
            if (const auto removed = store.remove(binding.path, *binding.revision); !removed) {
                return std::unexpected(removed.error());
            }
            return std::nullopt;
        });
    } catch (const std::exception&) {
        return draft_failure();
    }
    return next_flush(now);
}

std::expected<void, document::FileError> WorkspaceHistory::discard() {
    reset_schedule();
    modified_ = false;
    auto completed = settle();
    if (current_ && current_->revision) {
        auto removed = drafts_.remove(current_->path, *current_->revision);
        if (!removed) {
            return std::unexpected(std::move(removed.error()));
        }
        current_->revision.reset();
    }
    return completed;
}

std::expected<void, document::FileError> WorkspaceHistory::saved(std::filesystem::path new_path,
    document::DocumentFormat format, document::FileVersion baseline) {
    auto discarded = discard();
    attach(std::move(new_path), format, baseline);
    return discarded;
}

void WorkspaceHistory::detach() {
    std::ignore = settle();
    reset_schedule();
    modified_ = false;
    current_.reset();
}

std::expected<void, document::FileError> WorkspaceHistory::settle() {
    if (!pending_.valid()) {
        return {};
    }
    try {
        auto result = pending_.get();
        if (!result) {
            return std::unexpected(std::move(result.error()));
        }
        if (current_) {
            current_->revision = *result;
        }
        return {};
    } catch (const std::exception&) {
        return draft_failure();
    }
}

void WorkspaceHistory::reset_schedule() noexcept {
    first_edit_.reset();
    due_.reset();
}

std::expected<std::vector<std::filesystem::path>, document::FileError> WorkspaceHistory::populate_recent_menu(HMENU menu,
    unsigned short first_id, unsigned short clear_id) const {
    const auto end_id = static_cast<unsigned>(first_id) + platform::maximum_recent_documents;
    if (!menu || first_id == 0 || clear_id == 0 || end_id > 0x10000 || (clear_id >= first_id && clear_id < end_id)) {
        return menu_failure();
    }
    auto paths = recent_.list();
    if (!paths) {
        return std::unexpected(std::move(paths.error()));
    }
    for (int count = GetMenuItemCount(menu); count > 0; --count) {
        if (!DeleteMenu(menu, static_cast<UINT>(count - 1), MF_BYPOSITION)) {
            return menu_failure();
        }
    }
    if (paths->empty()) {
        if (!AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, platform::tr(L"无最近文件"))) {
            return menu_failure();
        }
        return paths;
    }
    for (std::size_t index = 0; index < paths->size(); ++index) {
        const auto label = recent_label((*paths)[index], *paths);
        if (!AppendMenuW(menu, MF_STRING, first_id + index, label.c_str())) {
            return menu_failure();
        }
    }
    if (!AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) ||
        !AppendMenuW(menu, MF_STRING, clear_id, platform::tr(L"清除最近文件"))) {
        return menu_failure();
    }
    return paths;
}

} // namespace easymarkdown::app
