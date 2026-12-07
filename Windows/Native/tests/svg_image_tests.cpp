#include "reader/svg_image.h"
#include "reader/remote_image.h"

#include <windows.h>
#include <objbase.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace reader = easymarkdown::reader;
namespace fs = std::filesystem;

void require(bool condition, const std::source_location location = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(location.file_name()) + ":" + std::to_string(location.line()));
    }
}

std::optional<reader::LocalImage> decode(std::string_view source, std::stop_token stop = {}, reader::SvgMedia media = {}) {
    return reader::decode_svg_image(std::span(reinterpret_cast<const std::uint8_t*>(source.data()), source.size()), stop, media);
}

std::array<std::uint8_t, 4> pixel(const reader::LocalImage& image, std::uint32_t x, std::uint32_t y) {
    require(x < image.width && y < image.height);
    const auto byte = y * image.stride() + x * 4;
    return {image.pixels[byte], image.pixels[byte + 1], image.pixels[byte + 2], image.pixels[byte + 3]};
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        std::array<wchar_t, 39> name{};
        GUID guid{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, name.data(), static_cast<int>(name.size())) > 0);
        path_ = fs::temp_directory_path() / (L"easymarkdown-svg-" + std::wstring(name.data()));
        require(fs::create_directory(path_));
    }

    ~TemporaryDirectory() {
        std::error_code error;
        for (const wchar_t* name : {L"notes.md", L"local.svg", L"external.svg"}) {
            fs::remove(path_ / name, error);
        }
        fs::remove(path_, error);
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

    [[nodiscard]] fs::path path(const wchar_t* file) const { return path_ / file; }

private:
    fs::path path_;
};

void previews_premultiplied_pixels() {
    const auto image = decode(R"(<svg xmlns="http://www.w3.org/2000/svg" width="8px" height="4">
        <rect width="4" height="4" fill="red" opacity="0.5"/>
    </svg>)");
    require(image.has_value());
    require(image->width == 8 && image->height == 4 && image->source_width == 8 && image->source_height == 4);
    require(image->stride() == 32 && image->decoded_bytes() == 128);
    const auto covered = pixel(*image, 1, 1);
    require(covered[0] == 0 && covered[1] == 0 && std::abs(covered[2] - 128) <= 1 && covered[2] == covered[3]);
    require(pixel(*image, 7, 3) == std::array<std::uint8_t, 4>{});
}

void resolves_viewbox_prefix_and_inline_paint() {
    const auto image = decode(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" viewBox="10,20,8,4">
        <s:title>说明</s:title><s:metadata><note>Omitted metadata</note></s:metadata>
        <s:g fill="#ff0000"><s:rect x="10" y="20" width="4" height="4" fill="red"
            style="FILL: rgb(0, 255, 0) !IMPORTANT; fill: blue; fill-opacity: .5;"/></s:g>
    </s:svg>)");
    require(image.has_value());
    require(image->width == 300 && image->height == 150);
    const auto covered = pixel(*image, 1, 1);
    require(covered[0] == 0 && std::abs(covered[1] - 128) <= 1 && covered[2] == 0 && covered[1] == covered[3]);
    require(pixel(*image, 270, 1)[3] == 0);
}

void fits_viewbox_and_percentage_axes_in_the_default_image_rectangle() {
    const auto landscape = decode(R"(<svg viewBox="10 20 800 200" width="25%" height="80%">
        <rect x="10" y="20" width="800" height="200" fill="red"/>
    </svg>)");
    require(landscape && landscape->width == 300 && landscape->height == 75);
    require(pixel(*landscape, 298, 72)[2] == 255);
    const auto portrait = decode(R"(<svg viewBox="0 0 200 400"><rect width="200" height="400"/></svg>)");
    require(portrait && portrait->width == 75 && portrait->height == 150);
    const auto extended = decode(R"(<svg viewBox="0 0 200 400" width="25%" height="80%">
        <style>@media (prefers-color-scheme: light) { rect { fill: red } }</style>
        <rect width="200" height="400"/>
    </svg>)");
    require(extended && extended->width == portrait->width && extended->height == portrait->height);
    require(pixel(*extended, 73, 147)[2] == 255);
}

void measures_font_relative_dimensions_in_the_same_units_as_the_drawing() {
    const auto ordinary = decode(R"(<svg width="10ex" height="3em" style="font-size:150%">
        <rect width="100%" height="100%" fill="red"/>
    </svg>)");
    require(ordinary && ordinary->width == 120 && ordinary->height == 72);
    require(pixel(*ordinary, 117, 69)[2] == 255);
}

void renders_fragment_references() {
    const auto image = decode(R"svg(<svg width="12" height="8" xmlns:xlink="http://www.w3.org/1999/xlink">
        <defs>
            <linearGradient id="gradient"><stop offset="0" stop-color="blue"/><stop offset="1" stop-color="blue"/></linearGradient>
            <clipPath id="clip"><rect width="4" height="8"/></clipPath>
            <g id="tile" transform="translate(0 0) scale(1)"><rect width="8" height="8" fill="url(#gradient)" clip-path="url('#clip')"/></g>
        </defs>
        <use href="#tile" x="3"/>
    </svg>)svg");
    require(image.has_value());
    require(pixel(*image, 4, 3) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(pixel(*image, 1, 1)[3] == 0 && pixel(*image, 9, 1)[3] == 0);
}

void detects_utf16_and_scales_to_budget() {
    const std::string_view markup = R"(<svg width="3200" height="1600" viewBox="0 0 8 4">
        <rect width="8" height="4" fill="blue"/>
    </svg>)";
    std::vector<std::uint8_t> utf16{0xff, 0xfe};
    for (const auto character : markup) {
        utf16.push_back(static_cast<std::uint8_t>(character));
        utf16.push_back(0);
    }
    const auto image = reader::decode_svg_image(utf16);
    require(image.has_value());
    require(image->source_width == 3200 && image->source_height == 1600);
    require(image->width == 1280 && image->height == 640);
    require(pixel(*image, 1200, 600) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
}

void derives_missing_dimension_and_reads_utf8_bom() {
    const auto image = decode("\xef\xbb\xbf" R"(<?xml version="1.0" encoding="UTF-8"?>
        <svg width="100%" height="1in" viewBox="0 0 4 8"><rect width="4" height="8" fill="blue"/></svg>)");
    require(image.has_value());
    require(image->source_width == 48 && image->source_height == 96);
    require(image->width == 48 && image->height == 96);
    require(pixel(*image, 25, 40) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    const auto default_canvas = decode(R"(<svg><rect width="4" height="4"/></svg>)");
    require(default_canvas.has_value() && default_canvas->width == 300 && default_canvas->height == 150);
    require(!decode("This is text, not an SVG image."));
}

void rasterizes_svg_text_with_font_inheritance_and_anchor() {
    const auto image = decode(R"(<svg width="144" height="64" viewBox="0 0 144 64">
        <g font-family="'Segoe UI', sans-serif" font-size="30px" font-weight="700" fill="red" opacity=".5">
            <text x="72" y="38" text-anchor="middle">H&#x69;中文</text>
        </g>
    </svg>)");
    require(image.has_value() && image->width == 144 && image->height == 64);
    std::uint32_t first = image->width;
    std::uint32_t last = 0;
    unsigned covered = 0;
    for (std::uint32_t y = 0; y < image->height; ++y) {
        for (std::uint32_t x = 0; x < image->width; ++x) {
            const auto bgra = pixel(*image, x, y);
            if (bgra[3] < 32) continue;
            require(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == bgra[3] && bgra[3] <= 128);
            require(y < 44);
            first = (std::min)(first, x);
            last = (std::max)(last, x);
            ++covered;
        }
    }
    require(covered > 160 && first > 10 && first < 55 && last > 89 && last < 134);
    require(std::abs(static_cast<int>(first + last) - 144) < 12);
}

void accepts_svg_tspan_and_preserves_painter_order() {
    const auto image = decode(R"(<svg width="90" height="48">
        <rect width="90" height="48" fill="blue"/>
        <text x="8" y="34" font-size="32" style="font-family: sans-serif; font-weight: bold; fill:red">
            X<tspan fill="yellow">X</tspan></text>
        <rect x="0" y="0" width="12" height="48" fill="green"/>
    </svg>)");
    require(image.has_value() && image->width == 90);
    require(pixel(*image, 6, 20) == std::array<std::uint8_t, 4>{0, 128, 0, 255});
    unsigned red = 0;
    unsigned yellow = 0;
    unsigned blue = 0;
    for (std::uint32_t y = 8; y < 40; ++y) {
        for (std::uint32_t x = 12; x < 75; ++x) {
            const auto bgra = pixel(*image, x, y);
            blue += bgra == std::array<std::uint8_t, 4>{255, 0, 0, 255};
            if (bgra[2] > 200 && bgra[0] < 55) {
                if (x < 30 && bgra[1] < 55) ++red;
                if (x >= 26 && bgra[1] > 200) ++yellow;
            }
        }
    }
    require(red > 25 && yellow > 25 && blue > 200);
}

void applies_safe_internal_styles_in_document_order() {
    const auto image = decode(R"svg(<svg width="20" height="4">
        <defs><linearGradient id="paint"><stop offset="0" stop-color="green"/>
            <stop offset="1" stop-color="green"/></linearGradient></defs>
        <rect class="base" width="4" height="4" fill="gray"/>
        <rect x="4" class="base layered hot" width="4" height="4"/>
        <rect x="8" class="base" id="selected" width="4" height="4" style="fill: yellow"/>
        <rect x="12" id="priority" class="base" width="4" height="4" style="fill: aqua !important"/>
        <rect x="16" class="muted" width="4" height="4"/>
        <style><![CDATA[
            /* CSS is evaluated even when written after a shape. */
            .base, .unused {fill: blue}
            rect.base.layered {fill: red}
            .hot {fill: url(#paint) !important}
            #selected {fill: black !important}
            #priority {fill: white !important}
            .muted {fill: orange; fill-opacity: .25}
        ]]></style>
        <style>.base {fill: red; fill: blue} .muted {fill: red}</style>
    </svg>)svg");
    require(image.has_value());
    require(pixel(*image, 1, 1) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(pixel(*image, 5, 1) == std::array<std::uint8_t, 4>{0, 128, 0, 255});
    require(pixel(*image, 9, 1) == std::array<std::uint8_t, 4>{0, 0, 0, 255});
    require(pixel(*image, 13, 1) == std::array<std::uint8_t, 4>{255, 255, 0, 255});
    const auto faded = pixel(*image, 17, 1);
    require(faded[0] == 0 && faded[1] == 0 && faded[2] == faded[3] && std::abs(faded[3] - 64) <= 1);
}

void applies_type_and_class_rules_to_text() {
    const auto image = decode(R"(<svg width="96" height="42">
        <style type="text/css">text{font-family: sans-serif; font-weight: 700} .title {font-size: 28px; fill:blue}</style>
        <text class="title" x="8" y="32">Hi</text>
    </svg>)");
    require(image.has_value());
    unsigned blue = 0;
    for (std::uint32_t y = 0; y < 34; ++y) {
        for (std::uint32_t x = 8; x < 56; ++x) {
            const auto bgra = pixel(*image, x, y);
            blue += bgra[0] > 120 && bgra[1] == 0 && bgra[2] == 0;
        }
    }
    require(blue > 130);
}

void applies_parent_and_ancestor_styles() {
    const auto image = decode(R"(<svg width="12" height="4">
        <style>.plot rect {fill: blue} .plot > .mark {fill: red} svg .plot > g rect.shadow {fill: lime}</style>
        <g class="plot">
            <rect class="mark" width="4" height="4"/>
            <g><rect x="4" class="mark" width="4" height="4"/>
                <rect x="8" class="mark shadow" width="4" height="4"/></g>
        </g>
    </svg>)");
    require(image.has_value());
    require(pixel(*image, 1, 1) == std::array<std::uint8_t, 4>{0, 0, 255, 255});
    require(pixel(*image, 5, 1) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(pixel(*image, 9, 1) == std::array<std::uint8_t, 4>{0, 255, 0, 255});
}

void rasterizes_svg_filters_in_paint_order() {
    const auto image = decode(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="48" height="24">
        <defs><filter id="effect" filterUnits="userSpaceOnUse" x="0" y="0" width="48" height="24">
            <feGaussianBlur in="SourceGraphic" stdDeviation="2" result="soft"/>
            <feOffset in="soft" dx="4" result="shadow"/>
            <feMerge><feMergeNode in="shadow"/><feMergeNode in="SourceGraphic"/></feMerge>
        </filter></defs>
        <style>.shadowed {filter: url(#effect)}</style>
        <g transform="translate(3 0)"><rect x="6" y="5" width="12" height="12" fill="red" class="shadowed"/></g>
        <rect x="21" y="9" width="4" height="4" fill="blue"/>
    </svg>)svg");
    require(image.has_value());
    require(pixel(*image, 12, 10) == std::array<std::uint8_t, 4>{0, 0, 255, 255});
    require(pixel(*image, 23, 11) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    const auto spread = pixel(*image, 25, 11);
    require(spread[0] == 0 && spread[1] == 0 && spread[2] == spread[3] && spread[3] > 40 && spread[3] < 200);
    require(pixel(*image, 40, 19)[3] == 0);
}

void rasterizes_luminance_masks_and_pattern_paint() {
    const auto image = decode(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="12">
        <defs><mask id="visible" maskUnits="userSpaceOnUse" x="0" y="0" width="24" height="12">
            <rect width="12" height="12" fill="white"/><rect x="12" width="12" height="12" fill="black"/>
        </mask><pattern id="stripes" width="4" height="12" patternUnits="userSpaceOnUse">
            <rect width="2" height="12" fill="lime"/><rect x="2" width="2" height="12" fill="blue"/>
        </pattern></defs>
        <rect width="24" height="12" fill="url(#stripes)" mask="url(#visible)"/>
    </svg>)svg");
    require(image.has_value());
    require(pixel(*image, 0, 5) == std::array<std::uint8_t, 4>{0, 255, 0, 255});
    require(pixel(*image, 3, 5) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(pixel(*image, 14, 5)[3] == 0);
}

void rasterizes_text_along_an_svg_path() {
    const auto image = decode(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="108" height="48">
        <defs><path id="line" d="M6 35 L102 35"/></defs>
        <text font-family="Segoe UI" font-size="22" fill="red"><textPath href="#line" startOffset="12%">SVG中</textPath></text>
    </svg>)svg");
    require(image.has_value());
    unsigned glyphs = 0;
    unsigned trailing_glyph = 0;
    for (std::uint32_t y = 8; y < 36; ++y) {
        for (std::uint32_t x = 20; x < 100; ++x) {
            const auto bgra = pixel(*image, x, y);
            const bool ink = bgra[2] > 120 && bgra[0] == 0 && bgra[1] == 0;
            glyphs += ink;
            trailing_glyph += ink && x > 63;
        }
    }
    require(glyphs > 100 && trailing_glyph > 35);
    require(pixel(*image, 10, 29)[3] == 0);
}

constexpr std::string_view embedded_png = "data:image/png;base64,"
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGP4z8DQwMDw/z8ADX4DfuoeFyEAAAAASUVORK5CYII=";

void rasterizes_embedded_images_with_opacity_and_aspect_ratio() {
    const auto image = decode(std::string(R"(<svg width="24" height="16">
        <image x="4" width="16" height="16" opacity=".5" image-rendering="optimizeSpeed" href=")") +
        std::string(embedded_png) + R"("/></svg>)");
    require(image.has_value());
    require(pixel(*image, 6, 7) == std::array<std::uint8_t, 4>{0, 0, 64, 64});
    require(pixel(*image, 17, 7) == std::array<std::uint8_t, 4>{128, 0, 0, 128});
    require(pixel(*image, 2, 7)[3] == 0 && pixel(*image, 7, 1)[3] == 0);
}

void rasterizes_percent_encoded_images_in_a_filter() {
    const auto image = decode(R"svg(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
        width="8" height="5"><defs><filter id="clip" filterUnits="userSpaceOnUse" x="0" y="0" width="8" height="5">
        <feImage x="1" y="1" width="3" height="3" xlink:href="data:IMAGE/PNG,%89PNG%0D%0A%1A%0A%00%00%00%0DIHDR%00%00%00%01%00%00%00%01%08%06%00%00%00%1F%15%C4%89%00%00%00%0DIDATx%9Cc%60%F8%CF%F0%1F%00%04%01%01%FFq%EBG%E5%00%00%00%00IEND%AEB%60%82"/>
        </filter></defs><rect width="8" height="5" fill="red" filter="url(#clip)"/></svg>)svg");
    require(image.has_value());
    require(pixel(*image, 2, 2) == std::array<std::uint8_t, 4>{0, 255, 0, 255});
    require(pixel(*image, 6, 2)[3] == 0);
}

void rasterizes_embedded_jpeg_gif_and_webp() {
    constexpr std::string_view sources[]{
        "data:image/jpeg;base64,"
        "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ"
        "4RDgsLEBYQERMUFRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQUFBQUFBQUFBQUFBQUFBQU"
        "FBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBT/wAARCAACAAMDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAA"
        "AAAAAAAAj/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFQEBAQAAAAAAAAAAAAAAAAAABgj/xAAUEQEAAAAAAAAA"
        "AAAAAAAAAAAA/9oADAMBAAIRAxEAPwCdAAJdr//Z",
        "data:image/gif;base64,R0lGODdhAwACAIEAAMgUIwAAAAAAAAAAACwAAAAAAwACAAAIBgABCBwYEAA7",
        "data:image/webp;base64,UklGRh4AAABXRUJQVlA4TBEAAAAvAkAAAAdQiiJ3pP+BiOh/AAA=",
    };
    for (const auto source : sources) {
        const auto image = decode(std::string(R"(<svg width="3" height="2"><image href=")") +
            std::string(source) + R"("/></svg>)");
        require(image.has_value());
        const auto point = pixel(*image, 1, 1);
        require(std::abs(point[0] - 35) <= 2 && std::abs(point[1] - 20) <= 2 &&
            std::abs(point[2] - 200) <= 2 && point[3] == 255);
    }
}

void limits_embedded_image_work() {
    require(!decode(R"(<svg width="8" height="8"><image width="8" height="8"
        href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAQAAAAEAACAYAAACpyBCEAAAAAElFTkSuQmCC"/></svg>)"));
    const auto start = std::string(R"(<svg width="1100" height="1100"><defs>
        <image id="tile" width="1100" height="1100" preserveAspectRatio="none" href=")") +
        std::string(embedded_png) + R"("/></defs>)";
    const auto use = R"(<use href="#tile"/>)";
    require(decode(start + use + use + "</svg>").has_value());
    auto repeated = start;
    for (int index = 0; index < 30; ++index) repeated += use;
    require(!decode(repeated + "</svg>"));
}

void animated_svg_preview_starts_at_its_first_sample() {
    const auto image = decode(R"(<svg width="20" height="8"><rect x="8" y="1" width="4" height="4" fill="red">
        <animate attributeName="x" from="1" to="13" dur="240ms" fill="freeze"/>
    </rect></svg>)");
    require(image.has_value());
    require(pixel(*image, 2, 2) == std::array<std::uint8_t, 4>{0, 0, 255, 255});
    require(pixel(*image, 9, 2)[3] == 0);
}

void animated_svg_respects_cache_and_draw_work() {
    constexpr std::string_view markup = R"(<svg width="40" height="20"><rect width="5" height="5" fill="green">
        <animateTransform attributeName="transform" type="translate" from="2 3" to="24 3" dur="160ms"
            repeatCount="indefinite"/>
    </rect></svg>)";
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(markup.data()), markup.size());
    const auto animated = reader::decode_svg_animation(bytes, {});
    require(animated && animated->animated() && animated->sequence.repeat_count == 0u);
    require(pixel(animated->poster, 4, 5) == std::array<std::uint8_t, 4>{0, 128, 0, 255});
    require(animated->sequence.frames.size() == 3);
    const auto limited = reader::decode_svg_animation(bytes, {}, 6'500);
    require(limited && !limited->animated() && limited->poster.pixels == animated->poster.pixels);
    std::stop_source canceled;
    canceled.request_stop();
    require(!reader::decode_svg_animation(bytes, canceled.get_token()));
}

void svg_css_restarts_after_the_introduction() {
    using namespace std::chrono_literals;
    constexpr std::string_view markup = R"(<svg width="12" height="8">
        <style>
          @keyframes blink { from { fill: red; } to { fill: blue; } }
          .subject { animation: blink 160ms 80ms steps(2, end) infinite; }
        </style>
        <rect class="subject" width="12" height="8" fill="lime"/>
    </svg>)";
    const auto input = std::span(reinterpret_cast<const std::uint8_t*>(markup.data()), markup.size());
    const auto result = reader::decode_svg_animation(input, {});
    require(result && result->animated() && result->sequence.loop_point);
    const auto& sequence = result->sequence;
    require(sequence.repeat_count == 0u && sequence.poster_duration == 80ms);
    require(pixel(result->poster, 5, 3) == std::array<std::uint8_t, 4>{0, 255, 0, 255});
    const auto& restart = sequence.loop_point->restart;
    require(restart.duration == 80ms && sequence.loop_point->next_patch == 1);
    require(restart.pixels.size() == 12 * 8 * 4);
    require(restart.pixels[0] == 0 && restart.pixels[1] == 0 && restart.pixels[2] == 255);
    auto clock = reader::GifPlaybackClock(sequence.poster_duration);
    const auto start = reader::GifPlaybackClock::TimePoint{};
    clock.set_visible(true, start);
    require(clock.advance(sequence, start + 80ms).kind == reader::GifStepKind::patch);
    require(clock.advance(sequence, start + 160ms).kind == reader::GifStepKind::patch);
    require(clock.advance(sequence, start + 240ms).kind == reader::GifStepKind::loop);
    require(clock.advance(sequence, start + 320ms).patch == 1);
    const auto poster = reader::decode_svg_animation(input, {}, 12 * 8 * 4 + 1);
    require(poster && !poster->animated() && poster->poster.pixels == result->poster.pixels);
}

void rejects_external_resources_and_active_content() {
    const std::string_view unsupported[]{
        R"(<svg><script>void(0)</script><rect width="8" height="8"/></svg>)",
        R"svg(<svg onload="void(0)"><rect width="8" height="8"/></svg>)svg",
        R"(<svg><foreignObject><div/></foreignObject><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="https://example.invalid/icon.png"/><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="pigment.png"/><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="file:///temporary/image.png"/><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="data:image/svg+xml,%3Csvg%20width='1'%20height='1'/%3E"/><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="data:image/png;base64,aW52YWxpZA=="/><rect width="8" height="8"/></svg>)",
        R"(<svg><image href="easymarkdown-embedded:0"/><rect width="8" height="8"/></svg>)",
        R"(<svg><use href="file:///nonexistent.svg#mark"/></svg>)",
        R"(<svg xmlns:xlink="http://www.w3.org/1999/xlink"><use xlink:href="other.svg#mark"/></svg>)",
        R"(<svg xml:base="https://example.invalid/"><rect width="8" height="8"/></svg>)",
        R"svg(<svg><rect width="8" height="8" style="fill:uRL(https://example.invalid/color)"/></svg>)svg",
        R"svg(<svg><rect width="8" height="8" fill="url(&#x68;ttps://example.invalid/color)"/></svg>)svg",
        R"svg(<svg><rect width="8" height="8" style="fill:u\72l(https://example.invalid/color)"/></svg>)svg",
        R"(<svg><style>@import 'https://example.invalid/style.css';</style><rect width="8" height="8"/></svg>)",
        R"svg(<svg><style>.marker {fill:url(https://example.invalid/brush)}</style><rect class="marker" width="8" height="8"/></svg>)svg",
        R"svg(<svg><style>.marker {--brush:url(file:///tmp/pattern.svg)}</style><rect width="8" height="8"/></svg>)svg",
        R"svg(<svg><style>.marker {fill:u\72l(https://example.invalid/paint)}</style><rect width="8" height="8"/></svg>)svg",
        R"svg(<svg><style>.marker {fill:ur/**/l(https://example.invalid/paint)}</style><rect width="8" height="8"/></svg>)svg",
        R"svg(<svg><style>@font-face {font-family: foo; src:url(file:///font.ttf)}</style><text>foo</text></svg>)svg",
        R"(<svg><style><script>0</script></style><rect width="8" height="8"/></svg>)",
        R"(<svg><style xml:base="https://example.invalid/">.x{fill:red}</style><rect width="8" height="8"/></svg>)",
        R"(<svg><style>.plot + rect {fill:red}</style><rect width="8" height="8"/></svg>)",
        R"(<svg><style>rect:hover {fill:red}</style><rect width="8" height="8"/></svg>)",
        R"(<?xml-stylesheet type="text/css" href="https://example.invalid/style.css"?><svg><rect width="8" height="8"/></svg>)",
        R"(<!DOCTYPE svg SYSTEM "https://example.invalid/synthetic.dtd"><svg><rect width="8" height="8"/></svg>)",
        R"(<!DOCTYPE svg [<!ENTITY paint "blue">]><svg><rect width="8" height="8" fill="&paint;"/></svg>)",
        R"(<svg xmlns="https://example.invalid/not-svg"><rect width="8" height="8"/></svg>)",
        R"svg(<svg><text x="2" y="15" font-family="url(https://example.invalid/font)">text</text></svg>)svg",
        R"(<svg><text><script>0</script>text</text></svg>)",
        R"(<svg><text><tspan xml:base="file:///">text</tspan></text></svg>)",
    };
    for (const auto sample : unsupported) {
        require(!decode(sample));
    }
}

void rejects_over_budget_invalid_and_canceled_drawings() {
    const std::string_view invalid[]{
        R"(<svg width="16385" height="1"><rect width="4" height="4"/></svg>)",
        R"(<svg width="4096" height="4096"><rect width="4" height="4"/></svg>)",
        R"(<svg width="1e99" height="4"><rect width="4" height="4"/></svg>)",
        R"(<svg width="0" height="4"><rect width="4" height="4"/></svg>)",
        R"(<svg viewBox="0 0 -10 10"><rect width="4" height="4"/></svg>)",
        R"(<svg viewBox="0 0 8 4"><path d="M1e100 0 L1 1"/></svg>)",
        R"svg(<svg><rect width="8" height="8" transform="translate(scale(2))"/></svg>)svg",
        R"(<svg><rect width="4" height="4"></svg>)",
        R"(<svg><use href="#unknown"/></svg>)",
        R"(<svg><defs><g id="repeat"><use href="#repeat"/></g></defs><use href="#repeat"/></svg>)",
        R"(<svg><rect id="repeat" width="4" height="4"/><path id="repeat" d="M0 0L4 4"/></svg>)",
        R"(<svg><textPath href="#curve">Unsupported path layout</textPath></svg>)",
        R"(<svg><text x="2 3" y="16">Unsupported coordinate list</text></svg>)",
        R"(<svg/>)",
    };
    for (const auto sample : invalid) {
        require(!decode(sample));
    }
    std::string growth = "<svg><defs><path id='n0' d='M0 0 L4 4'/>";
    for (int index = 1; index <= 32; ++index) {
        const auto previous = std::to_string(index - 1);
        growth += "<g id='n" + std::to_string(index) + "'><use href='#n" + previous + "'/><use href='#n" + previous + "'/></g>";
    }
    growth += "</defs><use href='#n32'/></svg>";
    require(!decode(growth));
    std::string depth = "<svg>";
    for (int index = 0; index < 70; ++index) depth += "<g>";
    depth += "<rect width='4' height='4'/>";
    for (int index = 0; index < 70; ++index) depth += "</g>";
    require(!decode(depth + "</svg>"));
    constexpr std::size_t vector_budget = reader::maximum_vector_image_bytes;
    const std::string heading = "<svg><rect width='1' height='1'/><!--";
    const std::string tail = "--></svg>";
    const auto oversize = heading + std::string(vector_budget - heading.size() - tail.size() + 1, ' ') + tail;
    require(!decode(oversize));
    std::string many_rules = "<svg><style>";
    for (int index = 0; index < 130; ++index) many_rules += ".c" + std::to_string(index) + "{fill:red}";
    require(!decode(many_rules + "</style><rect width='5' height='5'/></svg>"));
    require(!decode("<svg><style>/*" + std::string(66'000, ' ') + "*/</style><rect width='4' height='4'/></svg>"));
    require(!decode("<svg><text x='2' y='16'>" + std::string(5'000, 'X') + "</text></svg>"));
    std::stop_source stop;
    stop.request_stop();
    require(!decode(R"(<svg><rect width="4" height="4"/></svg>)", stop.get_token()));
}

void rasterizes_local_and_inline_markdown_images() {
    constexpr std::string_view svg = R"(<svg width="2" height="2"><rect width="2" height="2" fill="blue"/></svg>)";
    const TemporaryDirectory directory;
    const auto write = [&](const wchar_t* file, std::string_view body) {
        std::ofstream output(directory.path(file), std::ios::binary);
        output << body;
        require(output.good());
    };
    const auto markdown = directory.path(L"notes.md");
    write(L"notes.md", "![SVG](local.svg)\n");
    write(L"local.svg", svg);
    write(L"external.svg", R"(<svg width="2" height="2"><image href="https://example.invalid/icon.png"/></svg>)");
    const auto from_file = reader::decode_local_image(markdown, L"local.svg");
    const auto from_url = reader::decode_data_image(
        L"data:image/svg+xml,%3Csvg%20width='2'%20height='2'%3E%3Crect%20width='2'%20height='2'%20fill='blue'/%3E%3C/svg%3E");
    require(from_file.has_value());
    require(from_url.has_value());
    const auto from_bytes = reader::decode_image_bytes(*from_url);
    require(from_bytes.has_value());
    require(pixel(*from_file, 1, 1) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(from_file->pixels == from_bytes->pixels);
    require(!reader::decode_local_image(markdown, L"external.svg"));
}

void applies_the_default_media_through_the_native_preview() {
    constexpr std::string_view source = R"svg(<svg width="8" height="6" xmlns="http://www.w3.org/2000/svg">
      <style>rect { fill: black; } &#64;MeDiA (prefers-color-scheme: light) { rect { fill: red; } }</style>
      <style media="(prefers-color-scheme: dark)">rect { fill: blue !important; }</style>
      <style media="(prefers-reduced-motion: reduce)">rect { fill: lime !important; }</style>
      <rect width="8" height="6"/>
    </svg>)svg";
    const auto light = decode(source);
    require(light && light->width == 8 && light->height == 6);
    require(pixel(*light, 2, 2) == std::array<std::uint8_t, 4>{0, 0, 255, 255});
    const auto dark = decode(source, {}, {.dark = true});
    const auto reduced = decode(source, {}, {.dark = true, .reduce_motion = true});
    require(dark && dark->source_width == light->source_width && dark->source_height == light->source_height);
    require(pixel(*dark, 2, 2) == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    require(reduced && pixel(*reduced, 2, 2) == std::array<std::uint8_t, 4>{0, 255, 0, 255});
}

} // namespace

int main() {
    const auto tests = std::to_array<std::pair<std::string_view, void(*)()>>({
        {"premultiplied pixels", previews_premultiplied_pixels},
        {"viewport, namespace and inline paint", resolves_viewbox_prefix_and_inline_paint},
        {"intrinsic viewport with missing or percentage axes", fits_viewbox_and_percentage_axes_in_the_default_image_rectangle},
        {"font-relative root dimensions", measures_font_relative_dimensions_in_the_same_units_as_the_drawing},
        {"gradient, clipping and shared geometry", renders_fragment_references},
        {"UTF-16, dimensions and scaling", detects_utf16_and_scales_to_budget},
        {"dimensions, percentages and UTF-8 byte-order mark", derives_missing_dimension_and_reads_utf8_bom},
        {"SVG text, font inheritance and anchor", rasterizes_svg_text_with_font_inheritance_and_anchor},
        {"SVG inline text runs and painter order", accepts_svg_tspan_and_preserves_painter_order},
        {"internal styles, cascade, effects and source order", applies_safe_internal_styles_in_document_order},
        {"type and class styles on text", applies_type_and_class_rules_to_text},
        {"parent and ancestor selection", applies_parent_and_ancestor_styles},
        {"nested SVG filters and paint order", rasterizes_svg_filters_in_paint_order},
        {"SVG luminance masks and tiled paint", rasterizes_luminance_masks_and_pattern_paint},
        {"SVG text along a path", rasterizes_text_along_an_svg_path},
        {"embedded image colors, opacity and aspect ratio", rasterizes_embedded_images_with_opacity_and_aspect_ratio},
        {"percent-encoded raster in an SVG filter", rasterizes_percent_encoded_images_in_a_filter},
        {"embedded JPEG, GIF and WebP", rasterizes_embedded_jpeg_gif_and_webp},
        {"embedded image source and draw budgets", limits_embedded_image_work},
        {"SVG motion starts with the animated value", animated_svg_preview_starts_at_its_first_sample},
        {"SVG animation loop, cache fallback and cancellation", animated_svg_respects_cache_and_draw_work},
        {"CSS animation delay, looping and poster fallback", svg_css_restarts_after_the_introduction},
        {"no active content or external resources", rejects_external_resources_and_active_content},
        {"invalid, oversized and canceled drawings", rejects_over_budget_invalid_and_canceled_drawings},
        {"same-directory and data-URL image decoding", rasterizes_local_and_inline_markdown_images},
        {"default CSS media reaches the native preview", applies_the_default_media_through_the_native_preview},
    });
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::printf("PASS %.*s\n", static_cast<int>(name.size()), name.data());
        } catch (const std::exception& error) {
            std::fprintf(stderr, "FAIL %.*s at %s\n", static_cast<int>(name.size()), name.data(), error.what());
            return 1;
        }
    }
    return 0;
}
