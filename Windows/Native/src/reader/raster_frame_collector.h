#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader {

// These four fields match the raster canvas passed by the Rust decoders.
struct FrameCanvas {
    std::uint32_t source_width{}, source_height{}, width{}, height{};
};

using KeepDecoding = bool (*)(const void* context);
using ReceiveFrame = bool (*)(void* context, const FrameCanvas*, std::uint32_t duration, std::uint32_t repeat,
    const std::uint8_t* pixels, std::size_t size);

class FrameCollector {
public:
    FrameCollector(std::stop_token stop, std::size_t byte_budget) : stop_(stop), available_(byte_budget) {}

    static bool active(const void* context) noexcept;
    static bool accept_timed(void* context, const FrameCanvas* size, std::uint32_t duration, std::uint32_t loop_start,
        const std::uint8_t* pixels, std::size_t bytes) noexcept;
    static bool accept_counted(void* context, const FrameCanvas* size, std::uint32_t duration, std::uint32_t plays,
        const std::uint8_t* pixels, std::size_t bytes) noexcept;
    [[nodiscard]] std::optional<GifAnimation> finish(bool complete);

private:
    struct Playback { std::uint32_t loop_start; std::optional<std::uint32_t> repeats; };
    struct LoopEntry { LocalImage image; std::size_t patch; };

    static bool accept(void* context, const FrameCanvas& size, std::uint32_t duration, Playback playback,
        std::span<const std::uint8_t> pixels) noexcept;
    [[nodiscard]] std::optional<GifFramePatch> patch(const LocalImage& frame, std::span<const std::uint8_t> prior,
        std::chrono::milliseconds duration);
    [[nodiscard]] bool close_loop();
    [[nodiscard]] bool append(const FrameCanvas& size, std::chrono::milliseconds duration, Playback playback,
        std::span<const std::uint8_t> pixels);

    std::stop_token stop_;
    std::size_t available_;
    std::chrono::milliseconds elapsed_{};
    std::optional<GifAnimation> animation_;
    std::optional<LocalImage> previous_;
    std::optional<LoopEntry> loop_entry_;
};

} // namespace easymarkdown::reader
