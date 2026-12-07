#include "reader/image_cache_budget.h"
#include "reader/markdown_reader.h"

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <source_location>
#include <span>
#include <stdexcept>
#include <thread>

namespace {

namespace reader = easymarkdown::reader;
namespace document = easymarkdown::document;
using namespace std::chrono_literals;
constexpr UINT image_completion_message = WM_APP + 103;

void require(bool condition, const char* description, const std::source_location source = std::source_location::current()) {
    if (!condition) throw std::runtime_error(std::string(description) + " at line " + std::to_string(source.line()));
}

template <typename Predicate>
bool pump_until(std::chrono::milliseconds timeout, Predicate ready, UINT message_filter = 0) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, message_filter, message_filter, PM_REMOVE)) DispatchMessageW(&message);
        if (ready()) return true;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return ready();
}

class MemoryCanvas {
public:
    MemoryCanvas(int width, int height) {
        BITMAPINFO description{};
        description.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        description.bmiHeader.biWidth = width;
        description.bmiHeader.biHeight = -height;
        description.bmiHeader.biPlanes = 1;
        description.bmiHeader.biBitCount = 32;
        void* bytes{};
        bitmap_ = CreateDIBSection(nullptr, &description, DIB_RGB_COLORS, &bytes, nullptr, 0);
        dc_ = CreateCompatibleDC(nullptr);
        if (bitmap_ && dc_) previous_ = SelectObject(dc_, bitmap_);
        pixels_ = std::span(static_cast<std::uint32_t*>(bytes), bytes ? static_cast<std::size_t>(width) * height : 0);
    }
    ~MemoryCanvas() {
        if (previous_ && previous_ != HGDI_ERROR) SelectObject(dc_, previous_);
        if (dc_) DeleteDC(dc_);
        if (bitmap_) DeleteObject(bitmap_);
    }
    MemoryCanvas(const MemoryCanvas&) = delete;
    MemoryCanvas& operator=(const MemoryCanvas&) = delete;

    std::size_t printed_pixels(HWND window, std::uint32_t color) {
        require(previous_ && previous_ != HGDI_ERROR, "allocate an independent memory canvas");
        std::ranges::fill(pixels_, 0x00fb27a8u);
        SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc_), PRF_CLIENT);
        GdiFlush();
        return static_cast<std::size_t>(std::ranges::count_if(pixels_, [=](std::uint32_t pixel) {
            return (pixel & 0x00ffffffu) == color;
        }));
    }

private:
    HBITMAP bitmap_{};
    HDC dc_{};
    HGDIOBJ previous_{};
    std::span<std::uint32_t> pixels_;
};

LRESULT CALLBACK count_completed_images(HWND window, UINT message, WPARAM first, LPARAM second, UINT_PTR, DWORD_PTR data) {
    const auto result = DefSubclassProc(window, message, first, second);
    if (message == image_completion_message) ++*reinterpret_cast<unsigned*>(data);
    return result;
}

} // namespace

void check_reader_idle_preview() {
    constexpr auto mode = document::MarkdownMode::full;
    std::string markdown = "# Earlier\n\n";
    for (int index = 0; index < 36; ++index) markdown += "A paragraph above.\n\n";
    markdown += "## Viewport\n\n<details open><summary>Note</summary><p id='idle-note'>Visible needle.</p></details>\n\n"
        "![Poster](data:image/svg+xml,%3Csvg%20width='100'%20height='75'%3E%3Crect%20width='100'%20height='75'%20fill='%23f01234'/%3E%3C/svg%3E)\n\n"
        "```text\n" + std::string(160, 'w') + "\n```\n\n";
    for (int index = 0; index < 36; ++index) markdown += "A paragraph below.\n\n";
    auto model = document::parse_markdown(markdown, mode);
    require(model.has_value(), "parse the sleep fixture");

    const auto instance = GetModuleHandleW(nullptr);
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> host(CreateWindowExW(WS_EX_NOACTIVATE,
        L"STATIC", L"EasyMarkdown preview test", WS_OVERLAPPEDWINDOW, 0, 0, 800, 580, nullptr, nullptr, instance, nullptr), DestroyWindow);
    require(static_cast<bool>(host), "create the test owner");
    reader::ImageCacheBudget budget({.document_count = 1, .process_count = 1});
    constexpr auto delay = 400ms;
    const auto path = std::filesystem::temp_directory_path() / L"idle-preview.md";
    reader::MarkdownReader view(host.get(), instance, 1, std::move(*model), mode, path, budget, delay);
    require(view.handle() && MoveWindow(view.handle(), 0, 0, 730, 460, FALSE), "size the reader");
    ShowWindow(host.get(), SW_SHOWNOACTIVATE);
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    view.set_formatting(16, 780, true);
    const auto matches = document::find_matches(view.model(), L"Visible needle");
    require(matches.size() == 1 && view.model().anchor_position(L"idle-note").has_value(), "open the disclosure and find its text");
    view.show_matches(matches, 0);
    view.scroll_to({matches[0].start.block - 1, 0});
    auto selected = view.position();
    selected.anchor = {0, 0};
    selected.caret = {0, 7};
    view.restore_position(selected);
    SendMessageW(view.handle(), WM_HSCROLL, SB_RIGHT, 0);
    const auto viewport = view.position();
    const auto selection = view.selected_text();
    const auto horizontal = GetScrollPos(view.handle(), SB_HORZ);
    require(viewport.top_block > 0 && !selection.empty() && horizontal > 0, "start with a distant viewport, selection and horizontal offset");
    const auto released = [&] { return budget.can_reserve(host.get(), 4); };
    require(pump_until(5s, [&] { return !released(); }), "load the visible poster");

    view.set_window_active(false);
    require(!pump_until(100ms, released), "keep a shortly inactive reader live");
    view.set_window_active(true);
    require(!pump_until(delay + 70ms, released), "cancel the deadline when the window returns");

    view.set_window_active(false);
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> covering(CreateWindowExW(WS_EX_NOACTIVATE,
        L"STATIC", L"", WS_POPUP, 0, 0, 800, 580, nullptr, nullptr, instance, nullptr), DestroyWindow);
    require(covering && SetWindowPos(covering.get(), HWND_TOPMOST, 0, 0, 800, 580, SWP_NOACTIVATE | SWP_SHOWWINDOW),
        "cover the reader with an unrelated window on the isolated desktop");
    require(pump_until(3s, released), "release the decoded bitmap after the idle deadline");
    RECT client{};
    require(GetClientRect(view.handle(), &client), "read the viewport dimensions");
    MemoryCanvas snapshot(client.right, client.bottom);
    require(snapshot.printed_pixels(view.handle(), 0xf01234) > 1'000, "the sleeping frame retains actual image pixels");
    require(snapshot.printed_pixels(view.handle(), 0x604a1f) > 25, "the sleeping frame retains the current search highlight");
    const auto same_position = [&] {
        const auto current = view.position();
        return current.top_block == viewport.top_block && current.top_text_offset == viewport.top_text_offset &&
            std::abs(current.top_offset - viewport.top_offset) <= 0.5F && current.anchor == viewport.anchor && current.caret == viewport.caret;
    };
    require(same_position() && GetScrollPos(view.handle(), SB_HORZ) == horizontal, "keep the original positions while dormant");
    require(!pump_until(120ms, [&] { return !released(); }), "painting a dormant reader must not reload the bitmap");

    ShowWindow(covering.get(), SW_HIDE);
    auto decoding_blocked = budget.acquire_source(host.get(), {});
    require(decoding_blocked.has_value(), "hold the image source slot across the wake frame");
    view.set_window_active(true);
    UpdateWindow(view.handle());
    require(released() && snapshot.printed_pixels(view.handle(), 0xf01234) > 1'000,
        "keep the poster visible while the replacement image is still decoding");
    decoding_blocked.reset();
    require(pump_until(5s, [&] { return !released(); }), "reload after returning to the live preview");
    require(same_position() && GetScrollPos(view.handle(), SB_HORZ) == horizontal && view.selected_text() == selection,
        "restore vertical and horizontal position, selection and disclosure");
    require(snapshot.printed_pixels(view.handle(), 0xf01234) == 0, "the retired snapshot no longer prints after a successful live paint");

    view.set_window_active(false);
    require(pump_until(3s, released), "capture a second inactive frame");
    view.set_formatting(16, 780, false);
    require(snapshot.printed_pixels(view.handle(), 0x1e2024) == 0, "a theme update discards the old dark frame");
    view.set_window_active(true);
    require(pump_until(5s, [&] { return !released(); }) && same_position(), "redraw the current theme at the same position");

    view.set_window_active(false);
    require(pump_until(3s, released), "sleep again after refreshing the theme");
    auto delayed = budget.acquire_source(host.get(), {});
    require(delayed.has_value(), "delay image loading past the snapshot deadline");
    view.set_window_active(true);
    UpdateWindow(view.handle());
    require(snapshot.printed_pixels(view.handle(), 0xf01234) > 1'000, "use the previous frame before the deadline");
    pump_until(1'250ms, [] { return false; });
    require(released() && snapshot.printed_pixels(view.handle(), 0xf01234) == 0,
        "a stalled image cannot keep the snapshot on screen indefinitely");
    delayed.reset();
    require(pump_until(5s, [&] { return !released(); }), "finish decoding after the deadline");

    view.set_window_active(false);
    require(pump_until(3s, released), "sleep with the original scroll position visible");
    SendMessageW(view.handle(), WM_VSCROLL, SB_LINEDOWN, 0);
    require(!same_position() && snapshot.printed_pixels(view.handle(), 0xf01234) == 0,
        "navigation wakes the reader and immediately invalidates the old frame");
    view.set_window_active(true);
    view.restore_position(viewport);
    require(pump_until(5s, [&] { return !released(); }) && same_position(), "restore the fixture after the scroll interaction");

    view.set_window_active(false);
    ShowWindow(host.get(), SW_HIDE);
    view.refresh_visibility();
    require(released() && !pump_until(delay + 100ms, [&] { return !released(); }), "reclaim a hidden reader and suspend its image requests");
    require(MoveWindow(view.handle(), 0, 0, 670, 460, FALSE), "resize the hidden reader");
    ShowWindow(host.get(), SW_SHOWNOACTIVATE);
    view.set_window_active(true);
    require(pump_until(5s, [&] { return !released(); }) && same_position() && view.selected_text() == selection,
        "reflow and restore the previously hidden viewport");
    std::cout << "Idle reader snapshot, release and position restoration passed.\n";
}

void check_reader_responsive_svg() {
    constexpr auto mode = document::MarkdownMode::full;
    constexpr std::string_view source = "data:image/svg+xml,%3Csvg%20width='400'%20height='200'%20viewBox='0%200%20400%20200'%3E"
        "%3Cstyle%3E@media(min-width:180px)%7Brect%7Bfill:%230984ef%7D%7D%3C/style%3E"
        "%3Crect%20width='400'%20height='200'%20fill='%23f01234'/%3E%3C/svg%3E";
    const auto image = [&](int width) {
        return "<img src=\"" + std::string(source) + "\" width='" + std::to_string(width) + "' alt='Responsive'>";
    };
    auto model = document::parse_markdown(image(270) + "\n\n<table><tr><td>" + image(100) +
        "</td><td>Other column</td></tr></table>", mode);
    require(model.has_value(), "parse both instances in the same document");
    const auto instance = GetModuleHandleW(nullptr);
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> host(CreateWindowExW(WS_EX_NOACTIVATE,
        L"STATIC", L"EasyMarkdown responsive preview test", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr, nullptr, instance, nullptr), DestroyWindow);
    require(static_cast<bool>(host), "create the isolated reader owner");
    reader::ImageCacheBudget budget({.document_count = 2, .process_count = 2});
    const auto path = std::filesystem::temp_directory_path() / L"responsive-preview.md";
    reader::MarkdownReader view(host.get(), instance, 1, std::move(*model), mode, path, budget, 150ms);
    ShowWindow(host.get(), SW_SHOWNOACTIVATE);
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    const auto check_viewport = [&](int width, bool expect_blue) {
        require(MoveWindow(view.handle(), 0, 0, width, 480, FALSE), "resize the reader's logical viewport");
        const auto both_loaded = [&] { return !budget.can_reserve(host.get(), 4); };
        require(pump_until(5s, both_loaded), "resolve two independent bitmaps for the shared SVG");
        view.set_window_active(false);
        require(pump_until(3s, [&] { return !both_loaded(); }), "capture the two images before releasing their bitmaps");
        RECT client{};
        require(GetClientRect(view.handle(), &client), "read the client bounds");
        MemoryCanvas snapshot(client.right, client.bottom);
        require(snapshot.printed_pixels(view.handle(), 0xf01234) > 500, "the narrow table image uses its own viewport");
        const auto blue = snapshot.printed_pixels(view.handle(), 0x0984ef);
        require(expect_blue ? blue > 800 : blue == 0, "the body image updates when available width crosses the media threshold");
        view.set_window_active(true);
    };
    check_viewport(610, true);
    // Use the same logical size on either monitor scaling used by the isolated suite.
    check_viewport(MulDiv(190, static_cast<int>(GetDpiForWindow(view.handle())), 96), false);
    check_viewport(610, true);

    require(pump_until(5s, [&] { return !budget.can_reserve(host.get(), 4); }), "reload both sizes before holding a resize");
    auto pending = budget.acquire_source(host.get(), {});
    require(pending.has_value(), "hold the resized SVG request to inspect the prior drawings");
    const auto narrow = MulDiv(190, static_cast<int>(GetDpiForWindow(view.handle())), 96);
    require(MoveWindow(view.handle(), 0, 0, narrow, 480, FALSE), "narrow the reader while both occurrences are visible");
    UpdateWindow(view.handle());
    view.set_window_active(false);
    RECT client{};
    require(GetClientRect(view.handle(), &client), "read the narrow client's bounds");
    MemoryCanvas snapshot(client.right, client.bottom);
    require(pump_until(2s, [&] {
        return snapshot.printed_pixels(view.handle(), 0x0984ef) > 500 && snapshot.printed_pixels(view.handle(), 0xf01234) > 80;
    }), "each SVG occurrence keeps its own prior drawing while the new sizes are pending");
    std::cout << "Responsive SVG instances and live resize passed.\n";
}

void check_reader_long_image() {
    constexpr auto mode = document::MarkdownMode::full;
    auto model = document::parse_markdown(
        "![Long](data:image/svg+xml,%3Csvg%20width='120'%20height='1800'%3E"
        "%3Crect%20width='120'%20height='1800'%20fill='%23f01234'/%3E%3C/svg%3E)\n\n"
        "## After the image\n", mode);
    require(model.has_value(), "parse the long image and the following heading");
    const auto instance = GetModuleHandleW(nullptr);
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> host(CreateWindowExW(WS_EX_NOACTIVATE,
        L"STATIC", L"EasyMarkdown long image", WS_OVERLAPPEDWINDOW, 0, 0, 650, 550, nullptr, nullptr, instance, nullptr), DestroyWindow);
    require(static_cast<bool>(host), "create the isolated reader owner");
    reader::ImageCacheBudget budget({.document_count = 1, .process_count = 1});
    const auto path = std::filesystem::temp_directory_path() / L"long-preview.md";
    reader::MarkdownReader view(host.get(), instance, 1, std::move(*model), mode, path, budget);
    require(view.handle() && MoveWindow(view.handle(), 0, 0, 580, 420, FALSE), "size the reader");
    ShowWindow(host.get(), SW_SHOWNOACTIVATE);
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    SCROLLINFO range{sizeof(range), SIF_RANGE | SIF_PAGE};
    require(pump_until(3s, [&] { return !budget.can_reserve(host.get(), 4) && GetScrollInfo(view.handle(), SB_VERT, &range) && range.nMax > 1'800; }),
        "load the bounded bitmap and lay out the logical source height");
    SendMessageW(view.handle(), WM_VSCROLL, SB_BOTTOM, 0);
    require(GetScrollPos(view.handle(), SB_VERT) >= range.nMax - static_cast<int>(range.nPage), "scroll past the image to its following paragraph");
    std::cout << "Long image keeps its source size and can be scrolled through.\n";
}

void check_reader_keeps_the_previous_svg_during_resize() {
    constexpr auto mode = document::MarkdownMode::full;
    auto model = document::parse_markdown(
        "![Responsive](data:image/svg+xml,%3Csvg%20width='400'%20height='200'%20viewBox='0%200%20400%20200'%3E"
        "%3Cstyle%3E@media(min-width:200px)%7Brect%7Bfill:%230984ef%7D%7D%3C/style%3E"
        "%3Crect%20width='400'%20height='200'%20fill='%23f01234'/%3E%3C/svg%3E)", mode);
    require(model.has_value(), "parse a responsive image with two distinct viewport colors");
    const auto instance = GetModuleHandleW(nullptr);
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> host(CreateWindowExW(WS_EX_NOACTIVATE,
        L"STATIC", L"EasyMarkdown resized image", WS_OVERLAPPEDWINDOW, 0, 0, 700, 550, nullptr, nullptr, instance, nullptr), DestroyWindow);
    require(static_cast<bool>(host), "create the isolated reader owner");
    constexpr std::size_t image_budget = 2 * 1024 * 1024;
    reader::ImageCacheBudget budget({.document_count = 2, .process_count = 2, .document_bytes = image_budget});
    const auto path = std::filesystem::temp_directory_path() / L"resize-preview.md";
    unsigned completions = 0;
    reader::MarkdownReader view(host.get(), instance, 1, std::move(*model), mode, path, budget, 150ms);
    require(SetWindowSubclass(view.handle(), &count_completed_images, 1, reinterpret_cast<DWORD_PTR>(&completions)) != FALSE,
        "observe image completions on the isolated reader");
    const auto resize = [&](int width) {
        const auto dpi = static_cast<int>(GetDpiForWindow(view.handle()));
        require(MoveWindow(view.handle(), 0, 0, MulDiv(width, dpi, 96), MulDiv(400, dpi, 96), FALSE), "resize the preview in logical pixels");
        UpdateWindow(view.handle());
    };
    ShowWindow(host.get(), SW_SHOWNOACTIVATE);
    ShowWindow(view.handle(), SW_SHOWNOACTIVATE);
    resize(530);
    require(pump_until(3s, [&] {
        SCROLLINFO range{sizeof(range), SIF_RANGE};
        return !budget.can_reserve(host.get(), image_budget) && GetScrollInfo(view.handle(), SB_VERT, &range) && range.nMax > 200;
    }), "load the wide bitmap before resizing");

    auto first_resize = budget.acquire_source(host.get(), {});
    require(first_resize.has_value(), "control when the first replacement can finish");
    const auto before_first_resize = completions;
    resize(185);
    first_resize.reset();
    require(pump_until(3s, [&] { return completions > before_first_resize; }, image_completion_message),
        "deliver the first replacement without dispatching its paint");
    auto next_resize = budget.acquire_source(host.get(), {});
    require(next_resize.has_value(), "block the next replacement before it can decode");
    resize(155);
    RECT rapidly_resized{};
    require(GetClientRect(view.handle(), &rapidly_resized), "read the rapidly resized client bounds");
    MemoryCanvas rapid_snapshot(rapidly_resized.right, rapidly_resized.bottom);
    view.set_window_active(false);
    require(pump_until(2s, [&] { return rapid_snapshot.printed_pixels(view.handle(), 0x0984ef) > 500; }),
        "keep the last painted bitmap across two resizes even when an intermediate bitmap arrived");
    next_resize.reset();
    view.set_window_active(true);
    resize(530);
    require(pump_until(3s, [&] { return !budget.can_reserve(host.get(), image_budget); }),
        "reload the wide bitmap for a single subsequent resize");

    auto blocked = budget.acquire_source(host.get(), {});
    require(blocked.has_value(), "hold replacement SVG decoding until the new viewport is painted");
    resize(185);
    RECT bounds{};
    require(GetClientRect(view.handle(), &bounds), "read the resized client bounds");
    MemoryCanvas snapshot(bounds.right, bounds.bottom);
    view.set_window_active(false);
    require(pump_until(2s, [&] { return snapshot.printed_pixels(view.handle(), 0x0984ef) > 500; }),
        "paint the previous bitmap while the replacement is unavailable");
    blocked.reset();
    view.set_window_active(true);
    UpdateWindow(view.handle());
    require(pump_until(3s, [&] { return !budget.can_reserve(host.get(), image_budget); }), "decode the newly narrow bitmap");
    view.set_window_active(false);
    require(pump_until(2s, [&] { return snapshot.printed_pixels(view.handle(), 0xf01234) > 500; }),
        "paint the new render once the new viewport is decoded");

    const auto occupied = budget.reserve(host.get(), 4);
    require(occupied.has_value(), "leave room for only one bitmap while checking the next replacement");
    view.set_window_active(true);
    UpdateWindow(view.handle());
    require(pump_until(3s, [&] { return !budget.can_reserve(host.get(), 1); }), "load the narrow bitmap under the tighter count budget");
    const auto before_resize = completions;
    resize(530);
    require(GetClientRect(view.handle(), &bounds), "read the wider client bounds");
    MemoryCanvas wide(bounds.right, bounds.bottom);
    require(pump_until(3s, [&] { return completions >= before_resize + 2; }), "deliver the budget-limited result and complete its retry");
    view.set_window_active(false);
    require(pump_until(2s, [&] { return wide.printed_pixels(view.handle(), 0x0984ef) > 500; }),
        "release the previous lease so the replacement can retry at the image-count limit");
    std::cout << "Responsive SVG keeps its previous bitmap during decode and retries at the cache limit.\n";
}
