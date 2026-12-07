#include "reader/svg_advanced.h"
#include "reader/raster_frame_collector.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>

namespace easymarkdown::reader::svg {
namespace {

struct SvgDrawing;

using FontVisitor = void (*)(void* context, const std::uint8_t* bytes, std::size_t size);
using SystemFonts = void (*)(std::uint32_t group, FontVisitor visitor, void* context);
using MarkupVisitor = bool (*)(void* context, const std::uint8_t* bytes, std::size_t size);
extern "C" {
bool easymarkdown_svg_responsive_size(const std::uint8_t* data, std::size_t size, KeepDecoding active, const void* context,
    std::uint32_t media_flags, float* width, float* height);
SvgDrawing* easymarkdown_svg_parse(const std::uint8_t* data, std::size_t size, SystemFonts fonts, FrameCanvas* dimensions,
    KeepDecoding active, const void* context, bool original_images, std::uint32_t media_flags,
    float viewport_width, float viewport_height, bool* viewport_dependent);
bool easymarkdown_svg_animate(const std::uint8_t* data, std::size_t size, SystemFonts fonts, KeepDecoding active,
    ReceiveFrame visitor, void* context, std::uint32_t media_flags, float viewport_width, float viewport_height, bool* viewport_dependent);
bool easymarkdown_png_animate(const std::uint8_t* data, std::size_t size, KeepDecoding active, ReceiveFrame visitor, void* context);
bool easymarkdown_svg_render(const SvgDrawing* drawing, std::uint8_t* data, std::size_t size);
bool easymarkdown_svg_write(const SvgDrawing* drawing, MarkupVisitor visitor, void* context);
void easymarkdown_svg_free(SvgDrawing* drawing);
}

using Drawing = std::unique_ptr<SvgDrawing, decltype(&easymarkdown_svg_free)>;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
using MemoryMap = std::unique_ptr<const void, decltype(&UnmapViewOfFile)>;

constexpr unsigned maximum_font_bytes = 32 * 1024 * 1024;

bool visit_font(const std::filesystem::path& path, FontVisitor receive, void* context) {
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    const Handle file(raw, CloseHandle);
    FILE_ATTRIBUTE_TAG_INFO tag{};
    LARGE_INTEGER size{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &tag, sizeof(tag)) ||
        (tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        !GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > maximum_font_bytes) return false;
    const Handle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr), CloseHandle);
    if (!mapping) return false;
    const MemoryMap view(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0), UnmapViewOfFile);
    if (!view) return false;
    receive(context, static_cast<const std::uint8_t*>(view.get()), static_cast<std::size_t>(size.QuadPart));
    return true;
}

void load_system_fonts(std::uint32_t group, FontVisitor receive, void* context) noexcept {
    try {
        std::array<wchar_t, MAX_PATH> path{};
        const auto length = GetSystemWindowsDirectoryW(path.data(), static_cast<UINT>(path.size()));
        if (!length || length >= path.size()) return;
        const auto fonts = std::filesystem::path(path.data()) / L"Fonts";
        // The SVG supplies family names to font matching only. Paths come from this system list.
        constexpr PCWSTR latin[]{L"segoeui.ttf", L"segoeuib.ttf", L"segoeuii.ttf", L"times.ttf", L"consola.ttf"};
        constexpr PCWSTR east_asian[]{L"msyh.ttc", L"simsun.ttc"};
        const auto candidates = group == 0 ? std::span<const PCWSTR>(latin) : std::span<const PCWSTR>(east_asian);
        for (const auto name : candidates) {
            if (visit_font(fonts / name, receive, context) && group != 0) return;
        }
    } catch (...) {
        // An unavailable font leaves the rest of the image renderable.
    }
}

bool copy_markup(void* context, const std::uint8_t* bytes, std::size_t size) noexcept {
    if (!size || size > maximum_vector_image_bytes) return false;
    try {
        auto& output = *static_cast<std::vector<std::uint8_t>*>(context);
        output.assign(bytes, bytes + size);
        return true;
    } catch (...) {
        return false;
    }
}

std::uint32_t media_flags(SvgMedia media) noexcept {
    return static_cast<std::uint32_t>(media.dark) | (static_cast<std::uint32_t>(media.reduce_motion) << 1);
}

Drawing parse(std::span<const std::uint8_t> source, FrameCanvas& canvas, std::stop_token stop, SvgMedia media,
    SvgViewport viewport, bool& viewport_dependent, bool original_images = false) {
    const auto active = [](const void* context) noexcept { return !static_cast<const std::stop_token*>(context)->stop_requested(); };
    return Drawing(easymarkdown_svg_parse(source.data(), source.size(), load_system_fonts, &canvas, active, &stop, original_images,
        media_flags(media), viewport.width, viewport.height, &viewport_dependent), easymarkdown_svg_free);
}

} // namespace

SvgViewport responsive_size(std::span<const std::uint8_t> source, std::stop_token stop, SvgMedia media) noexcept {
    SvgViewport result;
    const auto active = [](const void* context) noexcept { return !static_cast<const std::stop_token*>(context)->stop_requested(); };
    if (!easymarkdown_svg_responsive_size(source.data(), source.size(), active, &stop, media_flags(media), &result.width, &result.height)) return {};
    return result;
}

std::optional<LocalImage> render_extended(std::span<const std::uint8_t> source, std::stop_token stop, SvgMedia media,
    SvgViewport viewport) {
    if (stop.stop_requested()) return std::nullopt;
    FrameCanvas canvas;
    bool viewport_dependent{};
    const auto drawing = parse(source, canvas, stop, media, viewport, viewport_dependent);
    if (!drawing || stop.stop_requested()) return std::nullopt;
    LocalImage result{canvas.width, canvas.height, canvas.source_width, canvas.source_height,
        std::vector<std::uint8_t>(static_cast<std::size_t>(canvas.width) * canvas.height * 4u), viewport_dependent};
    if (!easymarkdown_svg_render(drawing.get(), result.pixels.data(), result.pixels.size()) || stop.stop_requested()) {
        return std::nullopt;
    }
    return result;
}

std::optional<GifAnimation> render_animated(std::span<const std::uint8_t> source, std::stop_token stop, std::size_t byte_budget,
    SvgMedia media, SvgViewport viewport) {
    FrameCollector collector(stop, byte_budget);
    bool viewport_dependent{};
    const auto complete = easymarkdown_svg_animate(source.data(), source.size(), load_system_fonts, &FrameCollector::active,
        &FrameCollector::accept_timed, &collector, media_flags(media), viewport.width, viewport.height, &viewport_dependent);
    auto animation = collector.finish(complete);
    if (animation) animation->poster.viewport_dependent = viewport_dependent;
    return animation;
}

std::optional<GifAnimation> render_animated_png(std::span<const std::uint8_t> source, std::stop_token stop, std::size_t byte_budget) {
    FrameCollector collector(stop, byte_budget);
    const auto complete = easymarkdown_png_animate(source.data(), source.size(), &FrameCollector::active,
        &FrameCollector::accept_counted, &collector);
    return collector.finish(complete);
}

std::optional<std::vector<std::uint8_t>> export_extended(std::span<const std::uint8_t> source, std::stop_token stop, SvgMedia media) {
    if (stop.stop_requested()) return std::nullopt;
    FrameCanvas canvas;
    bool viewport_dependent{};
    const auto drawing = parse(source, canvas, stop, media, {}, viewport_dependent, true);
    if (!drawing || stop.stop_requested()) return std::nullopt;
    std::vector<std::uint8_t> output;
    if (!easymarkdown_svg_write(drawing.get(), copy_markup, &output) || stop.stop_requested()) return std::nullopt;
    return output;
}

} // namespace easymarkdown::reader::svg
