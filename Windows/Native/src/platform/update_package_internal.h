#pragma once

#include "platform/update_package.h"

#include <Windows.h>

#include <memory>

namespace easymarkdown::platform::updates::detail {

inline constexpr std::array<std::string_view, 9> release_files{
    "EasyMarkdown.exe", "Scintilla-LICENSE.txt", "MD4C-LICENSE.md", "Lexilla-LICENSE.txt", "Unicode-LICENSE.txt",
    "WebP-LICENSE.txt", "WebP-PATENTS.txt", "SVG-RENDERER-LICENSES.txt", "AVIF-LICENSES.txt",
};
inline constexpr auto original_release_file_count = 5;
inline constexpr auto webp_release_file_count = 7;

struct CloseFile {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

using FileHandle = std::unique_ptr<void, CloseFile>;

[[nodiscard]] FileHandle open_directory(const std::filesystem::path& path);
[[nodiscard]] std::optional<std::filesystem::path> final_directory(HANDLE directory);
[[nodiscard]] std::optional<std::wstring> unique_id();

}
