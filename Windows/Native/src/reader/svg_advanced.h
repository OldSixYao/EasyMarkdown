#pragma once

#include "reader/gif_animation.h"

namespace easymarkdown::reader::svg {

[[nodiscard]] SvgViewport responsive_size(std::span<const std::uint8_t> source, std::stop_token stop, SvgMedia media) noexcept;
[[nodiscard]] std::optional<LocalImage> render_extended(std::span<const std::uint8_t> source, std::stop_token stop, SvgMedia media,
    SvgViewport viewport);
[[nodiscard]] std::optional<GifAnimation> render_animated(std::span<const std::uint8_t> source, std::stop_token stop,
    std::size_t byte_budget, SvgMedia media, SvgViewport viewport);
[[nodiscard]] std::optional<GifAnimation> render_animated_png(std::span<const std::uint8_t> source, std::stop_token stop,
    std::size_t byte_budget);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> export_extended(std::span<const std::uint8_t> source, std::stop_token stop,
    SvgMedia media);

} // namespace easymarkdown::reader::svg
