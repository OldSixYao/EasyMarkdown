#include "reader/gif_animation_composition.h"

#include <algorithm>
#include <cstring>

namespace easymarkdown::reader::gif {
namespace {

std::size_t offset(const LocalImage& canvas, std::uint32_t x, std::uint32_t y) noexcept {
    return static_cast<std::size_t>(y) * canvas.stride() + x * 4u;
}

} // namespace

FrameRect unite(FrameRect first, FrameRect second) noexcept {
    if (first.empty()) return second;
    if (second.empty()) return first;
    return {std::min(first.left, second.left), std::min(first.top, second.top),
        std::max(first.right, second.right), std::max(first.bottom, second.bottom)};
}

std::vector<std::uint8_t> read_pixels(const LocalImage& canvas, FrameRect area) {
    std::vector<std::uint8_t> pixels(area.bytes());
    if (area.empty()) return pixels;
    const auto row_bytes = area.width() * 4u;
    for (auto row = area.top; row < area.bottom; ++row) {
        const auto* source = canvas.pixels.data() + offset(canvas, area.left, row);
        auto* target = pixels.data() + (row - area.top) * row_bytes;
        std::memcpy(target, source, row_bytes);
    }
    return pixels;
}

FrameRect changed_pixels(const LocalImage& canvas, FrameRect area, std::span<const std::uint8_t> prior) noexcept {
    if (area.empty()) return {};
    FrameRect change{area.right, area.bottom, area.left, area.top};
    const auto row_bytes = area.width() * 4u;
    for (auto row = area.top; row < area.bottom; ++row) {
        const auto* present = canvas.pixels.data() + offset(canvas, area.left, row);
        const auto* earlier = prior.data() + (row - area.top) * row_bytes;
        if (std::memcmp(present, earlier, row_bytes) == 0) continue;
        auto left = area.left;
        while (std::memcmp(present + (left - area.left) * 4u, earlier + (left - area.left) * 4u, 4) == 0) ++left;
        auto last = area.right - 1;
        while (std::memcmp(present + (last - area.left) * 4u, earlier + (last - area.left) * 4u, 4) == 0) --last;
        change.left = std::min(change.left, left);
        change.top = std::min(change.top, row);
        change.right = std::max(change.right, last + 1);
        change.bottom = std::max(change.bottom, row + 1);
    }
    return change.left < change.right ? change : FrameRect{};
}

void fill(LocalImage& canvas, FrameRect area, Color color) noexcept {
    if (area.empty()) return;
    for (auto row = area.top; row < area.bottom; ++row) {
        auto* target = canvas.pixels.data() + offset(canvas, area.left, row);
        for (auto col = area.left; col < area.right; ++col) {
            std::memcpy(target, color.data(), color.size());
            target += color.size();
        }
    }
}

void restore(LocalImage& canvas, FrameRect area, std::span<const std::uint8_t> pixels) noexcept {
    if (area.empty()) return;
    const auto row_bytes = area.width() * 4u;
    for (auto row = area.top; row < area.bottom; ++row) {
        const auto* source = pixels.data() + (row - area.top) * row_bytes;
        auto* target = canvas.pixels.data() + offset(canvas, area.left, row);
        std::memcpy(target, source, row_bytes);
    }
}

void overlay(LocalImage& canvas, FrameRect area, std::span<const std::uint8_t> pixels) noexcept {
    if (area.empty()) return;
    const auto row_bytes = area.width() * 4u;
    for (auto row = area.top; row < area.bottom; ++row) {
        const auto* source = pixels.data() + (row - area.top) * row_bytes;
        auto* target = canvas.pixels.data() + offset(canvas, area.left, row);
        for (auto col = area.left; col < area.right; ++col, source += 4, target += 4) {
            const unsigned alpha = source[3];
            if (alpha == 0) continue;
            if (alpha == 255) {
                std::memcpy(target, source, 4);
                continue;
            }
            for (std::size_t plane = 0; plane < 4; ++plane) {
                target[plane] = static_cast<std::uint8_t>(source[plane] + (target[plane] * (255u - alpha) + 127u) / 255u);
            }
        }
    }
}

} // namespace easymarkdown::reader::gif

namespace easymarkdown::reader {

void GifPlaybackClock::set_visible(bool visible, TimePoint now) noexcept {
    if (completed_) return;
    if (visible && !deadline_) {
        deadline_ = now + remaining_;
    } else if (!visible && deadline_) {
        remaining_ = std::max(*deadline_ - now, Clock::duration{});
        deadline_.reset();
    }
}

GifStep GifPlaybackClock::advance(const GifSequence& sequence, TimePoint now) noexcept {
    if (!deadline_ || now < *deadline_) return {};
    if (next_patch_ < sequence.frames.size()) {
        const auto index = next_patch_++;
        *deadline_ += sequence.frames[index].duration;
        return {GifStepKind::patch, index};
    }
    if (!sequence.repeat_count || (*sequence.repeat_count != 0 && repeats_ == *sequence.repeat_count)) {
        deadline_.reset();
        completed_ = true;
        return {GifStepKind::complete, 0};
    }
    if (*sequence.repeat_count != 0) ++repeats_;
    if (const auto& loop = sequence.loop_point) {
        next_patch_ = loop->next_patch;
        *deadline_ += loop->restart.duration;
        return {GifStepKind::loop, 0};
    }
    next_patch_ = 0;
    *deadline_ += sequence.poster_duration;
    return {GifStepKind::poster, 0};
}

} // namespace easymarkdown::reader
