#pragma once

#include "platform/update_feed.h"
#include "platform/update_transport.h"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace easymarkdown::app {

struct ReadyUpdate {
    platform::updates::VerifiedUpdate release;
    std::string signed_feed;
    platform::updates::DownloadedPackage package;
};

inline constexpr wchar_t update_staging_folder[] = L"Updates";

enum class InstallChoice { started, canceled, failed };
using InstallUpdate = std::function<InstallChoice(HWND owner, ReadyUpdate&)>;

class SoftwareUpdates {
public:
    SoftwareUpdates(HINSTANCE instance, std::filesystem::path app_data,
        std::optional<platform::updates::P256PublicKey> key, platform::updates::UpdateTarget target,
        InstallUpdate install, std::shared_ptr<platform::updates::UpdateTransport> transport = {});
    ~SoftwareUpdates();
    SoftwareUpdates(const SoftwareUpdates&) = delete;
    SoftwareUpdates& operator=(const SoftwareUpdates&) = delete;

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] std::optional<std::chrono::sys_seconds> last_check() const noexcept;
    // Call from the main application thread. Changing the owner never activates a window.
    void set_owner(HWND owner) noexcept;
    void set_automatic(bool enabled) noexcept;
    void check(HWND owner);
    void cancel() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace easymarkdown::app
