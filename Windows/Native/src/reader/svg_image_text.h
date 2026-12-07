#pragma once

#include "reader/svg_image_attributes.h"

#include <string>
#include <vector>

namespace easymarkdown::reader::svg {

inline constexpr std::size_t maximum_text_units = 4096;
inline constexpr std::size_t maximum_text_group_units = 1024;
inline constexpr std::size_t maximum_text_spans = 128;
inline constexpr std::size_t maximum_text_path_units = 256 * 1024;

struct TextStyle {
    std::wstring families;
    float size{16};
    unsigned weight{400};
    bool italic{};
    bool oblique{};
    bool right_to_left{};
    enum class Anchor { start, middle, end } anchor{};
};

struct TextSpan {
    Attributes attributes;
    TextStyle style;
};

struct TextRun {
    std::wstring content;
    std::size_t span{};
};

struct SvgText {
    std::vector<TextSpan> spans;
    std::vector<TextRun> runs;

    [[nodiscard]] bool append(std::wstring_view source, std::size_t span);
    void finish() noexcept;

private:
    std::size_t units_{};
    bool has_text_{};
};

struct TextOutline {
    std::wstring path;
    float advance{};
};

[[nodiscard]] std::optional<TextStyle> inherit_text_style(const TextStyle& inherited, const Attributes& attributes);
[[nodiscard]] std::optional<TextOutline> outline_text(std::wstring_view text, const TextStyle& style);

} // namespace easymarkdown::reader::svg
