#pragma once

#include "platform/file_associations.h"
#include "platform/preferences.h"

#include <functional>
#include <optional>

namespace easymarkdown::app {

enum class AssociationsControl : int {
    file_types = 4501,
    new_extension,
    add_extension,
    remove_extension,
    current_handler,
    set_selected,
    set_all,
};

struct AssociationServices {
    std::function<platform::EditorExtensionsResult()> load_extensions = platform::load_custom_editor_extensions;
    std::function<platform::AssociationResult(std::span<const std::wstring>)> save_extensions = platform::save_custom_editor_extensions;
    platform::DefaultHandlerQuery query_default = platform::query_default_file_handler;
    std::function<platform::AssociationResult(const std::filesystem::path&)> register_app = platform::register_default_editor_candidate;
    std::function<platform::AssociationResult(std::span<const std::wstring>)> apply_unassigned =
        platform::apply_unassigned_editor_defaults;
    std::function<platform::AssociationResult(HWND)> open_system_settings = platform::open_default_editor_settings;
};

[[nodiscard]] std::expected<void, DWORD> show_file_associations_dialog(HWND owner,
    const std::filesystem::path& executable, platform::AppLanguage ui_language, AssociationServices services = {},
    std::optional<platform::Appearance> appearance = std::nullopt);

} // namespace easymarkdown::app
