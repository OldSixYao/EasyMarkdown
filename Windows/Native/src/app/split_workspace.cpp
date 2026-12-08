#include "app/main_window.h"
#include "platform/dialogs.h"
#include "platform/localization.h"
#include "platform/window_theme.h"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>

namespace easymarkdown::app {
namespace {

constexpr UINT split_delay_ms = 150;
constexpr int outline_minimum = 120;
constexpr int outline_maximum = 480;
constexpr int pane_minimum = 180;
constexpr int split_divider_width = 5;
constexpr int divider_guide_width = 2;
constexpr int preview_notice_height = 30;
constexpr wchar_t divider_guide_class[] = L"EasyMarkdown.DividerGuide";

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

int clamp_pane(int preferred, int available, int minimum) noexcept {
    const auto safe_minimum = std::min(minimum, available / 2);
    return std::clamp(preferred, safe_minimum, available - safe_minimum);
}

int clamp_outline(int pixels, int client_width, UINT dpi, bool split) noexcept {
    const int content_minimum = (split ? 2 : 1) * (scale(pane_minimum, dpi) + scale(split_divider_width, dpi));
    const auto maximum = std::max(0, std::min(scale(outline_maximum, dpi), client_width - content_minimum));
    return std::clamp(pixels, std::min(scale(outline_minimum, dpi), maximum), maximum);
}

struct PanePlacement {
    HWND pane;
    int x, y, width, height;
};

void place_panes(std::span<const PanePlacement> panes) noexcept {
    constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER;
    HDWP batch = BeginDeferWindowPos(static_cast<int>(panes.size()));
    for (const auto& pane : panes) {
        if (!batch) break;
        batch = DeferWindowPos(batch, pane.pane, nullptr, pane.x, pane.y, pane.width, pane.height, flags);
    }
    if (batch && EndDeferWindowPos(batch)) return;
    for (const auto& pane : panes) {
        SetWindowPos(pane.pane, nullptr, pane.x, pane.y, pane.width, pane.height, flags);
    }
}

HWND create_divider_guide(HWND owner, HINSTANCE instance) noexcept {
    WNDCLASSW guide_class{};
    guide_class.lpfnWndProc = DefWindowProcW;
    guide_class.hInstance = instance;
    guide_class.hbrBackground = GetSysColorBrush(COLOR_HIGHLIGHT);
    guide_class.lpszClassName = divider_guide_class;
    if (!RegisterClassW(&guide_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;

    // The compositor moves this strip without repainting the underlying document windows.
    const auto guide = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        divider_guide_class, nullptr, WS_POPUP, 0, 0, 0, 0, owner, nullptr, instance, nullptr);
    if (!guide || SetLayeredWindowAttributes(guide, 0, 255, LWA_ALPHA)) return guide;
    DestroyWindow(guide);
    return nullptr;
}

} // namespace

bool MainWindow::split_active() const noexcept {
    return session_ && session_->mode == ViewMode::split;
}

HWND MainWindow::split_preview_view() const noexcept {
    return reader_ ? reader_->handle() : source_preview_ ? source_preview_->handle() : nullptr;
}

std::unique_ptr<editor::ScintillaEditor> MainWindow::make_source_preview(std::string_view source,
    std::optional<document::LineEnding> ending, const std::filesystem::path& path) {
    auto preview = std::make_unique<editor::ScintillaEditor>(window_, instance_, source_preview_id, source, ending);
    if (!preview->handle()) {
        return {};
    }
    configure_editor(*preview);
    preview->set_line_numbers(false);
    preview->set_source_language(document::language_for_path(path));
    preview->disable_undo();
    return preview;
}

ViewMode MainWindow::split_presentation() const noexcept {
    // The preview alongside the editor shows the final formatting and images.
    return ViewMode::full;
}

void MainWindow::toggle_split() {
    if (!session_) {
        return;
    }
    if (split_active()) {
        switch_view(ViewMode::edit);
    } else {
        switch_view(ViewMode::split);
    }
}

void MainWindow::start_split() {
    const auto position = capture_position();
    if (editor_) {
        if (!is_editable(session_->mode)) {
            session_->view_before_edit = session_->mode;
        }
        if (session_->markdown) {
            reader_ = new_reader(editor_->text(document::full_preview_probe_bytes), split_presentation(), session_->path);
        }
        if (!reader_) {
            source_preview_ = make_source_preview(editor_->text(), session_->format.line_ending, session_->path);
        }
        if (!split_preview_view()) {
            platform::show_error(window_, platform::tr(L"打开失败"), platform::tr(L"无法载入文档。"));
            return;
        }
    } else {
        session_->view_before_edit = session_->mode;
        auto view = new_editor(session_->source, session_->format.line_ending);
        if (!view) {
            platform::show_error(window_, platform::tr(L"打开失败"), platform::tr(L"无法载入原文。"));
            return;
        }
        if (session_->modified) {
            view->mark_unsaved();
        }
        view->set_source_language(document::language_for_path(session_->path));
        if (reader_->mode() != document::MarkdownMode::full) {
            if (reader_->model().fits_full && !reader_->model().has_raw_html) {
                reader_->switch_presentation(document::MarkdownMode::full);
            } else {
                auto full = new_reader(session_->source, ViewMode::full, session_->path);
                if (!full) {
                    source_preview_ = make_source_preview(session_->source, session_->format.line_ending, session_->path);
                    if (!source_preview_) {
                        platform::show_error(window_, platform::tr(L"打开失败"), platform::tr(L"无法载入文档。"));
                        return;
                    }
                }
                reader_ = std::move(full);
            }
        }
        editor_ = std::move(view);
        std::string{}.swap(session_->source);
    }
    editor_->set_read_only(false);
    session_->mode = ViewMode::split;
    refresh_workspace(position);
}

void MainWindow::stop_split_refresh() noexcept {
    KillTimer(window_, preview_timer);
    split_preview_pending_ = false;
    split_editor_anchor_.reset();
    split_preview_anchor_.reset();
    source_preview_stale_ = false;
}

void MainWindow::schedule_split_refresh() noexcept {
    if (!split_active()) {
        return;
    }
    if (source_preview_ && !source_preview_stale_ && !session_->markdown) {
        return;
    }
    split_preview_pending_ = true;
    SetTimer(window_, preview_timer, split_delay_ms, nullptr);
}

void MainWindow::refresh_split_preview() {
    KillTimer(window_, preview_timer);
    if (!split_active() || !editor_ || !split_preview_pending_) {
        return;
    }
    split_preview_pending_ = false;
    const auto preview = split_preview_view();
    const auto position = split_sync_ || !preview ? capture_editor_position() : capture_reader_position();
    auto next = session_->markdown
        ? new_reader(editor_->text(document::full_preview_probe_bytes), split_presentation(), session_->path) : nullptr;
    if (!next && source_preview_ && !source_preview_stale_) {
        return;
    }
    auto next_source = next ? nullptr : make_source_preview(editor_->text(), session_->format.line_ending, session_->path);
    if (!next && !next_source) return;
    const bool had_reader_focus = preview && preview == GetFocus();
    const bool keep_reader_selection = !split_sync_ && preview;
    reader_ = std::move(next);
    source_preview_ = std::move(next_source);
    source_preview_stale_ = false;
    split_preview_anchor_.reset();
    split_editor_anchor_.reset();
    rebuild_outline();
    configure_dividers();
    layout();
    if (reader_) {
        ShowWindow(reader_->handle(), SW_SHOWNA);
        const auto& model = reader_->model();
        const auto top = model.display_position(static_cast<std::size_t>(position.top));
        if (keep_reader_selection) {
            reader_->restore_position({model.display_position(static_cast<std::size_t>(position.anchor)),
                model.display_position(static_cast<std::size_t>(position.caret)), top.block,
                position.rendered_top_offset, top.offset});
        } else {
            reader_->scroll_to(top);
        }
    }
    if (source_preview_) {
        ShowWindow(source_preview_->handle(), SW_SHOWNA);
        source_preview_->restore_position({position.anchor, position.caret, source_preview_->visible_line_at(position.top),
            position.horizontal_offset});
    }
    if (had_reader_focus) {
        SetFocus(split_preview_view() ? split_preview_view() : editor_->handle());
    }
    sync_outline();
    update_menu();
}

void MainWindow::toggle_split_synchronization() {
    if (!split_active()) {
        return;
    }
    split_sync_ = !split_sync_;
    split_editor_anchor_.reset();
    split_preview_anchor_.reset();
    if (split_sync_) {
        sync_split_from_editor();
    }
    update_menu();
}

void MainWindow::sync_split_from_editor() {
    if (!split_active() || !split_sync_ || !split_preview_view() || !editor_) {
        return;
    }
    const auto offset = editor_->first_visible_offset();
    if (split_editor_anchor_ == offset) {
        split_editor_anchor_.reset();
        return;
    }
    split_editor_anchor_.reset();
    if (reader_ && !split_preview_pending_) {
        reader_->scroll_to(reader_->model().display_position(static_cast<std::size_t>(offset)));
    } else if (source_preview_) {
        const auto before = source_preview_->first_visible_offset();
        source_preview_->scroll_to_offset(offset);
        const auto after = source_preview_->first_visible_offset();
        if (before != after) {
            split_preview_anchor_ = after;
        }
    }
}

void MainWindow::sync_split_from_source_preview() {
    if (!split_active() || !split_sync_ || !source_preview_ || !editor_) {
        return;
    }
    const auto offset = source_preview_->first_visible_offset();
    if (split_preview_anchor_ == offset) {
        split_preview_anchor_.reset();
        return;
    }
    split_preview_anchor_.reset();
    scroll_editor_to(offset);
}

void MainWindow::mirror_split_edit(const NMHDR& notice) noexcept {
    if (source_preview_ && !source_preview_stale_ && !source_preview_->mirror_change(notice)) {
        source_preview_stale_ = true;
        schedule_split_refresh();
    }
}

void MainWindow::sync_split_from_reader() {
    if (!split_active() || !split_sync_ || split_preview_pending_ || !reader_ || !editor_) {
        return;
    }
    scroll_editor_to(capture_reader_position().top);
}

void MainWindow::scroll_editor_to(std::intptr_t offset) noexcept {
    const auto before = editor_->first_visible_offset();
    editor_->scroll_to_offset(offset);
    const auto after = editor_->first_visible_offset();
    if (before != after) {
        split_editor_anchor_ = after;
    }
}

void MainWindow::configure_dividers() noexcept {
    if (outline_available() && !outline_divider_) {
        outline_divider_ = add_control(L"STATIC", L"", SS_NOTIFY, outline_divider_id);
        if (outline_divider_) {
            SetWindowSubclass(outline_divider_, divider_proc, outline_divider_id, reinterpret_cast<DWORD_PTR>(this));
        }
    }
    if (split_active() && split_preview_view() && !split_divider_) {
        split_divider_ = add_control(L"STATIC", L"", SS_NOTIFY, split_divider_id);
        if (split_divider_) {
            SetWindowSubclass(split_divider_, divider_proc, split_divider_id, reinterpret_cast<DWORD_PTR>(this));
        }
    }
    const bool show_outline = outline_visible();
    const bool show_split = split_active() && split_preview_view();
    if (divider_drag_.divider && !(divider_drag_.divider == outline_divider_ ? show_outline : show_split)) {
        cancel_divider_drag();
    }
    if (outline_divider_) ShowWindow(outline_divider_, show_outline ? SW_SHOWNA : SW_HIDE);
    if (outline_label_) ShowWindow(outline_label_, show_outline ? SW_SHOWNA : SW_HIDE);
    if (split_divider_) ShowWindow(split_divider_, show_split ? SW_SHOWNA : SW_HIDE);
}

void MainWindow::sync_preview_notice() noexcept {
    const bool truncated = reader_ && reader_->model().truncated;
    if (truncated && !preview_notice_) {
        preview_notice_ = add_control(L"STATIC", platform::tr(L"预览最多显示前 50 万个字符"),
            SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, preview_notice_id);
        if (preview_notice_ && font_) {
            SendMessageW(preview_notice_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        }
    }
    if (preview_notice_) {
        ShowWindow(preview_notice_, truncated ? SW_SHOWNA : SW_HIDE);
    }
}

void MainWindow::layout_panes(RECT client, int top, UINT dpi) noexcept {
    std::array<PanePlacement, 7> panes{};
    std::size_t count = 0;
    const auto place = [&](HWND pane, int x, int y, int width, int height) {
        if (pane) panes[count++] = {pane, x, y, width, height};
    };
    const int height = std::max<LONG>(0, client.bottom - top);
    const int divider = scale(split_divider_width, dpi);
    const auto right_pane = split_active() ? split_preview_view() : nullptr;
    int left = client.left;
    if (outline_visible()) {
        const int width = clamp_outline(scale(outline_width_, dpi), client.right, dpi, right_pane != nullptr);
        const int header = std::min(height, scale(39, dpi));
        const int inset = scale(19, dpi);
        sidebar_bounds_ = {left, top, left + width, client.bottom};
        place(outline_label_, left + inset, top + scale(3, dpi), std::max(0, width - inset - scale(6, dpi)), header);
        place(outline_, left, top + header, width, height - header);
        left += width;
        place(outline_divider_, left, top, divider, height);
        left += divider;
    }
    if (right_pane) {
        const int available = std::max(0, static_cast<int>(client.right) - left - divider);
        const int editor_width = clamp_pane(static_cast<int>(std::lround(static_cast<float>(available) * split_fraction_)),
            available, scale(pane_minimum, dpi));
        place(editor_->handle(), left, top, editor_width, height);
        left += editor_width;
        place(split_divider_, left, top, divider, height);
        left += divider;
    }
    if (preview_notice_ && reader_ && reader_->model().truncated) {
        const int inset = scale(12, dpi);
        const int notice = std::min(height, scale(preview_notice_height, dpi));
        place(preview_notice_, left + inset, top, std::max<LONG>(0, client.right - left - 2 * inset), notice);
        top += notice;
    }
    place(right_pane ? right_pane : document_view(), left, top, std::max<LONG>(0, client.right - left),
        std::max<LONG>(0, client.bottom - top));
    place_panes(std::span(panes).first(count));
}

void MainWindow::update_divider_drag(int x, bool commit) noexcept {
    const auto drag = divider_drag_;
    const UINT dpi = GetDpiForWindow(window_);
    RECT client{};
    GetClientRect(window_, &client);
    RECT divider{};
    if (!GetWindowRect(drag.divider, &divider)) {
        cancel_divider_drag();
        return;
    }
    const int divider_width = scale(split_divider_width, dpi);
    const bool resizing_outline = drag.divider == outline_divider_;
    const bool split = split_active() && split_preview_view();
    const int left = !resizing_outline && outline_visible()
        ? clamp_outline(scale(outline_width_, dpi), client.right, dpi, split) + divider_width : 0;
    const int available = std::max(1, static_cast<int>(client.right) - left - divider_width);
    const int position = resizing_outline ? clamp_outline(x, client.right, dpi, split)
        : left + clamp_pane(x - left, available, scale(pane_minimum, dpi));
    POINT edge{position, 0};
    ClientToScreen(window_, &edge);
    if (!commit) {
        if (drag.guide) {
            const int width = scale(divider_guide_width, dpi);
            SetWindowPos(drag.guide, nullptr, edge.x + (divider_width - width) / 2, divider.top, width,
                divider.bottom - divider.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
        }
        return;
    }

    cancel_divider_drag();
    if (edge.x == divider.left) return;
    if (resizing_outline) {
        outline_width_ = MulDiv(position, USER_DEFAULT_SCREEN_DPI, static_cast<int>(dpi));
    } else {
        split_fraction_ = static_cast<float>(position - left) / static_cast<float>(available);
    }
    layout();
}

bool MainWindow::cancel_divider_drag() noexcept {
    const auto drag = std::exchange(divider_drag_, {});
    if (!drag.divider) return false;
    if (GetCapture() == drag.divider) ReleaseCapture();
    if (drag.guide) DestroyWindow(drag.guide);
    return true;
}

LRESULT CALLBACK MainWindow::divider_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
    UINT_PTR subclass, DWORD_PTR data) noexcept {
    auto& window = *reinterpret_cast<MainWindow*>(data);
    switch (message) {
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT paint{};
        const auto dc = message == WM_PAINT ? BeginPaint(hwnd, &paint) : reinterpret_cast<HDC>(wparam);
        RECT area{};
        GetClientRect(hwnd, &area);
        const auto colors = platform::workspace_colors(hwnd);
        const LONG line = hwnd == window.outline_divider_ ? area.left : (area.left + area.right) / 2;
        platform::fill_theme_rect(dc, area, colors.paper);
        platform::fill_theme_rect(dc, {line, area.top, line + 1, area.bottom}, colors.border);
        if (message == WM_PAINT) EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        return TRUE;
    case WM_LBUTTONDOWN:
        SetCapture(hwnd);
        if (GetCapture() == hwnd && !window.divider_drag_.divider) {
            window.divider_drag_ = {hwnd, create_divider_guide(window.window_, window.instance_), GET_X_LPARAM(lparam)};
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
        if (window.divider_drag_.divider == hwnd && GetCapture() == hwnd) {
            POINT point{GET_X_LPARAM(lparam) - window.divider_drag_.grab_offset, 0};
            MapWindowPoints(hwnd, window.window_, &point, 1);
            window.update_divider_drag(point.x, message == WM_LBUTTONUP);
        }
        return 0;
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
    case WM_NCDESTROY:
        if (window.divider_drag_.divider == hwnd) window.cancel_divider_drag();
        if (message == WM_NCDESTROY) RemoveWindowSubclass(hwnd, divider_proc, subclass);
        break;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

} // namespace easymarkdown::app
