#pragma once

#include "reader/local_image.h"

#include <chrono>
#include <span>

namespace easymarkdown::reader {

struct GifFramePatch {
    std::uint32_t left{}, top{}, width{}, height{};
    std::vector<std::uint8_t> pixels;
    std::chrono::milliseconds duration{};

    [[nodiscard]] std::uint32_t stride() const noexcept { return width * 4; }
};

struct GifLoopPoint {
    GifFramePatch restart;
    std::size_t next_patch{};
};

struct GifSequence {
    std::chrono::milliseconds poster_duration{};
    // Absent plays once. Zero repeats indefinitely. Other values count extra plays.
    std::optional<std::uint32_t> repeat_count;
    // Each patch replaces premultiplied BGRA pixels on the previous display frame.
    // Restore the whole poster before restarting. An empty patch holds the current frame.
    std::vector<GifFramePatch> frames;
    // SVG can have a one-time introduction before its repeating section.
    std::optional<GifLoopPoint> loop_point{};

    [[nodiscard]] std::size_t patch_bytes() const noexcept;
};

struct GifAnimation {
    LocalImage poster;
    GifSequence sequence;

    [[nodiscard]] bool animated() const noexcept { return !sequence.frames.empty(); }
    [[nodiscard]] std::size_t cached_bytes() const noexcept;
};

enum class GifStepKind { wait, patch, poster, loop, complete };

struct GifStep {
    GifStepKind kind{GifStepKind::wait};
    std::size_t patch{};
};

class GifPlaybackClock {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit GifPlaybackClock(std::chrono::milliseconds poster_duration) noexcept : remaining_(poster_duration) {}

    void set_visible(bool visible, TimePoint now) noexcept;
    [[nodiscard]] std::optional<TimePoint> deadline() const noexcept { return deadline_; }
    [[nodiscard]] GifStep advance(const GifSequence& sequence, TimePoint now) noexcept;

private:
    Clock::duration remaining_;
    std::optional<TimePoint> deadline_;
    std::size_t next_patch_{};
    std::uint32_t repeats_{};
    bool completed_{};
};

[[nodiscard]] bool has_gif_signature(std::span<const std::uint8_t> bytes) noexcept;

// The caller owns the already validated source buffer throughout the decode. WIC's
// memory stream requires writable storage. The decoder only reads from it.
// If the animation exceeds the supplied cache allowance, retain only its poster.
[[nodiscard]] std::optional<GifAnimation> decode_gif_animation(std::span<std::uint8_t> bytes,
    std::stop_token stop = {}, std::size_t byte_budget = local_image_cache_bytes / 2);

} // namespace easymarkdown::reader
