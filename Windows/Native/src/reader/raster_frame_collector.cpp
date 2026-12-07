#include "reader/raster_frame_collector.h"
#include "reader/gif_animation_composition.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace easymarkdown::reader {
namespace {

constexpr auto no_loop = std::numeric_limits<std::uint32_t>::max();

} // namespace

bool FrameCollector::active(const void* context) noexcept {
    return !static_cast<const FrameCollector*>(context)->stop_.stop_requested();
}

bool FrameCollector::accept_timed(void* context, const FrameCanvas* size, std::uint32_t duration, std::uint32_t loop_start,
    const std::uint8_t* pixels, std::size_t bytes) noexcept {
    const auto repeat = loop_start == no_loop ? std::nullopt : std::optional<std::uint32_t>(0);
    return accept(context, *size, duration, {loop_start, repeat}, {pixels, bytes});
}

bool FrameCollector::accept_counted(void* context, const FrameCanvas* size, std::uint32_t duration, std::uint32_t plays,
    const std::uint8_t* pixels, std::size_t bytes) noexcept {
    const auto repeat = plays == 1 ? std::nullopt : std::optional(plays == 0 ? 0u : plays - 1);
    return accept(context, *size, duration, {repeat ? 0u : no_loop, repeat}, {pixels, bytes});
}

std::optional<GifAnimation> FrameCollector::finish(bool complete) {
    if (stop_.stop_requested()) return std::nullopt;
    if (animation_ && (!complete || !close_loop())) {
        animation_->sequence.frames.clear();
        animation_->sequence.repeat_count.reset();
    }
    return std::move(animation_);
}

bool FrameCollector::accept(void* context, const FrameCanvas& size, std::uint32_t duration, Playback playback,
    std::span<const std::uint8_t> pixels) noexcept {
    if (!active(context) || size.width == 0 || size.height == 0 || size.width > maximum_preview_image_edge ||
        size.height > maximum_preview_image_edge || pixels.size() != static_cast<std::size_t>(size.width) * size.height * 4u) return false;
    try {
        return static_cast<FrameCollector*>(context)->append(size, std::chrono::milliseconds(duration), playback, pixels);
    } catch (...) {
        return false;
    }
}

std::optional<GifFramePatch> FrameCollector::patch(const LocalImage& frame, std::span<const std::uint8_t> prior,
    std::chrono::milliseconds duration) {
    const auto dirty = gif::changed_pixels(frame, {0, 0, frame.width, frame.height}, prior);
    if (dirty.bytes() > available_) return std::nullopt;
    available_ -= dirty.bytes();
    return GifFramePatch{dirty.left, dirty.top, dirty.width(), dirty.height(), gif::read_pixels(frame, dirty), duration};
}

bool FrameCollector::close_loop() {
    if (!loop_entry_) return true;
    auto& sequence = animation_->sequence;
    const auto index = loop_entry_->patch;
    auto restart = patch(loop_entry_->image, previous_->pixels, sequence.frames[index].duration);
    if (!restart) return false;
    sequence.loop_point = GifLoopPoint{std::move(*restart), index + 1};
    return true;
}

bool FrameCollector::append(const FrameCanvas& size, std::chrono::milliseconds duration, Playback playback,
    std::span<const std::uint8_t> pixels) {
    const bool at_loop_entry = elapsed_.count() != 0 && elapsed_.count() == playback.loop_start;
    elapsed_ += duration;
    if (!animation_) {
        LocalImage poster{size.width, size.height, size.source_width, size.source_height, {pixels.begin(), pixels.end()}};
        animation_ = GifAnimation{std::move(poster), {duration, playback.repeats, {}}};
        const auto required = pixels.size() * (playback.loop_start == 0 ? 2u : 1u);
        if (required >= available_) return false;
        available_ -= required;
        return true;
    }
    const auto& poster = animation_->poster;
    if (size.width != poster.width || size.height != poster.height) return false;
    auto& sequence = animation_->sequence;
    const auto& prior = previous_ ? previous_->pixels : poster.pixels;
    if (!at_loop_entry && std::ranges::equal(prior, pixels)) {
        (sequence.frames.empty() ? sequence.poster_duration : sequence.frames.back().duration) += duration;
        return true;
    }
    LocalImage frame{size.width, size.height, size.source_width, size.source_height, {pixels.begin(), pixels.end()}};
    auto next_patch = patch(frame, prior, duration);
    if (!next_patch) return false;
    if (at_loop_entry) loop_entry_ = LoopEntry{frame, sequence.frames.size()};
    sequence.frames.push_back(std::move(*next_patch));
    previous_ = std::move(frame);
    return true;
}

} // namespace easymarkdown::reader
