#include "reader/gif_animation.h"
#include "reader/apng_image.h"
#include "reader/image_cache_budget.h"
#include "reader/local_image_queue.h"
#include "reader/markdown_reader.h"
#include "reader/remote_image.h"

#include <commctrl.h>
#include <d2d1.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>

void check_reader_idle_preview();
void check_reader_responsive_svg();
void check_reader_long_image();
void check_reader_keeps_the_previous_svg_during_resize();

namespace {

namespace reader = easymarkdown::reader;
namespace document = easymarkdown::document;
using Byte = std::uint8_t;
using Color = std::array<Byte, 4>;
using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;

constexpr Color transparent{0, 0, 0, 0};
constexpr Color black{0, 0, 0, 255};
constexpr Color red{0, 0, 255, 255};
constexpr Color green{0, 255, 0, 255};
constexpr Color blue{255, 0, 0, 255};

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

void append_word(std::vector<Byte>& output, std::uint16_t value) {
    output.push_back(static_cast<Byte>(value & 0xffu));
    output.push_back(static_cast<Byte>(value >> 8u));
}

struct Frame {
    std::uint16_t left{}, top{}, width{1}, height{1};
    std::vector<Byte> indexes{1};
    std::uint16_t delay{4};
    Byte disposal{1};
    bool uses_transparency{true};
};

void append_frame(std::vector<Byte>& output, const Frame& frame) {
    const auto control = static_cast<Byte>((frame.disposal << 2u) | (frame.uses_transparency ? 1u : 0u));
    output.insert(output.end(), {0x21, 0xf9, 0x04, control});
    append_word(output, frame.delay);
    output.insert(output.end(), {0, 0, 0x2c});
    append_word(output, frame.left);
    append_word(output, frame.top);
    append_word(output, frame.width);
    append_word(output, frame.height);
    output.insert(output.end(), {0, 2});

    // This small fixture resets the LZW dictionary before each literal. All codes stay three bits wide.
    std::vector<Byte> coded;
    unsigned bits = 0, used = 0;
    const auto append_code = [&](unsigned code) {
        bits |= code << used;
        used += 3;
        if (used >= 8) {
            coded.push_back(static_cast<Byte>(bits));
            used -= 8;
            bits >>= 8;
        }
    };
    require(frame.indexes.size() == static_cast<std::size_t>(frame.width) * frame.height);
    for (const auto color : frame.indexes) {
        append_code(4);
        append_code(color);
    }
    append_code(5);
    if (used > 0) {
        coded.push_back(static_cast<Byte>(bits));
    }
    for (std::size_t start = 0; start < coded.size(); start += 255) {
        const auto length = std::min<std::size_t>(coded.size() - start, 255);
        output.push_back(static_cast<Byte>(length));
        const auto first = coded.begin() + static_cast<std::ptrdiff_t>(start);
        output.insert(output.end(), first, first + static_cast<std::ptrdiff_t>(length));
    }
    output.push_back(0);
}

std::vector<Byte> gif(std::uint16_t width, std::uint16_t height, std::span<const Frame> frames,
    std::optional<std::uint16_t> repeat_count = std::nullopt) {
    std::vector<Byte> output{'G', 'I', 'F', '8', '9', 'a'};
    append_word(output, width);
    append_word(output, height);
    output.insert(output.end(), {0x81, 0, 0, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255});
    if (repeat_count) {
        output.insert(output.end(), {0x21, 0xff, 0x0b, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 3, 1});
        append_word(output, *repeat_count);
        output.push_back(0);
    }
    for (const auto& frame : frames) {
        append_frame(output, frame);
    }
    output.push_back(0x3b);
    return output;
}

Color pixel(const reader::LocalImage& canvas, std::uint32_t x, std::uint32_t y) {
    require(x < canvas.width && y < canvas.height);
    const auto offset = static_cast<std::ptrdiff_t>(y * canvas.stride() + x * 4);
    Color result{};
    std::copy_n(canvas.pixels.begin() + offset, result.size(), result.begin());
    return result;
}

void apply_patch(reader::LocalImage& canvas, const reader::GifFramePatch& patch) {
    require(patch.left + patch.width <= canvas.width && patch.top + patch.height <= canvas.height);
    require(patch.pixels.size() == static_cast<std::size_t>(patch.stride()) * patch.height);
    for (std::uint32_t row = 0; row < patch.height; ++row) {
        const auto input = static_cast<std::ptrdiff_t>(row * patch.stride());
        const auto output = static_cast<std::ptrdiff_t>((patch.top + row) * canvas.stride() + patch.left * 4);
        std::copy_n(patch.pixels.begin() + input, patch.stride(), canvas.pixels.begin() + output);
    }
}

void composites_offsets_and_transparent_pixels() {
    const std::array frames{
        Frame{.left = 1, .width = 2, .indexes = {1, 0}, .delay = 7},
        Frame{.left = 2, .indexes = {2}, .delay = 13},
        Frame{.left = 1, .width = 2, .indexes = {0, 3}, .delay = 4},
    };
    auto input = gif(4, 2, frames, std::uint16_t{0});
    const auto decoded = reader::decode_gif_animation(input);
    require(decoded && decoded->animated() && decoded->sequence.repeat_count == 0u);
    require(decoded->poster.width == 4 && decoded->poster.height == 2 && decoded->sequence.poster_duration == 70ms);
    require(decoded->sequence.frames.size() == 2 && decoded->sequence.frames[0].duration == 130ms);

    auto canvas = decoded->poster;
    require(pixel(canvas, 0, 0) == transparent && pixel(canvas, 1, 0) == red && pixel(canvas, 2, 0) == transparent);
    apply_patch(canvas, decoded->sequence.frames[0]);
    require(pixel(canvas, 1, 0) == red && pixel(canvas, 2, 0) == green);
    apply_patch(canvas, decoded->sequence.frames[1]);
    require(pixel(canvas, 1, 0) == red && pixel(canvas, 2, 0) == blue);
}

void applies_restore_previous_and_transparent_background() {
    const std::array frames{
        Frame{.width = 3, .indexes = {1, 1, 1}, .disposal = 1},
        Frame{.left = 1, .indexes = {2}, .disposal = 3},
        Frame{.left = 2, .indexes = {3}, .disposal = 2},
        Frame{.indexes = {2}},
    };
    auto input = gif(3, 1, frames, std::uint16_t{2});
    // An unrelated application extension can come before the looping extension.
    input.insert(input.begin() + 25, {0x21, 0xff, 0x0b, 'E', 'X', 'A', 'M', 'P', 'L', 'E', '1', '.', '0', '0', 1, 42, 0});
    const auto decoded = reader::decode_gif_animation(input);
    require(decoded && decoded->sequence.repeat_count == 2u && decoded->sequence.frames.size() == 3);
    auto canvas = decoded->poster;
    apply_patch(canvas, decoded->sequence.frames[0]);
    require(pixel(canvas, 1, 0) == green);
    apply_patch(canvas, decoded->sequence.frames[1]);
    require(pixel(canvas, 1, 0) == red && pixel(canvas, 2, 0) == blue);
    apply_patch(canvas, decoded->sequence.frames[2]);
    require(pixel(canvas, 0, 0) == green && pixel(canvas, 1, 0) == red && pixel(canvas, 2, 0) == transparent);
}

void applies_opaque_background_and_delays() {
    const std::array frames{
        Frame{.left = 1, .indexes = {1}, .delay = 1, .disposal = 2, .uses_transparency = false},
        Frame{.left = 2, .indexes = {3}, .delay = 2, .uses_transparency = false},
    };
    auto input = gif(3, 1, frames);
    const auto decoded = reader::decode_gif_animation(input);
    require(decoded && !decoded->sequence.repeat_count && decoded->sequence.poster_duration == 100ms && decoded->sequence.frames[0].duration == 20ms);
    auto canvas = decoded->poster;
    require(pixel(canvas, 0, 0) == black && pixel(canvas, 1, 0) == red);
    apply_patch(canvas, decoded->sequence.frames[0]);
    require(pixel(canvas, 0, 0) == black && pixel(canvas, 1, 0) == black && pixel(canvas, 2, 0) == blue);
}

void limits_cached_pixels_and_falls_back_cleanly() {
    const std::array frames{Frame{}, Frame{.left = 1, .indexes = {2}}, Frame{.left = 2, .indexes = {3}}};
    auto input = gif(300, 200, frames, std::uint16_t{0});
    constexpr auto poster_bytes = 300 * 200 * 4;
    const auto small_patches = reader::decode_gif_animation(input, {}, poster_bytes + 8);
    require(small_patches && small_patches->animated() && small_patches->cached_bytes() == poster_bytes + 8);
    require(small_patches->sequence.frames[0].width == 1 && small_patches->sequence.frames[0].height == 1);
    const auto fallback = reader::decode_gif_animation(input, {}, poster_bytes + 7);
    require(fallback && !fallback->animated() && !fallback->sequence.repeat_count && fallback->cached_bytes() == poster_bytes);
    require(fallback->poster.pixels == small_patches->poster.pixels);
    auto wide = gif(20'000, 8, std::array{Frame{.width = 100, .indexes = std::vector<Byte>(100, 1)}});
    const auto reduced = reader::decode_gif_animation(wide);
    require(reduced && reduced->poster.source_width == 20'000 && reduced->poster.width == 1'280 && reduced->poster.height == 1);
}

void handles_single_frame_and_invalid_inputs() {
    auto input = gif(2, 2, std::array{Frame{.left = 1, .top = 1}});
    const auto single = reader::decode_gif_animation(input);
    require(single && !single->animated() && single->poster.width == 2 && pixel(single->poster, 1, 1) == red);
    auto too_many_pixels = gif(8'000, 4'001, std::array{Frame{}});
    auto too_many_frames = gif(2, 2, std::vector<Frame>(301));
    auto out_of_bounds = gif(2, 2, std::array{Frame{.left = 2}});
    auto damaged = std::span(input).first(9);
    require(!reader::decode_gif_animation(too_many_pixels));
    require(!reader::decode_gif_animation(too_many_frames) && !reader::decode_gif_animation(out_of_bounds));
    require(!reader::decode_gif_animation(damaged));
    std::stop_source stopped;
    stopped.request_stop();
    require(!reader::decode_gif_animation(input, stopped.get_token()));
    input[0] = 'P';
    require(!reader::decode_gif_animation(input));
}

void rejects_excessive_canvas_and_late_frames_before_poster() {
    const std::array frames{Frame{}, Frame{.left = 1, .indexes = {2}}};
    auto at_limit = gif(4'000, 4'000, frames);
    const auto accepted = reader::decode_gif_animation(at_limit);
    require(accepted && accepted->animated() && accepted->poster.source_width == 4'000 && accepted->poster.width == 1'280);
    auto too_much = gif(4'000, 4'001, frames);
    require(!reader::decode_gif_animation(too_much, {}, 0));
    require(!reader::decode_image_bytes(std::move(too_much)));

    auto long_animation = gif(2, 2, std::vector<Frame>(300));
    const auto all_frames = reader::decode_gif_animation(long_animation);
    require(all_frames && all_frames->sequence.frames.size() == 299);
    auto invalid_later = gif(2, 2, std::array{Frame{}, Frame{.left = 2}});
    require(!reader::decode_gif_animation(invalid_later, {}, 0));
    require(!reader::decode_image_bytes(std::move(invalid_later)));
}

void playback_steps_follow_visibility_and_loop_count() {
    using reader::GifPlaybackClock;
    using enum reader::GifStepKind;
    const reader::GifSequence sequence{50ms, std::uint16_t{1}, {{0, 0, 0, 0, {}, 30ms}, {0, 0, 0, 0, {}, 100ms}}};
    GifPlaybackClock clock(sequence.poster_duration);
    constexpr GifPlaybackClock::TimePoint start{};
    require(!clock.deadline() && clock.advance(sequence, start + 1000ms).kind == wait);
    clock.set_visible(true, start);
    require(clock.deadline() == start + 50ms && clock.advance(sequence, start + 49ms).kind == wait);
    clock.set_visible(false, start + 20ms);
    require(!clock.deadline() && clock.advance(sequence, start + 1000ms).kind == wait);
    clock.set_visible(true, start + 1000ms);
    require(clock.deadline() == start + 1030ms);
    const auto first = clock.advance(sequence, start + 1030ms);
    require(first.kind == patch && first.patch == 0 && clock.deadline() == start + 1060ms);
    const auto second = clock.advance(sequence, start + 1060ms);
    require(second.kind == patch && second.patch == 1 && clock.deadline() == start + 1160ms);
    require(clock.advance(sequence, start + 1160ms).kind == poster && clock.deadline() == start + 1210ms);
    require(clock.advance(sequence, start + 1210ms).kind == patch);
    require(clock.advance(sequence, start + 1240ms).kind == patch);
    require(clock.advance(sequence, start + 1340ms).kind == complete && !clock.deadline());
    clock.set_visible(true, start + 2000ms);
    require(clock.advance(sequence, start + 3000ms).kind == wait);

    const reader::GifSequence infinite{20ms, std::uint16_t{0}, {{0, 0, 0, 0, {}, 20ms}}};
    GifPlaybackClock looping(infinite.poster_duration);
    looping.set_visible(true, start);
    require(looping.advance(infinite, start + 20ms).kind == patch);
    require(looping.advance(infinite, start + 40ms).kind == poster);
    require(looping.advance(infinite, start + 60ms).kind == patch);
    require(looping.advance(infinite, start + 80ms).kind == poster);
    const reader::GifSequence once{30ms, std::nullopt, {{0, 0, 0, 0, {}, 30ms}}};
    GifPlaybackClock finite(once.poster_duration);
    finite.set_visible(true, start);
    require(finite.advance(once, start + 30ms).kind == patch);
    require(finite.advance(once, start + 60ms).kind == complete);
}

void late_animation_wakeups_keep_the_original_timeline() {
    using reader::GifPlaybackClock;
    using enum reader::GifStepKind;
    const reader::GifSequence sequence{40ms, std::uint16_t{0},
        {{0, 0, 0, 0, {}, 3ms}, {0, 0, 0, 0, {}, 57ms}}};
    GifPlaybackClock clock(sequence.poster_duration);
    constexpr GifPlaybackClock::TimePoint start{};
    clock.set_visible(true, start);
    const auto delayed = start + 48ms;
    const auto first = clock.advance(sequence, delayed);
    require(first.kind == patch && first.patch == 0 && clock.deadline() == start + 43ms);
    const auto latest = clock.advance(sequence, delayed);
    require(latest.kind == patch && latest.patch == 1 && clock.deadline() == start + 100ms);
    require(clock.advance(sequence, delayed).kind == wait);
    require(clock.advance(sequence, start + 104ms).kind == poster && clock.deadline() == start + 140ms);
    clock.set_visible(false, start + 122ms);
    clock.set_visible(true, start + 1'000ms);
    require(clock.deadline() == start + 1'018ms);
}

class ImageFile {
public:
    explicit ImageFile(std::wstring_view extension = L".gif") {
        GUID id{};
        wchar_t name[39]{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, static_cast<int>(std::size(name))) != 0);
        path = std::filesystem::temp_directory_path() / (std::wstring(L"EasyMarkdown-animation-").append(name).append(extension));
    }

    ~ImageFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
    ImageFile(const ImageFile&) = delete;
    ImageFile& operator=(const ImageFile&) = delete;

    void write(std::span<const Byte> bytes) const {
        std::ofstream stream(path, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        stream.close();
        require(stream.good());
    }

    std::filesystem::path path;
};

class MessageReceiver {
public:
    MessageReceiver() : handle(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)) { require(handle != nullptr); }
    ~MessageReceiver() { DestroyWindow(handle); }
    MessageReceiver(const MessageReceiver&) = delete;
    MessageReceiver& operator=(const MessageReceiver&) = delete;

    static constexpr UINT ready = WM_APP + 201;

    void wait_for(std::size_t count) const {
        const auto end = std::chrono::steady_clock::now() + 5s;
        std::size_t received = 0;
        while (received < count && std::chrono::steady_clock::now() < end) {
            MSG next{};
            while (PeekMessageW(&next, handle, ready, ready, PM_REMOVE)) ++received;
            if (received < count) std::this_thread::sleep_for(5ms);
        }
        require(received == count);
    }

    const HWND handle;
};

void worker_delivers_animation_and_falls_back_to_fit_cache() {
    const ImageFile first, second, third;
    const auto large = gif(1'280, 1'280, std::array{Frame{}});
    const auto moving = gif(900, 1'000, std::array{Frame{}, Frame{.left = 10, .width = 250, .height = 100,
        .indexes = std::vector<Byte>(25'000, 2)}}, std::uint16_t{0});
    first.write(large);
    second.write(large);
    third.write(moving);
    const auto document = first.path.parent_path() / L"animated-gif-tests.md";
    const std::vector<reader::ImageRequest> references{{first.path.filename().native()}, {second.path.filename().native()}, {third.path.filename().native()}};
    const MessageReceiver receiver;
    reader::ImageDecodeQueue queue(receiver.handle, MessageReceiver::ready);
    queue.replace_requests(document, references);
    receiver.wait_for(3);
    const auto bounded = queue.take_completed();
    require(bounded.size() == 3 && bounded[0].image && bounded[1].image && bounded[2].image);
    require(!bounded[0].animation && !bounded[1].animation && !bounded[2].animation);
    require(bounded[0].decoded_bytes() + bounded[1].decoded_bytes() + bounded[2].decoded_bytes() <= reader::local_image_cache_bytes);

    queue.replace_requests(document, {});
    queue.replace_requests(document, {references[2]});
    receiver.wait_for(1);
    const auto animation = queue.take_completed();
    require(animation.size() == 1 && animation[0].image && animation[0].animation);
    require(animation[0].animation->patch_bytes() == 100'000);
    auto canvas = *animation[0].image;
    apply_patch(canvas, animation[0].animation->frames[0]);
    require(pixel(canvas, 0, 0) == red && pixel(canvas, 10, 0) == green);
}

void worker_replaces_stale_svg_media_and_retains_raster_results() {
    const ImageFile vector(L".svg"), raster;
    constexpr std::string_view markup = R"svg(<svg width="8" height="6"><style>
        @media (prefers-color-scheme: dark) and (prefers-reduced-motion: reduce) { rect { fill: lime; } }
        </style><rect width="8" height="6" fill="red"/></svg>)svg";
    vector.write({reinterpret_cast<const Byte*>(markup.data()), markup.size()});
    raster.write(gif(2, 1, std::array{Frame{}}));
    const auto document = vector.path.parent_path() / L"appearance.md";
    const std::vector<reader::ImageRequest> references{{vector.path.filename().native()}, {raster.path.filename().native()}};
    const MessageReceiver receiver;
    reader::ImageDecodeQueue queue(receiver.handle, MessageReceiver::ready);
    queue.replace_requests(document, references);
    receiver.wait_for(2);
    queue.set_svg_media({.dark = true, .reduce_motion = true});
    receiver.wait_for(1);
    const auto latest = queue.take_completed();
    require(latest.size() == 2 && latest[0].request == references[1] && latest[1].request == references[0]);
    require(latest[0].image && !latest[0].svg_source);
    require(latest[1].image && latest[1].svg_source && pixel(*latest[1].image, 1, 1) == green);
}

void worker_plays_webp_without_wic_extensions() {
    // An independently generated lossless WebP with a 2 × 1 canvas and two distinct frames.
    constexpr Byte two_frames[]{
        0x52, 0x49, 0x46, 0x46, 0x84, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x58,
        0x0a, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4e,
        0x49, 0x4d, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4e, 0x4d, 0x46,
        0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x64, 0x00, 0x00, 0x02, 0x56, 0x50, 0x38, 0x4c, 0x10, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x00, 0x00,
        0x10, 0x07, 0x50, 0xc0, 0xfa, 0x47, 0x01, 0x03, 0x11, 0xd1, 0xff, 0x00, 0x41, 0x4e, 0x4d, 0x46,
        0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x8c, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c, 0x10, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x00, 0x00,
        0x00, 0x07, 0x50, 0x88, 0xa8, 0x7f, 0xff, 0x03, 0x11, 0xd1, 0xff, 0x00,
    };
    auto valid = std::vector<Byte>(std::begin(two_frames), std::end(two_frames));
    const auto poster = reader::decode_image_bytes(valid);
    require(poster && pixel(*poster, 0, 0) == Color{0, 64, 126, 128});
    auto excessive = valid;
    // Both VP8X dimensions are stored as 24-bit values minus one.
    excessive[24] = 0xaf; excessive[25] = 0x0f;
    excessive[27] = 0xa0; excessive[28] = 0x0f;
    require(!reader::decode_image_bytes(std::move(excessive)));

    const ImageFile fixture(L".webp");
    fixture.write(valid);
    const MessageReceiver receiver;
    reader::ImageDecodeQueue queue(receiver.handle, MessageReceiver::ready);
    const auto document = fixture.path.parent_path() / L"animated-webp-tests.md";
    queue.replace_requests(document, {{fixture.path.filename().native()}});
    receiver.wait_for(1);
    const auto decoded = queue.take_completed();
    require(decoded.size() == 1 && decoded[0].image && decoded[0].animation);
    const auto& sequence = *decoded[0].animation;
    require(sequence.poster_duration == 100ms && sequence.repeat_count == 0u && sequence.frames.size() == 1);
    auto canvas = *decoded[0].image;
    apply_patch(canvas, sequence.frames.front());
    require(sequence.frames.front().duration == 140ms && pixel(canvas, 0, 0) == Color{254, 16, 0, 255});
}

constexpr std::wstring_view png_animation =
    L"data:image/apng;base64,iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAACGFjVEwAAAADAAAAAbnqilYAAAAaZmNUTAAAAAAAAAAD"
    L"AAAAAgAAAAAAAAAAAAMAMgAAbw67EAAAABRJREFUeJxj/M/A8J8BCphgDBANAC8fAgK0KqlqAAAAGmZjVEwAAAABAAAAAwAAAAIAAAAAAAAAAAACABkC"
    L"Abg0g2EAAAAVZmRBVAAAAAJ4nGNgAIP/DRAaCQAAHAcBgBswrQkAAAAaZmNUTAAAAAMAAAADAAAAAgAAAAAAAAAAAAMAGQABWvQbugAAABNmZEFUAAAABHicY2DACv4z/AcABBYB/8GQi2MAAAAASUVORK5CYII=";

void worker_plays_standalone_animated_png() {
    auto input = reader::decode_data_image(png_animation);
    require(input && reader::has_apng_animation(*input));
    const auto still = reader::decode_apng_image(*input, {}, 0);
    require(still && !still->animated() && pixel(still->poster, 1, 0) == red);
    std::stop_source canceled;
    canceled.request_stop();
    require(!reader::decode_apng_image(*input, canceled.get_token()));
    const ImageFile fixture(L".apng");
    fixture.write(*input);
    const MessageReceiver receiver;
    reader::ImageDecodeQueue queue(receiver.handle, MessageReceiver::ready);
    queue.replace_requests(fixture.path.parent_path() / L"animated-png.md",
        {{fixture.path.filename().native()}, {std::wstring(png_animation)}});
    receiver.wait_for(2);
    const auto decoded = queue.take_completed();
    require(decoded.size() == 2);
    for (const auto& resource : decoded) {
        require(resource.image && resource.animation);
        const auto& sequence = *resource.animation;
        require(sequence.poster_duration == 60ms && !sequence.repeat_count && sequence.frames.size() == 2);
        auto frame = *resource.image;
        require(frame.width == 3 && frame.height == 2 && pixel(frame, 1, 0) == red);
        apply_patch(frame, sequence.frames[0]);
        require(sequence.frames[0].duration == 80ms && pixel(frame, 1, 0) == Color{128, 0, 127, 255} &&
            pixel(frame, 2, 1) == red);
        apply_patch(frame, sequence.frames[1]);
        require(sequence.frames[1].duration == 120ms && pixel(frame, 1, 0) == red && pixel(frame, 2, 1) == green);
    }
}

void updates_one_direct2d_bitmap_and_restores_poster() {
    class ComApartment {
    public:
        ComApartment() { require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))); }
        ~ComApartment() { CoUninitialize(); }
        ComApartment(const ComApartment&) = delete;
        ComApartment& operator=(const ComApartment&) = delete;
    } apartment;
    auto input = gif(2, 1, std::array{Frame{.width = 2, .indexes = {1, 1}}, Frame{.left = 1, .indexes = {2}}});
    const auto decoded = reader::decode_gif_animation(input);
    require(decoded && decoded->animated());

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> canvas;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<ID2D1RenderTarget> target;
    require(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    require(SUCCEEDED(wic->CreateBitmap(2, 1, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas)));
    require(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())));
    const auto pixels = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, pixels, 96.0F, 96.0F);
    require(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(canvas.Get(), properties, &target)));
    ComPtr<ID2D1Bitmap> bitmap;
    const auto& poster = decoded->poster;
    const auto bitmap_properties = D2D1::BitmapProperties(pixels, 96.0F, 96.0F);
    require(SUCCEEDED(target->CreateBitmap(D2D1::SizeU(2, 1), poster.pixels.data(), poster.stride(), bitmap_properties, &bitmap)));
    const auto verify = [&](Color first, Color second) {
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.0F));
        target->DrawBitmap(bitmap.Get(), D2D1::RectF(0, 0, 2, 1), 1.0F, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        require(SUCCEEDED(target->EndDraw()));
        std::array<Byte, 8> bytes{};
        require(SUCCEEDED(canvas->CopyPixels(nullptr, 8, static_cast<UINT>(bytes.size()), bytes.data())));
        require(std::ranges::equal(std::span(bytes).first<4>(), first));
        require(std::ranges::equal(std::span(bytes).last<4>(), second));
    };
    verify(red, red);
    const auto& patch = decoded->sequence.frames[0];
    const D2D1_RECT_U area{patch.left, patch.top, patch.left + patch.width, patch.top + patch.height};
    require(SUCCEEDED(bitmap->CopyFromMemory(&area, patch.pixels.data(), patch.stride())));
    verify(red, green);
    require(SUCCEEDED(bitmap->CopyFromMemory(nullptr, poster.pixels.data(), poster.stride())));
    verify(red, red);
}

std::wstring environment_value(PCWSTR name) {
    std::array<wchar_t, 512> buffer{};
    const auto length = GetEnvironmentVariableW(name, buffer.data(), static_cast<DWORD>(buffer.size()));
    return length != 0 && length < buffer.size() ? std::wstring(buffer.data(), length) : std::wstring{};
}

std::wstring desktop_name(HDESK desktop) {
    std::array<wchar_t, 256> buffer{};
    if (!desktop || !GetUserObjectInformationW(desktop, UOI_NAME, buffer.data(), static_cast<DWORD>(sizeof(buffer)), nullptr)) {
        return {};
    }
    return buffer.data();
}

void require_isolated_desktop() {
    const auto expected = environment_value(L"EASYMARKDOWN_TEST_DESKTOP");
    const auto current = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    auto active = desktop_name(input);
    if (input) CloseDesktop(input);
    if (active.empty()) active = environment_value(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    require(!expected.empty() && current == expected && !active.empty() && current != active);
}

class WindowHost {
public:
    explicit WindowHost(HWND owner = nullptr) : handle(CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"EasyMarkdown GIF test",
        WS_OVERLAPPEDWINDOW | (owner ? WS_POPUP : 0), 0, 0, 800, 580, owner, nullptr, GetModuleHandleW(nullptr), nullptr)) {
        require(handle != nullptr);
    }
    ~WindowHost() { DestroyWindow(handle); }
    WindowHost(const WindowHost&) = delete;
    WindowHost& operator=(const WindowHost&) = delete;

    const HWND handle;
};

LRESULT CALLBACK observe_timer(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR pointer) {
    if (message == WM_TIMER) ++*reinterpret_cast<unsigned*>(pointer);
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

template <typename Condition>
bool pump_for(std::chrono::milliseconds timeout, Condition done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (done()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return done();
}

void reader_stops_playback_when_scrolled_away_or_hidden(const ImageFile& image) {
    require_isolated_desktop();
    const auto source_file = image.path.parent_path() / L"animated-gif-reader-tests.md";
    std::string markdown = "![animation](" + image.path.filename().string() + ")\n\n";
    for (unsigned index = 0; index < 100; ++index) markdown += "A paragraph below the animated image.\n\n";
    auto parsed = document::parse_markdown(markdown, document::MarkdownMode::full);
    require(parsed.has_value());

    unsigned ticks = 0;
    const WindowHost host;
    reader::MarkdownReader view(host.handle, GetModuleHandleW(nullptr), 1, std::move(*parsed), document::MarkdownMode::full, source_file);
    require(view.handle() && SetWindowSubclass(view.handle(), observe_timer, 1, reinterpret_cast<DWORD_PTR>(&ticks)));
    require(MoveWindow(view.handle(), 0, 0, 750, 480, FALSE));
    ShowWindow(host.handle, SW_SHOWNOACTIVATE);
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    require(pump_for(5s, [&] { return ticks >= 3; }));

    SendMessageW(view.handle(), WM_VSCROLL, SB_BOTTOM, 0);
    UpdateWindow(view.handle());
    require(GetScrollPos(view.handle(), SB_VERT) > 100);
    static_cast<void>(pump_for(40ms, [] { return false; }));
    const auto offscreen = ticks;
    require(!pump_for(250ms, [&] { return ticks != offscreen; }));

    SendMessageW(view.handle(), WM_VSCROLL, SB_TOP, 0);
    require(pump_for(5s, [&] { return ticks >= offscreen + 3; }));
    ShowWindow(view.handle(), SW_HIDE);
    static_cast<void>(pump_for(40ms, [] { return false; }));
    const auto hidden = ticks;
    require(!pump_for(250ms, [&] { return ticks != hidden; }));
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    require(pump_for(5s, [&] { return ticks >= hidden + 3; }));
}

struct BudgetSignals { unsigned completions{}, ticks{}; };

LRESULT CALLBACK observe_budget(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR pointer) {
    auto& signals = *reinterpret_cast<BudgetSignals*>(pointer);
    if (message == WM_APP + 103) ++signals.completions;
    if (message == WM_TIMER) ++signals.ticks;
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

auto show_budgeted_reader(const WindowHost& host, BudgetSignals& signals, const std::filesystem::path& path,
    std::string_view source, reader::ImageCacheBudget& budget) {
    constexpr auto presentation = document::MarkdownMode::full;
    auto model = document::parse_markdown(source, presentation);
    require(model.has_value());
    auto view = std::make_unique<reader::MarkdownReader>(host.handle, GetModuleHandleW(nullptr), 1, std::move(*model),
        presentation, path, budget);
    require(view->handle() && SetWindowSubclass(view->handle(), observe_budget, 1, reinterpret_cast<DWORD_PTR>(&signals)));
    require(MoveWindow(view->handle(), 0, 0, 750, 480, FALSE));
    ShowWindow(host.handle, SW_SHOWNOACTIVATE);
    ShowWindow(view->handle(), SW_SHOWNOACTIVATE);
    return view;
}

void reader_updates_svg_media_after_changing_the_theme() {
    require_isolated_desktop();
    const ImageFile vector(L".svg");
    constexpr std::string_view markup = R"svg(<svg width="64" height="48"><style>
        @keyframes pulse { from { opacity: 1 } to { opacity: .25 } }
        @media (prefers-color-scheme: dark) { rect { animation: pulse 120ms linear infinite alternate; } }
        </style><rect width="64" height="48" fill="blue"/></svg>)svg";
    vector.write({reinterpret_cast<const Byte*>(markup.data()), markup.size()});
    const auto source = "![appearance](" + vector.path.filename().string() + ")\n\nBelow the image.";
    constexpr std::size_t bitmap_bytes = 64 * 48 * 4;
    constexpr std::size_t budget_bytes = bitmap_bytes * 64;
    reader::ImageCacheBudget budget({.document_bytes = budget_bytes});
    BudgetSignals signals;
    const WindowHost host;
    const auto view = show_budgeted_reader(host, signals, vector.path.parent_path() / L"appearance.md", source, budget);
    view->set_formatting(16, 780, false);
    require(pump_for(5s, [&] {
        return signals.completions == 1 && !budget.can_reserve(host.handle, budget_bytes - bitmap_bytes + 1);
    }));
    view->select_all();
    const auto selection = view->selected_text();
    const auto position = view->position();
    view->set_formatting(16, 780, true);
    require(pump_for(5s, [&] { return signals.completions >= 2 && signals.ticks >= 3; }));
    view->set_formatting(16, 780, false);
    require(pump_for(5s, [&] {
        return signals.completions >= 3 && budget.can_reserve(host.handle, budget_bytes - bitmap_bytes);
    }));
    const auto ticks = signals.ticks;
    require(!pump_for(180ms, [&] { return signals.ticks != ticks; }));
    require(view->selected_text() == selection && view->position().top_block == position.top_block &&
        std::abs(view->position().top_offset - position.top_offset) < 0.5F);
}

void reader_retries_when_another_window_closes(const ImageFile& image) {
    require_isolated_desktop();
    const auto source = "![animation](" + image.path.filename().string() + ")\n";
    const auto folder = image.path.parent_path();
    BudgetSignals loaded, waiting;
    const WindowHost first, second;
    reader::ImageCacheBudget budget({.document_count = 1, .process_count = 1});
    auto holding = show_budgeted_reader(first, loaded, folder / L"holding.md", source, budget);
    require(pump_for(5s, [&] { return loaded.ticks >= 2; }));
    const auto waiting_view = show_budgeted_reader(second, waiting, folder / L"waiting.md", source, budget);
    require(pump_for(5s, [&] { return waiting.completions >= 1; }));
    require(!pump_for(180ms, [&] { return waiting.completions > 1 || waiting.ticks > 0; }));

    holding.reset();
    require(pump_for(5s, [&] { return waiting.completions >= 2 && waiting.ticks >= 2; }));
}

void reader_plays_a_finite_heic_sequence() {
    require_isolated_desktop();
    BudgetSignals signals;
    const WindowHost host;
    constexpr std::size_t bitmap_bytes = 32 * 24 * 4;
    reader::ImageCacheBudget budget({.document_bytes = 2 * bitmap_bytes});
    const auto document = std::filesystem::path(EASYMARKDOWN_IMAGE_FIXTURES) / L"heic-sequence-reader.md";
    const auto view = show_budgeted_reader(host, signals, document, "![colour sequence](animation.heics)", budget);
    require(pump_for(5s, [&] { return signals.completions == 1 && !budget.can_reserve(host.handle, bitmap_bytes); }));
    require(pump_for(5s, [&] { return signals.ticks > 0 && budget.can_reserve(host.handle, bitmap_bytes); }));
    require(!budget.can_reserve(host.handle, bitmap_bytes + 1));
}

void reader_yields_its_document_budget_to_an_owned_preview(const ImageFile& image) {
    require_isolated_desktop();
    std::string source = "First paragraph.\n\nSecond paragraph.\n\n![animation](" + image.path.filename().string() + ")\n\n";
    for (int index = 0; index < 40; ++index) source += "A paragraph under the image.\n\n";
    const auto path = image.path.parent_path() / L"shared.md";
    BudgetSignals body_signals, preview_signals;
    const WindowHost main, owned(main.handle);
    require(GetAncestor(owned.handle, GA_ROOTOWNER) == main.handle);
    reader::ImageCacheBudget budget({.document_count = 1, .process_count = 2});
    auto body = show_budgeted_reader(main, body_signals, path, source, budget);
    body->select_all();
    body->scroll_to({1, 0});
    require(pump_for(5s, [&] { return body_signals.ticks >= 2; }));
    const auto selection = body->selected_text();
    const auto position = body->position();
    require(!selection.empty() && position.top_block > 0 && !budget.can_reserve(main.handle, 4));

    body->set_images_suspended(true);
    require(budget.can_reserve(main.handle, 4));
    auto preview = show_budgeted_reader(owned, preview_signals, path, source, budget);
    require(pump_for(5s, [&] { return preview_signals.ticks >= 2; }));
    require(!budget.can_reserve(main.handle, 4));

    preview.reset();
    const auto completions = body_signals.completions;
    body->set_images_suspended(false);
    require(pump_for(5s, [&] { return body_signals.completions > completions; }));
    require(body->selected_text() == selection && body->position().top_block == position.top_block &&
        body->position().top_offset == position.top_offset);
}

} // namespace

int main(int arguments, char** values) {
    try {
        if (arguments == 2 && std::string_view(values[1]) == "--desktop") {
            const ImageFile bitmap;
            bitmap.write(gif(64, 64, std::array{Frame{}, Frame{.left = 1, .indexes = {2}}}, std::uint16_t{0}));
            reader_stops_playback_when_scrolled_away_or_hidden(bitmap);
            reader_retries_when_another_window_closes(bitmap);
            reader_yields_its_document_budget_to_an_owned_preview(bitmap);
            reader_plays_a_finite_heic_sequence();
            const ImageFile apng(L".apng");
            const auto png_bytes = reader::decode_data_image(
                L"data:image/apng;base64,iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAACGFjVEwAAAACAAAAAPONk3AAAAAaZmNUTAAAAAAAAAADAAAAAgAAAAAAAAAAAAEACgAA"
                L"P7ZcWAAAABRJREFUeJxj/M/A8J8BCphgDBANAC8fAgK0KqlqAAAAGmZjVEwAAAABAAAAAwAAAAIAAAAAAAAAAAAHADIAAAH99wQAAAAYZmRBVAAAAAJ4nGNkYPj/nwEKmGAMEA0ALSECAjYzbHUAAAAASUVORK5CYII=");
            require(png_bytes.has_value());
            apng.write(*png_bytes);
            reader_stops_playback_when_scrolled_away_or_hidden(apng);
            const ImageFile vector(L".svg");
            constexpr std::string_view markup = R"(<svg width="40" height="14"><rect width="8" height="8" fill="blue">
                <animateTransform attributeName="transform" type="translate" from="1 0" to="28 0" dur="160ms"
                    repeatCount="indefinite"/>
            </rect></svg>)";
            vector.write({reinterpret_cast<const Byte*>(markup.data()), markup.size()});
            reader_stops_playback_when_scrolled_away_or_hidden(vector);
            const ImageFile styled(L".svg");
            constexpr std::string_view css = R"svg(<svg width="40" height="14"><style>
                @keyframes pulse { from { opacity: 1 } to { opacity: .25 } }
                image { animation: pulse 240ms 40ms linear infinite alternate; }
                </style><image width="40" height="14" href="data:image/gif;base64,R0lGODlhAwACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAAwACAAAIBgABCBwYEAAh+QQBDgABACwAAAAAAwACAIEAAP8AAAAAAAAAAAAIBgABCBwYEAA7"/>
                </svg>)svg";
            styled.write({reinterpret_cast<const Byte*>(css.data()), css.size()});
            reader_stops_playback_when_scrolled_away_or_hidden(styled);
            reader_updates_svg_media_after_changing_the_theme();
            check_reader_idle_preview();
            check_reader_responsive_svg();
            check_reader_long_image();
            check_reader_keeps_the_previous_svg_during_resize();
            std::cout << "GIF, APNG, HEIC and SVG: isolated playback checks passed.\n";
            return EXIT_SUCCESS;
        }
        composites_offsets_and_transparent_pixels();
        applies_restore_previous_and_transparent_background();
        applies_opaque_background_and_delays();
        limits_cached_pixels_and_falls_back_cleanly();
        handles_single_frame_and_invalid_inputs();
        rejects_excessive_canvas_and_late_frames_before_poster();
        playback_steps_follow_visibility_and_loop_count();
        late_animation_wakeups_keep_the_original_timeline();
        worker_delivers_animation_and_falls_back_to_fit_cache();
        worker_replaces_stale_svg_media_and_retains_raster_results();
        worker_plays_webp_without_wic_extensions();
        worker_plays_standalone_animated_png();
        updates_one_direct2d_bitmap_and_restores_poster();
        std::cout << "Raster animation: composition, limits, playback and worker checks passed.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "GIF animation failure: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
