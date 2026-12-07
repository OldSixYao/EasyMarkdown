#pragma once

#include "reader/svg_media.h"

#include <windows.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>

namespace easymarkdown::reader {

enum class OriginalImageSource { unavailable, local, remote };

// Classifies an explicit action without resolving a file or contacting a server.
[[nodiscard]] OriginalImageSource original_image_source(std::wstring_view reference) noexcept;

class PreparedOriginalImage {
public:
    ~PreparedOriginalImage();
    PreparedOriginalImage(PreparedOriginalImage&&) noexcept;
    PreparedOriginalImage& operator=(PreparedOriginalImage&&) noexcept;
    PreparedOriginalImage(const PreparedOriginalImage&) = delete;
    PreparedOriginalImage& operator=(const PreparedOriginalImage&) = delete;

    [[nodiscard]] OriginalImageSource source() const noexcept;
    [[nodiscard]] std::wstring_view target() const noexcept;
    // Called only after an explicit request to open this image.
    [[nodiscard]] bool open(HWND owner);

private:
    struct Target;
    explicit PreparedOriginalImage(std::unique_ptr<Target> target) noexcept;
    std::unique_ptr<Target> target_;

    friend std::optional<PreparedOriginalImage> prepare_original_image(const std::filesystem::path&,
        std::wstring_view, std::stop_token, const std::filesystem::path&, SvgMedia);
};

// Call on a worker for local images. The optional cache parent scopes the operation for tests.
// Browser targets are validated without making a connection. Embedded data has no original action.
[[nodiscard]] std::optional<PreparedOriginalImage> prepare_original_image(const std::filesystem::path& document,
    std::wstring_view reference, std::stop_token stop = {}, const std::filesystem::path& cache_parent = {}, SvgMedia media = {});

class OriginalImageRequest {
public:
    struct Completion { std::optional<PreparedOriginalImage> image; };

    OriginalImageRequest() noexcept = default;
    ~OriginalImageRequest();
    OriginalImageRequest(const OriginalImageRequest&) = delete;
    OriginalImageRequest& operator=(const OriginalImageRequest&) = delete;

    // Finishes the snapshot away from the window thread. The posted message carries no pointers.
    [[nodiscard]] bool start(HWND receiver, UINT completion_message, std::filesystem::path document, std::wstring_view reference,
        SvgMedia media = {}) noexcept;
    // A completion belongs to the generation posted in the message's WPARAM.
    [[nodiscard]] std::optional<Completion> take(WPARAM expected);
    void cancel() noexcept;

private:
    struct Work;
    std::shared_ptr<Work> active_;
};

} // namespace easymarkdown::reader
