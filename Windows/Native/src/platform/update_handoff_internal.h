#pragma once

#include "platform/update_handoff.h"
#include "platform/update_package_internal.h"

namespace easymarkdown::platform::updates::handoff {

namespace fs = std::filesystem;
using detail::FileHandle;

inline constexpr std::wstring_view helper_option = L"--easymarkdown-update-helper";
inline constexpr std::wstring_view ready_option = L"--easymarkdown-update-ready";
inline constexpr wchar_t executable_name[] = L"EasyMarkdown.exe";
inline constexpr wchar_t package_name[] = L"package.zip";
inline constexpr std::wstring_view staging_prefix = L".easymarkdown-handoff-";
inline constexpr std::wstring_view staging_suffix = L".stage";
inline constexpr int invalid_handoff_exit_code = 2;
inline constexpr int failed_handoff_exit_code = 3;

struct Request {
    std::uint32_t magic;
    std::uint32_t length;
    std::array<char, maximum_feed_bytes> feed;
};

inline constexpr std::uint32_t request_magic = 0x314d4445; // EDM1

struct UnmapView {
    void operator()(void* view) const noexcept { UnmapViewOfFile(view); }
};

using RequestView = std::unique_ptr<Request, UnmapView>;

[[nodiscard]] std::optional<fs::path> running_image(HANDLE process = nullptr, DWORD format = 0);
[[nodiscard]] bool same_path(const fs::path& left, const fs::path& right) noexcept;
[[nodiscard]] FileHandle open_image(const fs::path& path);
[[nodiscard]] std::optional<FILE_ID_INFO> file_identity(HANDLE image);
[[nodiscard]] bool same_file(const FILE_ID_INFO& left, const FILE_ID_INFO& right) noexcept;
[[nodiscard]] bool same_image_bytes(HANDLE left, HANDLE right);
[[nodiscard]] bool copy_file(const fs::path& source, const fs::path& destination);
[[nodiscard]] bool valid_stage(const fs::path& directory);
void remove_staging_files(const fs::path& directory, bool include_helper) noexcept;
[[nodiscard]] bool is_parent_process(HANDLE candidate) noexcept;
[[nodiscard]] bool installation_available(const fs::path& native_image, HANDLE expected_parent);
[[nodiscard]] std::wstring handle_argument(HANDLE handle);
[[nodiscard]] FileHandle inherited_handle(std::wstring_view argument) noexcept;
[[nodiscard]] FileHandle share_handle(HANDLE handle, DWORD access);
[[nodiscard]] FileHandle launch_process(const fs::path& image, std::wstring_view arguments, std::span<HANDLE> handles);
[[nodiscard]] int run_helper(std::span<const std::wstring_view> arguments, const P256PublicKey& key, UpdateTarget target);

}
