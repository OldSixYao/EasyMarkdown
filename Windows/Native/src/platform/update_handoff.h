#pragma once

#include "platform/update_feed.h"

#include <memory>

namespace easymarkdown::platform::updates {

enum class HandoffErrorKind { staging, launch, helper_rejected };

struct HandoffError {
    HandoffErrorKind kind;
    unsigned long status{};
};

enum class UpdateRestart { none, installed, previous_kept };

class UpdateStartup {
public:
    UpdateStartup() = default;
    UpdateStartup(UpdateStartup&&) noexcept = default;
    UpdateStartup& operator=(UpdateStartup&&) noexcept = default;
    UpdateStartup(const UpdateStartup&) = delete;
    UpdateStartup& operator=(const UpdateStartup&) = delete;

    std::optional<int> exit_code;
    bool consumed{};
    UpdateRestart restart{UpdateRestart::none};

private:
    struct CloseHandle {
        void operator()(void* handle) const noexcept;
    };

    std::unique_ptr<void, CloseHandle> ready_;
    std::unique_ptr<void, CloseHandle> helper_;
    std::filesystem::path staging_directory_;

    friend UpdateStartup run_update_startup(std::span<const std::wstring_view>, const P256PublicKey&, UpdateTarget);
    friend void signal_update_ready(UpdateStartup&) noexcept;
};

// Prepare a private copy of the running executable and the downloaded archive, then
// start the helper. After success the application can exit normally. The download
// remains owned by the caller, who may discard it once this function returns.
[[nodiscard]] std::expected<void, HandoffError> start_update_handoff(const std::filesystem::path& staging_parent,
    const std::filesystem::path& package, std::string_view signed_feed);

// Arguments exclude the executable name. Run before creating any windows. A
// nonempty exit_code means this process was invoked as the update helper. When
// consumed is true, pass no command-line document arguments to normal startup.
[[nodiscard]] UpdateStartup run_update_startup(std::span<const std::wstring_view> arguments,
    const P256PublicKey& trusted_key, UpdateTarget target);

// Call only after the application's normal startup succeeds. It acknowledges
// the restarted version and arranges best-effort cleanup of the helper files.
void signal_update_ready(UpdateStartup& startup) noexcept;

}
