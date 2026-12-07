#pragma once

#include "reader/gif_animation.h"
#include "reader/image_cache_budget.h"

#include <windows.h>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace easymarkdown::reader {

struct ImageRequest {
    std::wstring reference;
    SvgViewport viewport;

    bool operator==(const ImageRequest&) const = default;
};

struct ImageDecodeResult {
    ImageCacheBudget::Lease reservation;
    ImageRequest request;
    std::optional<LocalImage> image;
    std::optional<GifSequence> animation;
    std::size_t deferred_bytes{};
    bool svg_source{};
    SvgViewport responsive_intrinsic_size;

    [[nodiscard]] bool budget_limited() const noexcept { return deferred_bytes != 0; }

    [[nodiscard]] std::size_t decoded_bytes() const noexcept {
        return (image ? image->decoded_bytes() : 0) + (animation ? animation->patch_bytes() : 0);
    }

    [[nodiscard]] std::size_t cache_bytes() const noexcept {
        const auto loop = image && animation && animation->repeat_count && !animation->loop_point ? image->decoded_bytes() : 0;
        return decoded_bytes() + loop;
    }
};

class ImageDecodeQueue {
public:
    ImageDecodeQueue(HWND receiver, UINT ready_message, ImageCacheBudget& budget = process_image_cache(), HWND document_window = nullptr);
    ~ImageDecodeQueue();
    ImageDecodeQueue(const ImageDecodeQueue&) = delete;
    ImageDecodeQueue& operator=(const ImageDecodeQueue&) = delete;

    void replace_requests(std::filesystem::path document, std::vector<ImageRequest> requests, bool allow_remote = false);
    void set_svg_media(SvgMedia media) noexcept;
    void clear() noexcept;
    [[nodiscard]] std::vector<ImageDecodeResult> take_completed();

private:
    struct SvgSource;

    struct Request {
        std::filesystem::path document;
        ImageRequest image;
        std::stop_token stop;
        bool allow_remote{};
        SvgMedia media;
        std::shared_ptr<const SvgSource> source;
    };

    struct CachedSvg {
        std::wstring reference;
        std::shared_ptr<const SvgSource> source;
    };

    void work(std::stop_token lifetime);
    [[nodiscard]] std::optional<Request> next(std::stop_token lifetime);
    void complete(const Request& request, ImageDecodeResult result);
    [[nodiscard]] ImageDecodeResult decode(const Request& request);
    void remember_svg(const Request& request, std::vector<std::uint8_t> source, SvgViewport intrinsic);
    void reserve_result(ImageDecodeResult& result);
    [[nodiscard]] std::vector<ImageRequest>::iterator first_undecoded();

    const HWND receiver_;
    const UINT ready_message_;
    ImageCacheBudget& budget_;
    const HWND document_window_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::filesystem::path document_;
    std::vector<ImageRequest> desired_;
    std::vector<ImageDecodeResult> completed_;
    std::vector<CachedSvg> svg_sources_;
    ImageRequest active_;
    std::stop_source active_stop_;
    bool allow_remote_{};
    SvgMedia media_;
    std::jthread worker_;
};

} // namespace easymarkdown::reader
