#pragma once

#include <windows.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace easymarkdown::platform::instance_detail {

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

struct ProcessIdentity {
    std::wstring image;
    FILE_ID_INFO file_id{};
    std::vector<unsigned char> user;
    DWORD session{};
    DWORD integrity{};
};

[[nodiscard]] std::optional<ProcessIdentity> process_identity(DWORD process_id);
[[nodiscard]] bool same_process_scope(const ProcessIdentity& own, DWORD peer);
[[nodiscard]] std::optional<std::wstring> instance_pipe_name(const ProcessIdentity& identity,
    const std::filesystem::path& scope);
[[nodiscard]] Handle create_listening_pipe(const ProcessIdentity& identity, const std::wstring& pipe_name);

} // namespace easymarkdown::platform::instance_detail
