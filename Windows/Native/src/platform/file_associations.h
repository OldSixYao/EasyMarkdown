#pragma once

#include <windows.h>

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace easymarkdown::platform {

inline constexpr std::wstring_view editor_file_prog_id = L"EasyMarkdown.Native.Document.1";

struct EditorFileType {
    std::wstring title;
    std::vector<std::wstring> extensions;
    bool custom{};
};

enum class AssociationState { current, partial, other, other_copy, unset };

struct DefaultFileHandler {
    std::wstring prog_id;
    std::filesystem::path executable;
    std::wstring name;
};

struct EditorAssociation {
    AssociationState state{AssociationState::unset};
    std::wstring application_name;
    bool multiple_applications{};
    std::vector<std::wstring> pending_extensions;
};

using DefaultHandlerQuery = std::function<std::optional<DefaultFileHandler>(std::wstring_view extension)>;
using AssociationResult = std::expected<void, std::error_code>;
using EditorExtensionsResult = std::expected<std::vector<std::wstring>, std::error_code>;

// Extensions returned by this API use lowercase ASCII without a leading dot.
[[nodiscard]] std::optional<std::wstring> normalize_editor_extension(std::wstring_view input);
[[nodiscard]] std::vector<std::wstring> normalize_custom_editor_extensions(std::span<const std::wstring> input);
[[nodiscard]] std::vector<EditorFileType> editor_file_types(std::span<const std::wstring> custom = {});
[[nodiscard]] std::vector<std::wstring> editor_extensions(std::span<const EditorFileType> types);
[[nodiscard]] std::optional<DefaultFileHandler> query_default_file_handler(std::wstring_view extension);
[[nodiscard]] EditorAssociation editor_association(const EditorFileType& type,
    const std::filesystem::path& executable, const DefaultHandlerQuery& query = query_default_file_handler);

[[nodiscard]] EditorExtensionsResult load_custom_editor_extensions();
[[nodiscard]] AssociationResult save_custom_editor_extensions(std::span<const std::wstring> custom);

// Explicit registration can update the launch path of an existing EasyMarkdown registration.
[[nodiscard]] AssociationResult register_default_editor_candidate(const std::filesystem::path& executable);
enum class EditorRegistrationAction { refresh, restore };
// Apply an installer action to the existing registration for the running executable.
[[nodiscard]] AssociationResult update_installed_editor_registration(EditorRegistrationAction action);
// Use only after registering the candidate. User-selected and existing defaults are preserved.
[[nodiscard]] AssociationResult apply_unassigned_editor_defaults(std::span<const std::wstring> requested);
[[nodiscard]] AssociationResult open_default_editor_settings(HWND owner);

} // namespace easymarkdown::platform
