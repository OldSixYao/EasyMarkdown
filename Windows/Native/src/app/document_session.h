#pragma once

#include "document/document_file.h"

namespace easymarkdown::app {

enum class DiskState { current, changed, missing, unavailable };
enum class ViewMode { source, edit, read, full, split };

[[nodiscard]] constexpr bool is_rendered(ViewMode mode) noexcept {
    return mode == ViewMode::read || mode == ViewMode::full;
}

[[nodiscard]] constexpr bool is_editable(ViewMode mode) noexcept {
    return mode == ViewMode::edit || mode == ViewMode::split;
}

struct DocumentSession {
    std::filesystem::path path;
    document::DocumentFormat format;
    document::FileVersion version;
    ViewMode mode{ViewMode::source};
    ViewMode view_before_edit{ViewMode::source};
    ViewMode reading_mode{ViewMode::full};
    DiskState disk_state{DiskState::current};
    std::optional<document::FileVersion> external_version{};
    std::optional<document::FileVersion> declined_external_version{};
    bool modified{};
    bool markdown{};
    std::string source;
};

} // namespace easymarkdown::app
