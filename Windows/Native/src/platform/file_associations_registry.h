#pragma once

#include "platform/file_associations.h"

namespace easymarkdown::platform::file_associations_detail {

inline constexpr wchar_t capabilities_key[] = L"Software\\EasyMarkdown\\Capabilities";
inline constexpr wchar_t registered_applications_key[] = L"Software\\RegisteredApplications";
inline constexpr wchar_t registered_application_name[] = L"EasyMarkdown";

[[nodiscard]] EditorExtensionsResult load_extensions(HKEY user_hive);
[[nodiscard]] AssociationResult save_extensions(HKEY user_hive, std::span<const std::wstring> custom);
[[nodiscard]] AssociationResult register_candidate(HKEY user_hive, const std::filesystem::path& executable);
[[nodiscard]] AssociationResult retarget_registered_candidate(HKEY user_hive, const std::filesystem::path& executable);
[[nodiscard]] AssociationResult restore_previous_candidate(HKEY user_hive, const std::filesystem::path& executable);
[[nodiscard]] AssociationResult apply_unassigned_defaults(HKEY user_hive, HKEY machine_hive,
    std::span<const std::wstring> requested, const std::function<bool(std::wstring_view)>& is_unassigned);

} // namespace easymarkdown::platform::file_associations_detail
