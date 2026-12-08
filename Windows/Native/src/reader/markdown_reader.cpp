#include "reader/markdown_reader_impl.h"
#include "reader/local_image_queue.h"
#include "platform/localization.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace easymarkdown::reader {
namespace {

constexpr UINT_PTR drag_timer = 1;
constexpr UINT_PTR feedback_timer = 2;
constexpr float search_margin = 26.0F;
constexpr float scroll_line = 27.0F;

} // namespace

MarkdownReader::MarkdownReader(HWND parent, HINSTANCE instance, UINT_PTR id, document::MarkdownDocument model,
    document::MarkdownMode mode, std::filesystem::path source_path, ImageCacheBudget& image_cache, std::chrono::milliseconds idle_delay)
    : impl_(std::make_unique<Impl>(parent, instance, id, std::move(model), mode, std::move(source_path), image_cache, idle_delay)) {}

MarkdownReader::~MarkdownReader() = default;
HWND MarkdownReader::handle() const noexcept { return impl_->window; }
const document::MarkdownDocument& MarkdownReader::model() const noexcept { return impl_->model; }
document::MarkdownMode MarkdownReader::mode() const noexcept { return impl_->mode; }
ViewPosition MarkdownReader::position() const noexcept { return impl_->position(); }
std::wstring MarkdownReader::selected_text() const { return impl_->selected_text(); }
void MarkdownReader::copy_selection() { impl_->copy_selection(); }
void MarkdownReader::select_all() { impl_->select_all(); }
void MarkdownReader::restore_position(ViewPosition position) { impl_->restore_position(position); }
void MarkdownReader::jump_to_block(std::size_t block) { impl_->jump_to_block(block); }
void MarkdownReader::jump_to_fragment(std::wstring_view fragment) { impl_->jump_to_fragment(fragment); }
std::optional<DocumentLink> MarkdownReader::take_document_link() { return impl_->take_document_link(); }
void MarkdownReader::scroll_to(document::TextPosition top) { impl_->scroll_to(top); }
void MarkdownReader::show_matches(std::vector<document::TextRange> matches, std::size_t current) {
    impl_->show_matches(std::move(matches), current);
}
void MarkdownReader::select_match(std::size_t current) { impl_->select_match(current); }
bool MarkdownReader::tab_action(bool backwards) { return impl_->traverse_actions(backwards); }
std::size_t MarkdownReader::active_block() const noexcept { return impl_->active_block(); }
void MarkdownReader::refresh_appearance() noexcept { impl_->refresh_appearance(); }
void MarkdownReader::switch_presentation(document::MarkdownMode mode) { impl_->switch_presentation(mode); }
void MarkdownReader::set_document_path(std::filesystem::path source_path) { impl_->set_document_path(std::move(source_path)); }
void MarkdownReader::set_formatting(float font_size, float width, bool dark, const std::wstring& font_family) {
    impl_->set_formatting(font_size, width, dark, font_family);
}
void MarkdownReader::set_remote_images_allowed(bool allowed) { impl_->set_remote_images_allowed(allowed); }
void MarkdownReader::set_images_suspended(bool suspended) noexcept { impl_->set_images_suspended(suspended); }
void MarkdownReader::set_window_active(bool active) { impl_->set_window_active(active); }
void MarkdownReader::refresh_visibility() noexcept { impl_->refresh_visibility(); }

MarkdownReader::Impl::Impl(HWND parent, HINSTANCE instance, UINT_PTR id, document::MarkdownDocument document,
    document::MarkdownMode presentation, std::filesystem::path source_path, ImageCacheBudget& image_cache,
    std::chrono::milliseconds idle_delay)
    : model(prepare_disclosures(std::move(document))), mode(presentation), parent_(parent), layout_(model), source_path_(std::move(source_path)),
      image_cache_(image_cache), document_window_(GetAncestor(parent, GA_ROOTOWNER)),
      idle_delay_(std::clamp(idle_delay, std::chrono::milliseconds{USER_TIMER_MINIMUM}, std::chrono::milliseconds{USER_TIMER_MAXIMUM})) {
    if (!document_window_) document_window_ = parent;
    if (!layout_.ready() || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) {
        return;
    }
    layout_.set_full(is_full());
    layout_.set_image_feedback(true);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_DBLCLKS;
    window_class.lpfnWndProc = &procedure;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    window_class.lpszClassName = class_name;
    if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return;
    }
    const auto child = CreateWindowExW(0, class_name, platform::tr(L"阅读正文"), WS_CHILD | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | WS_CLIPSIBLINGS,
        0, 0, 0, 0, parent, reinterpret_cast<HMENU>(id), instance, this);
    if (child) {
        refresh_appearance();
        try {
            initialize_automation();
        } catch (...) {
            DestroyWindow(child);
            throw;
        }
    }
}

MarkdownReader::Impl::~Impl() {
    cancel_preview_sleep();
    original_request_.cancel();
    release_hidden_images();
    decode_queue_.reset();
    automation_.reset();
    if (window) {
        DestroyWindow(window);
    }
}

LRESULT CALLBACK MarkdownReader::Impl::procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Impl*>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams);
        self->window = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    try {
        if (message != WM_NCDESTROY) {
            return self->handle_message(message, wparam, lparam);
        }
        self->automation_.reset();
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->window = nullptr;
        return DefWindowProcW(hwnd, message, wparam, lparam);
    } catch (...) {
        if (message == WM_CREATE) {
            return -1;
        }
        if (message == WM_NCCREATE) {
            return FALSE;
        }
        return 0;
    }
}

LRESULT MarkdownReader::Impl::handle_message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE:
        ShowScrollBar(window, SB_HORZ, FALSE);
        resize();
        return 0;
    case WM_SIZE:
        if (!awaiting_parent_dpi_) resize();
        return 0;
    case WM_DPICHANGED_BEFOREPARENT:
        // The parent still has to settle our pixel dimensions at the new DPI.
        awaiting_parent_dpi_ = true;
        return 0;
    case WM_DPICHANGED_AFTERPARENT:
        awaiting_parent_dpi_ = false;
        resize();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_PRINTCLIENT:
        if (draw_snapshot(reinterpret_cast<HDC>(wparam))) return 0;
        break;
    case WM_SHOWWINDOW:
        if (wparam) {
            invalidate_image_visibility();
            InvalidateRect(window, nullptr, FALSE);
        } else {
            release_hidden_images();
        }
        break;
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE: refresh_appearance(); return 0;
    case WM_KILLFOCUS:
        focused_action_.reset();
        suppress_space_character_ = false;
        [[fallthrough]];
    case WM_SETFOCUS:
        if (message == WM_SETFOCUS) wake_preview();
        InvalidateRect(window, nullptr, FALSE);
        if (automation_) automation_->focus_changed();
        if (message == WM_SETFOCUS) selection_changed();
        return 0;
    case WM_GETOBJECT:
        if (automation_ && static_cast<LONG>(lparam) == automation_root_object) return automation_->get_object(wparam, lparam);
        break;
    case automation_dispatch_message:
        if (automation_) automation_->dispatch_pending();
        return 0;
    case WM_VSCROLL: interact_with_preview(); scroll_command(LOWORD(wparam)); return 0;
    case WM_HSCROLL: interact_with_preview(); horizontal_scroll_command(LOWORD(wparam)); return 0;
    case WM_MOUSEHWHEEL:
        interact_with_preview();
        static_cast<void>(horizontal_wheel(GET_WHEEL_DELTA_WPARAM(wparam), lparam));
        return 0;
    case WM_MOUSEWHEEL:
        interact_with_preview();
        if ((GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT) != 0 && horizontal_wheel(-GET_WHEEL_DELTA_WPARAM(wparam), lparam)) return 0;
        scroll_wheel(GET_WHEEL_DELTA_WPARAM(wparam));
        return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_IME_STARTCOMPOSITION:
        if (!read_only_composition_) {
            read_only_composition_ = true;
            PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
        }
        return 0;
    case WM_IME_ENDCOMPOSITION:
        read_only_composition_ = false;
        return 0;
    case WM_IME_COMPOSITION:
    case WM_IME_CHAR:
        return 0;
    case WM_KEYDOWN:
        interact_with_preview();
        if (key_down(wparam, (static_cast<ULONG_PTR>(lparam) & (1ULL << 30)) != 0)) {
            return 0;
        }
        break;
    case WM_SYSKEYDOWN:
        if (wparam == VK_SPACE && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0) {
            if ((static_cast<ULONG_PTR>(lparam) & (1ULL << 30)) == 0) {
                PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
            }
            return 0;
        }
        break;
    case WM_SYSCHAR:
        if (GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) >= 0) break;
        if (wparam == VK_SPACE) return 0;
        [[fallthrough]];
    case WM_CHAR:
        if (wparam == VK_SPACE && suppress_space_character_) {
            suppress_space_character_ = false;
            return 0;
        }
        if (wparam == VK_SPACE && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0) {
            if ((static_cast<ULONG_PTR>(lparam) & (1ULL << 30)) == 0) {
                PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
            }
            return 0;
        }
        if (read_only_input(wparam)) {
            if ((lparam & (1LL << 30)) == 0) {
                PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
            }
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
        interact_with_preview();
        pointer_down(to_dip(lparam));
        SetTimer(window, drag_timer, 45, nullptr);
        return 0;
    case WM_MOUSEMOVE: if (!dormant_position_) pointer_move(to_dip(lparam)); return 0;
    case WM_MOUSELEAVE: clear_hover(); return 0;
    case WM_LBUTTONUP: pointer_up(to_dip(lparam)); return 0;
    case WM_LBUTTONDBLCLK: interact_with_preview(); double_click(to_dip(lparam)); return 0;
    case WM_CONTEXTMENU: interact_with_preview(); show_context_menu(lparam); return 0;
    case WM_CAPTURECHANGED:
        KillTimer(window, drag_timer);
        dragging_ = false;
        return 0;
    case WM_COPY: copy_selection(); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && !dormant_position_) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(window, &cursor);
            const auto point = D2D1::Point2F(static_cast<float>(cursor.x) / scale_, static_cast<float>(cursor.y) / scale_);
            const auto hit = hit_test(point);
            const bool actionable = !hit.target.empty() || hit.copy_block != no_current_match || hit.image_button ||
                hit.disclosure != document::no_disclosure;
            SetCursor(LoadCursorW(nullptr, actionable ? IDC_HAND : IDC_IBEAM));
            return TRUE;
        }
        break;
    case WM_TIMER:
        if (wparam == drag_timer) {
            autoscroll();
        } else if (wparam == feedback_timer) {
            KillTimer(window, feedback_timer);
            copied_block_ = no_current_match;
            copied_inline_ = no_current_match;
            InvalidateRect(window, nullptr, FALSE);
        } else if (wparam == selection_timer_) {
            KillTimer(window, selection_timer_);
            selection_notification_pending_ = false;
            PostMessageW(parent_, selection_changed_message, 0, reinterpret_cast<LPARAM>(window));
        } else if (wparam == animation_timer_) {
            animate_images();
        } else if (wparam == preview_sleep_timer_) {
            sleep_preview();
        } else if (wparam == preview_redraw_timer_) {
            KillTimer(window, preview_redraw_timer_);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case image_ready: commit_images(); return 0;
    case image_cache_available: retry_deferred_images(); return 0;
    case original_image_ready: complete_original(wparam); return 0;
    case WM_DESTROY:
        cancel_preview_sleep();
        KillTimer(window, preview_redraw_timer_);
        original_request_.cancel();
        discard_target();
        decode_queue_.reset();
        return 0;
    default: break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void MarkdownReader::Impl::resize() {
    RECT bounds{};
    GetClientRect(window, &bounds);
    const auto old_position = position();
    const auto dpi = GetDpiForWindow(window);
    const auto scale = static_cast<float>(dpi ? dpi : 96) / 96.0F;
    const auto width = static_cast<float>(bounds.right) / scale;
    const auto height = static_cast<float>(bounds.bottom) / scale;
    if (scale != scale_ || width != width_ || height != height_) invalidate_snapshot();
    scale_ = scale;
    width_ = width;
    height_ = height;
    if (width_ <= 0.0F || height_ <= 0.0F) {
        return;
    }
    if (target_) {
        target_->SetDpi(96.0F * scale_, 96.0F * scale_);
        if (FAILED(target_->Resize(D2D1::SizeU(static_cast<UINT32>(bounds.right), static_cast<UINT32>(bounds.bottom))))) {
            discard_target();
        }
    }
    layout_.resize(width_);
    if (!dormant_position_) restore_position(old_position);
}

ViewPosition MarkdownReader::Impl::position() const noexcept {
    if (dormant_position_) return *dormant_position_;
    if (layout_.size() == 0) {
        return {anchor_, caret_, 0, 0.0F, 0};
    }
    const auto top = layout_.anchor_at(scroll_);
    const auto& flow = layout_.flow(top.unit);
    ViewPosition result{anchor_, caret_, flow.block, top.offset, flow.start};
    const auto* measured = layout_.cached(top.unit);
    if (!measured) return result;
    const auto run = std::ranges::find_if(measured->runs, [&](const auto& item) {
        return item.text && top.offset >= item.y && top.offset < item.y + item.height;
    });
    if (run == measured->runs.end()) return result;
    BOOL trailing{}, inside{};
    DWRITE_HIT_TEST_METRICS hit{};
    if (SUCCEEDED(run->text->HitTestPoint(0, top.offset - run->y, &trailing, &inside, &hit)) &&
        (run->start != flow.start || hit.textPosition != 0)) {
        result.top_text_offset = bounded({flow.block, run->start + hit.textPosition}).offset;
        result.top_offset -= run->y + hit.top;
    }
    return result;
}

void MarkdownReader::Impl::restore_position(ViewPosition requested, bool notify_scroll) {
    if (notify_scroll && preview_snapshot_) invalidate_snapshot();
    if (dormant_position_) {
        dormant_position_.reset();
        schedule_preview_sleep(idle_delay_);
    }
    const auto old_anchor = anchor_;
    const auto old_caret = caret_;
    anchor_ = bounded(requested.anchor);
    caret_ = bounded(requested.caret);
    if (layout_.size() != 0) {
        const auto top = bounded({requested.top_block, requested.top_text_offset});
        const auto unit = layout_.unit_for(top);
        const bool at_start = unit == 0 && top.offset == 0 && requested.top_offset == 0.0F;
        const bool on_first_line = top.offset == layout_.flow(unit).start;
        const float y = on_first_line ? 0.0F : caret_xy(top).y;
        change_scroll(at_start ? 0.0 : layout_.offset_of({unit, y + requested.top_offset}), true, notify_scroll);
    }
    if (old_anchor != anchor_ || old_caret != caret_) selection_changed();
}

void MarkdownReader::Impl::select_all() {
    interact_with_preview();
    anchor_ = {};
    caret_ = bounded({model.blocks.size(), 0});
    InvalidateRect(window, nullptr, FALSE);
    selection_changed();
}

std::size_t MarkdownReader::Impl::active_block() const noexcept {
    if (dormant_position_) return dormant_position_->top_block;
    if (layout_.size() == 0) {
        return 0;
    }
    const auto top = layout_.unit_at(scroll_ + 8.0);
    return layout_.flow(top).block;
}

void MarkdownReader::Impl::jump_to_block(std::size_t block) {
    interact_with_preview();
    if (block < model.blocks.size()) {
        change_scroll(block == 0 ? 0.0 : layout_.top(layout_.first_unit(block)), true);
    }
}

void MarkdownReader::Impl::scroll_to(document::TextPosition top) {
    interact_with_preview();
    if (layout_.size() == 0) return;
    top = bounded(top);
    const auto index = layout_.unit_for(top);
    const auto point = caret_xy(top);
    const double vertical = index == 0 && top.offset == 0 ? 0.0 : layout_.top(index) + point.y;
    change_scroll(vertical, false, false);
}

void MarkdownReader::Impl::show_matches(std::vector<document::TextRange> matches, std::size_t current) {
    matches_ = std::move(matches);
    select_match(current);
}

void MarkdownReader::Impl::select_match(std::size_t current) {
    interact_with_preview();
    current_match_ = current < matches_.size() ? current : no_current_match;
    if (current_match_ != no_current_match) {
        reveal(matches_[current_match_].start);
    }
    InvalidateRect(window, nullptr, FALSE);
}

void MarkdownReader::Impl::refresh_appearance() noexcept {
    refresh_svg_media();
    palette_ = get_colors();
    for (auto& brush : colored_brushes_) brush.Reset();
    ++brush_generation_;
    layout_.discard_effects();
    invalidate_snapshot();
}

void MarkdownReader::Impl::set_formatting(float font_size, float width, bool dark, const std::wstring& font_family) {
    const auto old = position();
    const bool reflow = layout_.set_formatting(font_size, width, font_family);
    const bool changed = dark_ != dark;
    dark_ = dark;
    if (changed) refresh_appearance();
    else refresh_svg_media();
    if (reflow) {
        invalidate_snapshot();
        if (!dormant_position_) restore_position(old);
    }
}

void MarkdownReader::Impl::switch_presentation(document::MarkdownMode presentation) {
    if (mode == presentation) {
        return;
    }
    wake_preview();
    invalidate_snapshot();
    const auto anchor = layout_.anchor_at(scroll_);
    original_request_.cancel();
    mode = presentation;
    focused_action_.reset();
    clear_hover();
    layout_.set_full(is_full());
    if (!is_full()) {
        release_hidden_images();
        layout_.clear_images();
    }
    change_scroll(layout_.offset_of(anchor), true);
}

void MarkdownReader::Impl::set_document_path(std::filesystem::path source_path) {
    if (source_path_ == source_path) {
        return;
    }
    wake_preview();
    invalidate_snapshot();
    const auto anchor = layout_.anchor_at(scroll_);
    original_request_.cancel();
    release_hidden_images();
    source_path_ = std::move(source_path);
    document_link_.reset();
    layout_.clear_images();
    change_scroll(layout_.offset_of(anchor), true);
}

void MarkdownReader::Impl::set_remote_images_allowed(bool allowed) {
    if (remote_images_allowed_ == allowed) return;
    wake_preview();
    invalidate_snapshot();
    const auto anchor = layout_.anchor_at(scroll_);
    release_hidden_images();
    remote_images_allowed_ = allowed;
    layout_.clear_images();
    change_scroll(layout_.offset_of(anchor), true);
}

double MarkdownReader::Impl::maximum_scroll() const noexcept {
    return std::max(0.0, layout_.total_height() - height_);
}

void MarkdownReader::Impl::change_scroll(double requested, bool force_notification, bool notify_scroll) {
    const auto previous = scroll_;
    scroll_ = std::clamp(requested, 0.0, maximum_scroll());
    if (height_ > 0.0F && width_ > 0.0F) {
        scroll_ = layout_.prepare(scroll_, height_);
        update_scrollbar();
    }
    notify_position(notify_scroll && (force_notification || std::abs(scroll_ - previous) > 0.25));
    if (window) {
        if (force_notification || scroll_ != previous) invalidate_image_visibility();
        InvalidateRect(window, nullptr, FALSE);
    }
}

void MarkdownReader::Impl::update_scrollbar() {
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    info.nMax = std::max(0, static_cast<int>(std::ceil(layout_.total_height())) - 1);
    info.nPage = std::max(1u, static_cast<UINT>(height_));
    info.nPos = static_cast<int>(std::lround(scroll_));
    SetScrollInfo(window, SB_VERT, &info, TRUE);
    update_horizontal_scrollbar();
}

void MarkdownReader::Impl::scroll_command(UINT command) {
    const double page = std::max(scroll_line, height_ - scroll_line);
    switch (command) {
    case SB_LINEUP: change_scroll(scroll_ - scroll_line); break;
    case SB_LINEDOWN: change_scroll(scroll_ + scroll_line); break;
    case SB_PAGEUP: change_scroll(scroll_ - page); break;
    case SB_PAGEDOWN: change_scroll(scroll_ + page); break;
    case SB_TOP: change_scroll(0); break;
    case SB_BOTTOM: change_scroll(maximum_scroll()); break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK: {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_TRACKPOS;
        if (GetScrollInfo(window, SB_VERT, &info)) {
            change_scroll(info.nTrackPos);
        }
        break;
    }
    default: break;
    }
}

void MarkdownReader::Impl::scroll_wheel(short delta) {
    wheel_remainder_ += delta;
    const int clicks = wheel_remainder_ / WHEEL_DELTA;
    if (clicks == 0) {
        return;
    }
    wheel_remainder_ %= WHEEL_DELTA;
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    const double distance = lines == WHEEL_PAGESCROLL ? static_cast<double>(height_) - scroll_line
        : static_cast<double>(lines) * scroll_line;
    change_scroll(scroll_ - clicks * distance);
}

void MarkdownReader::Impl::notify_position(bool scrolled) {
    const auto active = active_block();
    if (active != last_active_block_) {
        last_active_block_ = active;
        PostMessageW(parent_, active_block_changed, active, reinterpret_cast<LPARAM>(window));
    }
    if (scrolled) {
        PostMessageW(parent_, reader_scrolled, active, reinterpret_cast<LPARAM>(window));
    }
}

D2D1_POINT_2F MarkdownReader::Impl::to_dip(LPARAM point) const noexcept {
    return D2D1::Point2F(static_cast<float>(GET_X_LPARAM(point)) / scale_, static_cast<float>(GET_Y_LPARAM(point)) / scale_);
}

document::TextPosition MarkdownReader::Impl::bounded(document::TextPosition position) const noexcept {
    if (model.blocks.empty()) {
        return {};
    }
    if (position.block >= model.blocks.size()) {
        return {model.blocks.size() - 1, model.blocks.back().text.size()};
    }
    const auto& text = model.blocks[position.block].text;
    position.offset = std::min(position.offset, text.size());
    if (position.offset != 0 && position.offset < text.size() && IS_LOW_SURROGATE(text[position.offset])) {
        --position.offset;
    }
    return position;
}

void MarkdownReader::Impl::reveal(document::TextPosition position) {
    if (layout_.size() == 0) {
        return;
    }
    position = bounded(position);
    const auto unit = layout_.unit_for(position);
    const auto previous = layout_.anchor_at(scroll_);
    reveal_horizontal(position);
    const auto point = caret_xy(position);
    const double top = layout_.offset_of(previous);
    const double y = layout_.top(unit) + point.y;
    if (y < top + search_margin) {
        change_scroll(y - search_margin);
    } else if (y + search_margin > top + height_) {
        change_scroll(y + 2.0F * search_margin - height_);
    } else {
        change_scroll(top);
    }
}

} // namespace easymarkdown::reader
