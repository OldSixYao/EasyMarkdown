#pragma once

#include <windows.h>

#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace easymarkdown::platform {

inline constexpr UINT open_instance_message = WM_APP + 55;

class OpenInstance {
public:
    explicit OpenInstance(const std::filesystem::path& scope = {});
    ~OpenInstance();
    OpenInstance(const OpenInstance&) = delete;
    OpenInstance& operator=(const OpenInstance&) = delete;

    // Relative paths are resolved in the sending process before transfer.
    [[nodiscard]] bool forward(std::span<const std::filesystem::path> paths) const noexcept;

    // Call on the window thread. A successful request posts open_instance_message to that thread.
    [[nodiscard]] bool listen() noexcept;
    [[nodiscard]] std::vector<std::filesystem::path> take_pending();
    // Stop accepting new requests only when no previously accepted request is waiting.
    [[nodiscard]] bool pause_if_idle() noexcept;
    void resume() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace easymarkdown::platform
