#pragma once

#include "platform/draft_store.h"

#include <windows.h>

namespace easymarkdown::app {

enum class RecoveryDiskState { unchanged, changed, missing };
enum class DraftRecoveryChoice { restore, discard, later };

struct DraftRecovery {
    platform::RecoveryDraft draft;
    RecoveryDiskState disk_state;
};

inline constexpr int restore_draft_button_id = 3301;
inline constexpr int discard_draft_button_id = 3302;

[[nodiscard]] inline std::expected<std::optional<DraftRecovery>, document::FileError> inspect_recovery(
    const platform::DraftStore& store, const std::filesystem::path& path, const document::DocumentSnapshot* disk) {
    auto saved = store.load(path);
    if (!saved) {
        return std::unexpected(std::move(saved.error()));
    }
    if (!*saved || (disk && disk->text == (*saved)->text)) {
        return std::nullopt;
    }
    auto& draft = **saved;
    if (!disk) {
        return DraftRecovery{std::move(draft), RecoveryDiskState::missing};
    }
    const auto state = disk->version == draft.baseline ? RecoveryDiskState::unchanged : RecoveryDiskState::changed;
    return DraftRecovery{std::move(draft), state};
}

[[nodiscard]] inline std::expected<bool, document::FileError> discard_draft_recovery(const platform::DraftStore& store,
    const std::filesystem::path& path, const DraftRecovery& recovery) {
    return store.remove(path, recovery.draft.revision);
}

[[nodiscard]] DraftRecoveryChoice prompt_draft_recovery(HWND owner, const std::filesystem::path& path,
    const DraftRecovery& recovery);

} // namespace easymarkdown::app
