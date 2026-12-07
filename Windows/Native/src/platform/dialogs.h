#pragma once

#include <windows.h>

#include <expected>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace easymarkdown::platform {

enum class SaveChoice { save, discard, cancel };

using FileChoice = std::expected<std::optional<std::filesystem::path>, HRESULT>;
using OpenFileChoices = std::expected<std::vector<std::filesystem::path>, HRESULT>;

[[nodiscard]] OpenFileChoices choose_open_files(HWND owner);
[[nodiscard]] FileChoice choose_save_file(HWND owner, const std::filesystem::path& current);
[[nodiscard]] SaveChoice confirm_save_changes(HWND owner, const std::filesystem::path& file);
[[nodiscard]] bool confirm_replace(HWND owner, const std::filesystem::path& file);
[[nodiscard]] bool confirm_reload(HWND owner);
[[nodiscard]] bool confirm_external_reload(HWND owner, const std::filesystem::path& file, bool modified);
void show_error(HWND owner, const wchar_t* title, const wchar_t* message) noexcept;
void show_recovery(HWND owner, std::wstring_view message, const std::filesystem::path& backup);

} // namespace easymarkdown::platform
