#include "reader/local_image_queue.h"
#include "reader/apng_image.h"
#include "reader/avif_image.h"
#include "reader/gif_animation_decode_slot.h"
#include "reader/heif_image.h"
#include "reader/local_image_path.h"
#include "reader/remote_image.h"
#include "reader/svg_advanced.h"
#include "reader/svg_image.h"
#include "reader/webp_image.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <iterator>
#include <numeric>
#include <utility>

namespace easymarkdown::reader {
namespace {

constexpr std::size_t view_svg_source_bytes = 8 * 1024 * 1024;
constexpr std::size_t process_svg_source_bytes = 32 * 1024 * 1024;
std::atomic_size_t retained_svg_source_bytes{};

[[nodiscard]] std::vector<ImageRequest> unique_requests(std::vector<ImageRequest> requested) {
    std::vector<ImageRequest> result;
    result.reserve(std::min(requested.size(), local_image_cache_entries));
    for (auto& request : requested) {
        if (result.size() == local_image_cache_entries) break;
        if (!request.reference.empty() && !std::ranges::contains(result, request)) result.push_back(std::move(request));
    }
    return result;
}

[[nodiscard]] std::optional<std::vector<std::uint8_t>> load(const std::filesystem::path& document, std::wstring_view reference,
    bool allow_remote, std::stop_token stop) {
    if (stop.stop_requested()) return std::nullopt;
    if (is_remote_image_reference(reference)) {
        if (!allow_remote) return std::nullopt;
        return download_remote_image(reference, stop);
    }
    if (is_data_image_reference(reference)) {
        return decode_data_image(reference);
    }
    return read_local_image_file(document, reference, stop);
}

[[nodiscard]] ImageDecodeResult decoded_svg(const ImageRequest& request, std::span<const std::uint8_t> bytes,
    std::stop_token stop, SvgMedia media, SvgViewport intrinsic) {
    ImageDecodeResult result{.request = request, .svg_source = true, .responsive_intrinsic_size = intrinsic};
    // First return the natural geometry, then draw each responsive occurrence at its layout size.
    if (intrinsic && !request.viewport) return result;
    const auto viewport = intrinsic ? request.viewport : SvgViewport{};
    if (auto frames = decode_svg_animation(bytes, stop, local_image_cache_bytes / 2, media, viewport)) {
        if (frames->animated()) result.animation = std::move(frames->sequence);
        result.image = std::move(frames->poster);
    } else if (const auto slot = acquire_image_decode_slot(stop); slot.owns_lock()) {
        result.image = decode_svg_image(bytes, stop, media, viewport);
    }
    return result;
}

[[nodiscard]] ImageDecodeResult decoded_raster(const ImageRequest& request, std::vector<std::uint8_t> bytes, std::stop_token stop) {
    ImageDecodeResult result{.request = request};
    std::optional<GifAnimation> frames;
    if (has_gif_signature(bytes)) frames = decode_gif_animation(bytes, stop);
    else if (has_webp_signature(bytes)) frames = decode_webp_image(bytes, stop);
    else if (has_avif_signature(bytes)) frames = decode_avif_image(bytes, stop);
    else if (has_heif_signature(bytes)) frames = decode_heif_image(bytes, stop);
    else if (has_apng_animation(bytes, stop)) frames = decode_apng_image(bytes, stop);
    else result.image = decode_image_bytes(std::move(bytes), stop);
    if (frames) {
        if (frames->animated()) result.animation = std::move(frames->sequence);
        result.image = std::move(frames->poster);
    }
    return result;
}

} // namespace

struct ImageDecodeQueue::SvgSource {
    SvgSource(std::vector<std::uint8_t> input, SvgViewport intrinsic, SvgMedia media)
        : bytes(std::move(input)), intrinsic(intrinsic), media(media) {}
    ~SvgSource() { if (retained) retained_svg_source_bytes.fetch_sub(bytes.capacity(), std::memory_order_relaxed); }

    bool reserve() noexcept {
        auto used = retained_svg_source_bytes.load(std::memory_order_relaxed);
        while (bytes.capacity() <= process_svg_source_bytes - used) {
            if (retained_svg_source_bytes.compare_exchange_weak(used, used + bytes.capacity(), std::memory_order_relaxed)) {
                return retained = true;
            }
        }
        return false;
    }

    const std::vector<std::uint8_t> bytes;
    const SvgViewport intrinsic;
    const SvgMedia media;
    bool retained{};
};

ImageDecodeQueue::ImageDecodeQueue(HWND receiver, UINT ready_message, ImageCacheBudget& budget, HWND document_window)
    : receiver_(receiver), ready_message_(ready_message), budget_(budget), document_window_(document_window ? document_window : receiver),
      worker_([this](auto stop) { work(stop); }) {}

ImageDecodeQueue::~ImageDecodeQueue() {
    worker_.request_stop();
    clear();
    worker_.join();
}

void ImageDecodeQueue::replace_requests(std::filesystem::path document, std::vector<ImageRequest> requests,
    bool allow_remote) {
    auto desired = unique_requests(std::move(requests));
    {
        const std::scoped_lock lock(mutex_);
        const bool input_changed = document_ != document || allow_remote_ != allow_remote;
        if (!input_changed && desired_ == desired) return;
        const auto not_visible = [&](const auto& reference) { return !std::ranges::contains(desired, reference); };
        if (input_changed || not_visible(active_)) active_stop_.request_stop();
        if (input_changed) {
            completed_.clear();
            svg_sources_.clear();
        } else {
            std::erase_if(completed_, [&](const auto& result) { return not_visible(result.request); });
        }
        document_ = std::move(document);
        desired_ = std::move(desired);
        allow_remote_ = allow_remote;
    }
    changed_.notify_one();
}

void ImageDecodeQueue::set_svg_media(SvgMedia media) noexcept {
    {
        const std::scoped_lock lock(mutex_);
        if (media_ == media) return;
        media_ = media;
        std::erase_if(completed_, [](const auto& result) { return result.svg_source; });
    }
    changed_.notify_one();
}

void ImageDecodeQueue::clear() noexcept {
    const std::scoped_lock lock(mutex_);
    active_stop_.request_stop();
    desired_.clear();
    completed_.clear();
    svg_sources_.clear();
}

std::vector<ImageDecodeResult> ImageDecodeQueue::take_completed() {
    const std::scoped_lock lock(mutex_);
    const auto delivered = [&](const ImageRequest& request) {
        return std::ranges::contains(completed_, request, &ImageDecodeResult::request);
    };
    std::erase_if(desired_, delivered);
    return std::exchange(completed_, {});
}

std::vector<ImageRequest>::iterator ImageDecodeQueue::first_undecoded() {
    return std::ranges::find_if(desired_, [&](const auto& request) {
        return !std::ranges::contains(completed_, request, &ImageDecodeResult::request);
    });
}

std::optional<ImageDecodeQueue::Request> ImageDecodeQueue::next(std::stop_token lifetime) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, lifetime, [&] { return first_undecoded() != desired_.end(); });
    if (lifetime.stop_requested()) return std::nullopt;
    active_ = *first_undecoded();
    active_stop_ = std::stop_source{};
    const auto cached = std::ranges::find(svg_sources_, active_.reference, &CachedSvg::reference);
    auto source = cached != svg_sources_.end() ? cached->source : nullptr;
    if (source) std::rotate(cached, std::next(cached), svg_sources_.end());
    return Request{document_, active_, active_stop_.get_token(), allow_remote_, media_, std::move(source)};
}

void ImageDecodeQueue::complete(const Request& request, ImageDecodeResult result) {
    {
        const std::scoped_lock lock(mutex_);
        active_ = {};
        if (request.stop.stop_requested() || (result.svg_source && request.media != media_)) return;
        if (result.image) reserve_result(result);
        completed_.push_back(std::move(result));
    }
    PostMessageW(receiver_, ready_message_, 0, 0);
}

void ImageDecodeQueue::remember_svg(const Request& request, std::vector<std::uint8_t> bytes, SvgViewport intrinsic) {
    const auto stored = bytes.capacity();
    if (stored > view_svg_source_bytes || request.stop.stop_requested()) return;
    const std::scoped_lock lock(mutex_);
    if (request.stop.stop_requested()) return;
    auto used = std::accumulate(svg_sources_.begin(), svg_sources_.end(), std::size_t{},
        [](std::size_t total, const auto& entry) { return total + entry.source->bytes.capacity(); });
    while (!svg_sources_.empty() && (used + stored > view_svg_source_bytes || svg_sources_.size() >= local_image_cache_entries)) {
        used -= svg_sources_.front().source->bytes.capacity();
        svg_sources_.erase(svg_sources_.begin());
    }
    auto source = std::make_shared<SvgSource>(std::move(bytes), intrinsic, request.media);
    if (source->reserve()) svg_sources_.push_back({request.image.reference, std::move(source)});
}

ImageDecodeResult ImageDecodeQueue::decode(const Request& request) {
    if (request.source) {
        const auto& cached = *request.source;
        const auto intrinsic = cached.media == request.media ? cached.intrinsic : svg::responsive_size(cached.bytes, request.stop, request.media);
        return decoded_svg(request.image, cached.bytes, request.stop, request.media, intrinsic);
    }
    auto bytes = load(request.document, request.image.reference, request.allow_remote, request.stop);
    if (!bytes || request.stop.stop_requested()) return {.request = request.image};
    if (!may_be_svg_image(*bytes)) return decoded_raster(request.image, std::move(*bytes), request.stop);
    const auto intrinsic = svg::responsive_size(*bytes, request.stop, request.media);
    auto result = decoded_svg(request.image, *bytes, request.stop, request.media, intrinsic);
    if (intrinsic) remember_svg(request, std::move(*bytes), intrinsic);
    return result;
}

void ImageDecodeQueue::reserve_result(ImageDecodeResult& result) {
    const auto used = std::accumulate(completed_.begin(), completed_.end(), std::size_t{},
        [](std::size_t total, const auto& entry) { return total + entry.decoded_bytes(); });
    const auto remaining = local_image_cache_bytes - used;
    const auto reserve = [&] {
        return result.decoded_bytes() <= remaining ? budget_.reserve(document_window_, result.cache_bytes()) : std::nullopt;
    };
    auto reservation = reserve();
    if (!reservation && result.animation) {
        result.animation.reset();
        reservation = reserve();
    }
    if (reservation) {
        result.reservation = std::move(*reservation);
    } else {
        result.deferred_bytes = result.image->decoded_bytes();
        result.image.reset();
    }
}

void ImageDecodeQueue::work(std::stop_token lifetime) {
    try {
        while (const auto request = next(lifetime)) {
            ImageDecodeResult result{.request = request->image};
            const auto source = budget_.acquire_source(document_window_, request->stop);
            if (!source) {
                complete(*request, std::move(result));
                continue;
            }
            const EncodedImageSlot input(request->stop);
            try {
                if (input.ready()) result = decode(*request);
            } catch (const std::exception&) {
                // A failed allocation or file operation leaves the alternative text in the document.
            }
            complete(*request, std::move(result));
        }
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown image worker could not enqueue a result.\n");
    }
}

} // namespace easymarkdown::reader
