#pragma once

#include "reader/gif_animation.h"

#include <chrono>
#include <mutex>
#include <semaphore>
#include <stop_token>

namespace easymarkdown::reader {

inline constexpr unsigned concurrent_encoded_images = 2;

class EncodedImageSlot {
public:
    explicit EncodedImageSlot(std::stop_token stop) {
        while (!stop.stop_requested()) {
            if (slots_.try_acquire_for(std::chrono::milliseconds(20))) {
                acquired_ = true;
                return;
            }
        }
    }
    ~EncodedImageSlot() { if (acquired_) slots_.release(); }
    EncodedImageSlot(const EncodedImageSlot&) = delete;
    EncodedImageSlot& operator=(const EncodedImageSlot&) = delete;

    [[nodiscard]] bool ready() const noexcept { return acquired_; }

private:
    inline static std::counting_semaphore<concurrent_encoded_images> slots_{concurrent_encoded_images};
    bool acquired_{};
};

[[nodiscard]] inline std::unique_lock<std::timed_mutex> acquire_image_decode_slot(std::stop_token stop) {
    static std::timed_mutex mutex;
    std::unique_lock lock(mutex, std::defer_lock);
    while (!stop.stop_requested() && !lock.try_lock_for(std::chrono::milliseconds(20))) {}
    return lock;
}

// Both the frame-only and animated paths use one admission pass and share the decode lock.
// The caller must own the image decode slot.
[[nodiscard]] std::optional<GifAnimation> decode_gif_in_slot(std::span<std::uint8_t> bytes,
    std::stop_token stop, std::size_t byte_budget);

} // namespace easymarkdown::reader
