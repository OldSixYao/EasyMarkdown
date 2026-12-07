#include "reader/markdown_reader_impl.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace easymarkdown::reader {
namespace {

constexpr float minimum_scroll_range = 0.5F;

float viewport_width(const UnitLayout& area, std::uint32_t table) noexcept {
    if (table == document::no_table) return area.width;
    const auto& bounds = area.nested_viewports[table].bounds;
    return bounds.right - bounds.left;
}

float reveal_offset(float content_x, float offset, float left, float width) noexcept {
    const auto inner_left = left + std::min(12.0F, width * 0.25F);
    const auto inner_right = std::max(inner_left, left + width - 16.0F);
    return content_x - std::clamp(content_x - offset, inner_left, inner_right);
}

float reveal_nested_offset(float content_x, float offset, float left, float width) noexcept {
    if (content_x - offset > left + width - std::min(16.0F, width / 2.0F)) {
        return content_x - left - width * 0.5F;
    }
    return reveal_offset(content_x, offset, left, width);
}

} // namespace

void MarkdownReader::Impl::update_horizontal_scrollbar() {
    if (updating_horizontal_scrollbar_) return;
    HorizontalTarget candidate;
    HorizontalTarget preferred;
    if (layout_.size() != 0 && height_ > 0.0F) {
        const bool horizontal_bar = (GetWindowLongPtrW(window, GWL_STYLE) & WS_HSCROLL) != 0;
        const auto reserved = horizontal_bar ? 0.0F : static_cast<float>(GetSystemMetricsForDpi(SM_CYHSCROLL, GetDpiForWindow(window))) / scale_;
        const auto bottom = scroll_ + std::max(0.0F, height_ - reserved);
        for (auto index = layout_.unit_at(scroll_); index < layout_.size() && layout_.top(index) < bottom; ++index) {
            if (layout_.horizontal_range(index) > minimum_scroll_range) {
                if (candidate.unit == no_scroll_group) candidate = {index};
                if (preferred_horizontal_target_.table == document::no_table && layout_.flow(index).scroll_group == horizontal_group_) preferred = {index};
            }
            const auto* area = layout_.cached(index);
            if (!area) continue;
            const auto y = layout_.top(index);
            for (std::uint32_t table = 0; table < area->nested_viewports.size(); ++table) {
                const auto& region = area->nested_viewports[table];
                if (region.range <= minimum_scroll_range || y + region.bounds.bottom <= scroll_ || y + region.bounds.top >= bottom) continue;
                const auto view = layout_.horizontal_geometry(index, *area, table);
                if (view.left >= view.right) continue;
                if (candidate.unit == no_scroll_group) candidate = {index, table};
                if (preferred_horizontal_target_.unit == index && preferred_horizontal_target_.table == table) preferred = {index, table};
            }
        }
    }
    if (preferred.unit != no_scroll_group) candidate = preferred;
    horizontal_target_ = candidate;
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    info.nPage = 1;
    if (candidate.unit != no_scroll_group) {
        const auto* area = layout_.cached(candidate.unit);
        const auto page = area ? std::max(1u, static_cast<UINT>(viewport_width(*area, candidate.table))) : 1u;
        info.nPage = page;
        info.nMax = static_cast<int>(std::ceil(layout_.horizontal_range(candidate.unit, candidate.table))) + static_cast<int>(page) - 1;
        info.nPos = static_cast<int>(std::lround(layout_.horizontal_offset(candidate.unit, candidate.table)));
    }
    updating_horizontal_scrollbar_ = true;
    SetScrollInfo(window, SB_HORZ, &info, TRUE);
    updating_horizontal_scrollbar_ = false;
}

void MarkdownReader::Impl::change_horizontal_scroll(HorizontalTarget target, float requested) {
    if (target.unit >= layout_.size() || layout_.horizontal_range(target.unit, target.table) <= 0.0F) return;
    preferred_horizontal_target_ = target;
    horizontal_group_ = layout_.flow(target.unit).scroll_group;
    if (layout_.set_horizontal_offset(target.unit, requested, target.table)) {
        clear_hover();
        invalidate_image_visibility();
        InvalidateRect(window, nullptr, FALSE);
    }
    update_horizontal_scrollbar();
}

void MarkdownReader::Impl::horizontal_scroll_command(UINT command) {
    const auto [unit, table] = horizontal_target_;
    if (unit >= layout_.size()) return;
    const auto current = layout_.horizontal_offset(unit, table);
    const auto max_scroll = layout_.horizontal_range(unit, table);
    const float page = std::max(24.0F, viewport_width(layout_.measure(unit), table) - 24.0F);
    float requested = current;
    switch (command) {
    case SB_LINELEFT: requested -= 32.0F; break;
    case SB_LINERIGHT: requested += 32.0F; break;
    case SB_PAGELEFT: requested -= page; break;
    case SB_PAGERIGHT: requested += page; break;
    case SB_LEFT: requested = 0.0F; break;
    case SB_RIGHT: requested = max_scroll; break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK: {
        SCROLLINFO info{sizeof(SCROLLINFO), SIF_TRACKPOS};
        if (!GetScrollInfo(window, SB_HORZ, &info)) return;
        requested = static_cast<float>(info.nTrackPos);
        break;
    }
    default: return;
    }
    change_horizontal_scroll({unit, table}, requested);
}

HorizontalTarget MarkdownReader::Impl::horizontal_target_at(std::size_t unit, D2D1_POINT_2F point) {
    const auto& area = layout_.measure(unit);
    const auto local_y = point.y + static_cast<float>(scroll_ - layout_.top(unit));
    for (auto index = area.nested_viewports.size(); index != 0; --index) {
        const auto table = static_cast<std::uint32_t>(index - 1);
        const auto& region = area.nested_viewports[table];
        if (region.range <= minimum_scroll_range || local_y < region.bounds.top || local_y >= region.bounds.bottom) continue;
        const auto view = layout_.horizontal_geometry(unit, area, table);
        if (point.x >= view.left && point.x < view.right) return {unit, table};
    }
    return layout_.horizontal_range(unit) > 0.0F ? HorizontalTarget{unit} : HorizontalTarget{};
}

bool MarkdownReader::Impl::horizontal_wheel(short delta, LPARAM screen_point) {
    if (layout_.size() == 0) return false;
    POINT cursor{GET_X_LPARAM(screen_point), GET_Y_LPARAM(screen_point)};
    ScreenToClient(window, &cursor);
    const D2D1_POINT_2F point{static_cast<float>(cursor.x) / scale_, static_cast<float>(cursor.y) / scale_};
    auto target = horizontal_target_at(layout_.unit_at(scroll_ + point.y), point);
    if (target.unit == no_scroll_group) target = horizontal_target_;
    if (target.unit == no_scroll_group) return false;
    change_horizontal_scroll(target, layout_.horizontal_offset(target.unit, target.table) + 96.0F * static_cast<float>(delta) / WHEEL_DELTA);
    return true;
}

void MarkdownReader::Impl::reveal_horizontal(document::TextPosition position) {
    const auto unit = layout_.unit_for(position);
    const auto& area = layout_.measure(unit);
    if (area.nested_viewports.empty() && layout_.horizontal_range(unit) <= 0.0F) return;
    std::uint32_t table{};
    const auto point = caret_xy(position, &table);
    auto x = point.x + layout_.horizontal_geometry(unit, area, table).offset;
    HorizontalTarget active;
    bool changed = false;
    while (table != document::no_table) {
        const auto& view = area.nested_viewports[table];
        if (view.range > minimum_scroll_range) {
            if (active.unit == no_scroll_group) active = {unit, table};
            const auto desired = reveal_nested_offset(x, layout_.horizontal_offset(unit, table),
                view.bounds.left, view.bounds.right - view.bounds.left);
            changed |= layout_.set_horizontal_offset(unit, desired, table);
            x -= layout_.horizontal_offset(unit, table);
        }
        table = view.parent;
    }
    if (layout_.horizontal_range(unit) > 0.0F) {
        if (active.unit == no_scroll_group) active = {unit};
        changed |= layout_.set_horizontal_offset(unit, reveal_offset(x, layout_.horizontal_offset(unit), area.x, area.width));
    }
    if (active.unit == no_scroll_group) return;
    preferred_horizontal_target_ = active;
    horizontal_group_ = area.nested_viewports.empty() || active.table == document::no_table ? layout_.flow(unit).scroll_group : no_scroll_group;
    if (changed) {
        clear_hover();
        invalidate_image_visibility();
        InvalidateRect(window, nullptr, FALSE);
    }
    update_horizontal_scrollbar();
}

} // namespace easymarkdown::reader
