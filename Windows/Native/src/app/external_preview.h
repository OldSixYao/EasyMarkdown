#pragma once

#include "document/document_file.h"
#include "platform/preferences.h"
#include "reader/document_link.h"

#include <windows.h>

#include <expected>

namespace easymarkdown::app {

enum class ExternalPreviewChoice { closed, load, save_as, open_document };

struct ExternalPreviewResult {
    ExternalPreviewChoice choice;
    std::optional<reader::DocumentLink> link;
};

inline constexpr int external_preview_reader_id = 4520;
inline constexpr int external_preview_source_id = 4521;
inline constexpr int external_preview_load_id = 4522;
inline constexpr int external_preview_save_as_id = 4523;
inline constexpr int external_preview_limit_notice_id = 4524;

// Callers can supply Scintilla after registering it for the application. The two actions
// only return intent: callers reload the current disk path or save their own document.
[[nodiscard]] std::expected<ExternalPreviewResult, DWORD> show_external_preview(HWND owner,
    const std::filesystem::path& path, document::DocumentSnapshot snapshot, const platform::Preferences& preferences,
    bool source_available);

} // namespace easymarkdown::app
