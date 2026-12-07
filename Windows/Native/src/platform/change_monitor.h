#pragma once

#include <windows.h>

#include <filesystem>

namespace easymarkdown::platform {

class ChangeMonitor {
public:
    ChangeMonitor() noexcept = default;
    ~ChangeMonitor();
    ChangeMonitor(const ChangeMonitor&) = delete;
    ChangeMonitor& operator=(const ChangeMonitor&) = delete;

    void watch(const std::filesystem::path& directory) noexcept;
    void close() noexcept;
    [[nodiscard]] bool check() noexcept;

private:
    HANDLE notification_ = INVALID_HANDLE_VALUE;
};

} // namespace easymarkdown::platform
