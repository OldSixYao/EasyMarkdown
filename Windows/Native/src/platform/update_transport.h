#pragma once

#include "platform/update_feed.h"

#include <chrono>
#include <functional>
#include <memory>
#include <stop_token>

namespace easymarkdown::platform::updates {

enum class TransportErrorKind {
    canceled, timeout, network, http_failure, redirect_blocked, invalid_response, too_large, length_mismatch, filesystem,
};

struct TransportError {
    TransportErrorKind kind;
    unsigned long status{}; // HTTP status for http_failure, otherwise a native error when available.
};

struct UpdateHttpHeaders {
    unsigned status{};
    std::string location;
    std::optional<std::uint64_t> content_length;
    bool encoded{};
};

using UpdateDeadline = std::chrono::steady_clock::time_point;
// Runs on the download worker after each successful write, with the signed package length.
using UpdateProgress = std::function<void(std::uint64_t received, std::uint64_t total)>;

class UpdateResponse {
public:
    virtual ~UpdateResponse() = default;
    [[nodiscard]] virtual const UpdateHttpHeaders& headers() const noexcept = 0;
    [[nodiscard]] virtual std::expected<std::size_t, TransportError> read(std::span<std::byte> bytes,
        std::stop_token stop, UpdateDeadline deadline) = 0;
};

class UpdateTransport {
public:
    virtual ~UpdateTransport() = default;
    // Perform exactly one GET. Redirects, buffering limits and work deadlines belong to the caller.
    [[nodiscard]] virtual std::expected<std::unique_ptr<UpdateResponse>, TransportError> get(std::string_view url,
        std::stop_token stop, UpdateDeadline deadline) = 0;
};

struct DownloadedFeed {
    std::string final_url;
    std::string envelope;
};

class DownloadedPackage {
public:
    ~DownloadedPackage();
    DownloadedPackage(DownloadedPackage&& other) noexcept;
    DownloadedPackage& operator=(DownloadedPackage&& other) = delete;
    DownloadedPackage(const DownloadedPackage&) = delete;
    DownloadedPackage& operator=(const DownloadedPackage&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    // The receiving installer verifies the package again and owns deletion of the file and its staging directory.
    [[nodiscard]] std::filesystem::path release_for_installer() && noexcept;

private:
    explicit DownloadedPackage(std::filesystem::path path) noexcept;

    std::filesystem::path path_;

    friend std::expected<DownloadedPackage, TransportError> download_update_package(UpdateTransport& transport,
        const VerifiedUpdate& update, const std::filesystem::path& staging_parent, std::stop_token stop,
        const UpdateProgress& progress);
};

// These blocking entry points belong on an update worker. Validate the returned feed
// with check_update before selecting a package and verify the package before consuming it.
[[nodiscard]] std::expected<DownloadedFeed, TransportError> fetch_update_feed(std::stop_token stop = {});
[[nodiscard]] std::expected<DownloadedFeed, TransportError> fetch_update_feed(UpdateTransport& transport,
    std::stop_token stop = {});
[[nodiscard]] std::expected<std::string, TransportError> fetch_release_notes(const VerifiedUpdate& update,
    std::stop_token stop = {});
[[nodiscard]] std::expected<std::string, TransportError> fetch_release_notes(UpdateTransport& transport,
    const VerifiedUpdate& update, std::stop_token stop = {});
[[nodiscard]] std::expected<DownloadedPackage, TransportError> download_update_package(const VerifiedUpdate& update,
    const std::filesystem::path& staging_parent, std::stop_token stop = {}, const UpdateProgress& progress = {});
[[nodiscard]] std::expected<DownloadedPackage, TransportError> download_update_package(UpdateTransport& transport,
    const VerifiedUpdate& update, const std::filesystem::path& staging_parent, std::stop_token stop = {},
    const UpdateProgress& progress = {});

}
