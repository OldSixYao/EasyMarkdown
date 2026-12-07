#pragma once

#include "reader/gif_animation.h"

#include <array>

namespace easymarkdown::reader::gif {

using Color = std::array<std::uint8_t, 4>;

struct FrameRect {
    std::uint32_t left{}, top{}, right{}, bottom{};

    [[nodiscard]] std::uint32_t width() const noexcept { return right - left; }
    [[nodiscard]] std::uint32_t height() const noexcept { return bottom - top; }
    [[nodiscard]] bool empty() const noexcept { return left == right || top == bottom; }
    [[nodiscard]] std::size_t bytes() const noexcept { return static_cast<std::size_t>(width()) * height() * 4u; }
};

[[nodiscard]] FrameRect unite(FrameRect first, FrameRect second) noexcept;
[[nodiscard]] std::vector<std::uint8_t> read_pixels(const LocalImage& canvas, FrameRect area);
[[nodiscard]] FrameRect changed_pixels(const LocalImage& canvas, FrameRect area,
    std::span<const std::uint8_t> prior) noexcept;
void fill(LocalImage& canvas, FrameRect area, Color color) noexcept;
void restore(LocalImage& canvas, FrameRect area, std::span<const std::uint8_t> pixels) noexcept;
void overlay(LocalImage& canvas, FrameRect area, std::span<const std::uint8_t> pixels) noexcept;

} // namespace easymarkdown::reader::gif
