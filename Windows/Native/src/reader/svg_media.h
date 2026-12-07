#pragma once

namespace easymarkdown::reader {

struct SvgMedia {
    bool dark{};
    bool reduce_motion{};

    bool operator==(const SvgMedia&) const = default;
};

// CSS pixels in the embedded image's layout box, independent of monitor DPI.
struct SvgViewport {
    float width{}, height{};

    [[nodiscard]] explicit operator bool() const noexcept { return width > 0 && height > 0; }
    bool operator==(const SvgViewport&) const = default;
};

} // namespace easymarkdown::reader
