#include "reader/markdown_reader_impl.h"
#include "platform/localization.h"
#include "platform/window_theme.h"

#include <icu.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace easymarkdown::reader {
namespace {

using document::InlineStyle;
using document::TextPosition;

constexpr float drag_tolerance = 4.0F;

bool inside(D2D1_POINT_2F point, const D2D1_RECT_F& bounds) noexcept {
    return point.x >= bounds.left && point.x < bounds.right && point.y >= bounds.top && point.y < bounds.bottom;
}

bool inside_horizontal(D2D1_POINT_2F point, HorizontalGeometry geometry, const D2D1_RECT_F& bounds) noexcept {
    return point.x >= geometry.left && point.x < geometry.right && inside({point.x + geometry.offset, point.y}, bounds);
}

bool begins_with(std::wstring_view url, std::wstring_view scheme) noexcept {
    return url.size() >= scheme.size() && CompareStringOrdinal(url.data(), static_cast<int>(scheme.size()),
        scheme.data(), static_cast<int>(scheme.size()), TRUE) == CSTR_EQUAL;
}

bool url_characters(std::wstring_view url) noexcept {
    return url.size() <= 8192
        && std::none_of(url.begin(), url.end(), [](wchar_t unit) { return unit <= 32 || unit == 127 || unit == L'\\'; });
}

bool web_url(std::wstring_view url) noexcept {
    const auto scheme_size = begins_with(url, L"https://") ? 8u : (begins_with(url, L"http://") ? 7u : 0u);
    if (scheme_size == 0 || url.size() <= scheme_size || url.size() > 8192) {
        return false;
    }
    const auto rest = url.substr(scheme_size);
    const auto authority = rest.substr(0, rest.find_first_of(L"/?#"));
    return !authority.empty() && authority.find_first_of(L"%@") == std::wstring_view::npos && url_characters(url);
}

bool allowed_external_link(std::wstring_view url) noexcept {
    return web_url(url) || (begins_with(url, L"mailto:") && url.size() > 7 && url_characters(url));
}

bool actionable_link(std::wstring_view target) noexcept {
    return target.starts_with(L'#') || allowed_external_link(target) || is_document_link(target);
}

int digit_value(wchar_t unit) noexcept {
    if (unit >= L'0' && unit <= L'9') return unit - L'0';
    if (unit >= L'a' && unit <= L'f') return unit - L'a' + 10;
    if (unit >= L'A' && unit <= L'F') return unit - L'A' + 10;
    return -1;
}

std::wstring decode_fragment(std::wstring_view text) {
    std::wstring result;
    std::string escaped;
    for (std::size_t index = 0; index < text.size();) {
        if (text[index] != L'%' || index + 2 >= text.size()
            || digit_value(text[index + 1]) < 0 || digit_value(text[index + 2]) < 0) {
            result.push_back(text[index++]);
            continue;
        }
        const auto start = index;
        escaped.clear();
        while (index + 2 < text.size() && text[index] == L'%') {
            const int first = digit_value(text[index + 1]);
            const int second = digit_value(text[index + 2]);
            if (first < 0 || second < 0) break;
            escaped.push_back(static_cast<char>(first * 16 + second));
            index += 3;
        }
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, escaped.data(),
            static_cast<int>(escaped.size()), nullptr, 0);
        if (size == 0) {
            result.append(text.substr(start, index - start));
            continue;
        }
        const auto destination = result.size();
        result.resize(destination + static_cast<std::size_t>(size));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, escaped.data(), static_cast<int>(escaped.size()),
            result.data() + destination, size);
    }
    return result;
}

std::wstring_view link_at(const document::MarkdownBlock& block, std::size_t offset, bool image_links) noexcept {
    for (const auto& span : block.spans) {
        if (offset < span.start || offset >= span.start + span.length) {
            continue;
        }
        if (span.style == InlineStyle::link && actionable_link(span.target)) {
            return span.target;
        }
        if (image_links && span.style == InlineStyle::image && original_image_source(span.target) == OriginalImageSource::remote) {
            return span.target;
        }
    }
    return {};
}

std::size_t span_at(const document::MarkdownBlock& block, std::size_t offset, InlineStyle style) noexcept {
    const auto found = std::find_if(block.spans.begin(), block.spans.end(), [&](const auto& span) {
        return span.style == style && offset >= span.start && offset < span.start + span.length;
    });
    return found == block.spans.end() ? no_current_match : static_cast<std::size_t>(found - block.spans.begin());
}

bool update_clipboard(HWND window, std::wstring_view text) noexcept {
    if (text.empty() || !OpenClipboard(window)) {
        return false;
    }
    const auto bytes = text.size() * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes + sizeof(wchar_t));
    if (!memory) {
        CloseClipboard();
        return false;
    }
    auto* destination = static_cast<wchar_t*>(GlobalLock(memory));
    if (!destination) {
        GlobalFree(memory);
        CloseClipboard();
        return false;
    }
    std::memcpy(destination, text.data(), bytes);
    destination[text.size()] = L'\0';
    GlobalUnlock(memory);
    const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    if (!copied) {
        GlobalFree(memory);
    }
    CloseClipboard();
    return copied;
}

using BreakIterator = std::unique_ptr<UBreakIterator, decltype(&ubrk_close)>;

BreakIterator boundaries(std::wstring_view text, bool word) noexcept {
    UErrorCode error = U_ZERO_ERROR;
    BreakIterator iterator(ubrk_open(word ? UBRK_WORD : UBRK_CHARACTER, nullptr,
        reinterpret_cast<const UChar*>(text.data()), static_cast<int32_t>(text.size()), &error), &ubrk_close);
    if (U_FAILURE(error)) iterator.reset();
    return iterator;
}

} // namespace

MarkdownReader::Impl::Hit MarkdownReader::Impl::hit_test(D2D1_POINT_2F point) {
    if (layout_.size() == 0) {
        return {};
    }
    const auto index = layout_.unit_at(scroll_ + point.y);
    const auto& unit = layout_.flow(index);
    const auto& block = model.blocks[unit.block];
    if (scroll_ + point.y < layout_.top(0)) {
        return {{unit.block, 0}, {}};
    }
    const auto& layout = layout_.measure(index);
    point.y += static_cast<float>(scroll_ - layout_.top(index));
    if (unit.first && block.disclosure != document::no_disclosure && inside(point, disclosure_button(layout))) {
        Hit hit{{unit.block, 0}, {}};
        hit.disclosure = block.disclosure;
        return hit;
    }
    if (is_full() && inside(point, layout.copy_button)) {
        return {{unit.block, unit.start}, {}, unit.block};
    }
    const auto geometry = [&](std::uint32_t table) { return layout_.horizontal_geometry(index, layout, table); };
    for (const auto& item : layout.disclosures) {
        if (!inside_horizontal(point, geometry(item.table), item.bounds)) continue;
        return {{unit.block, item.summary}, {}, no_current_match, no_current_match, no_current_match, false, item.id};
    }
    for (const auto& cell : layout.table_cells) {
        if (cell.continued && inside_horizontal(point, geometry(cell.table), {cell.left, cell.top, cell.right, cell.bottom})) {
            return {{cell.source_block, cell.text_start}, {}};
        }
    }
    for (const auto& image : layout.images) {
        const auto view = geometry(image.table);
        if (!inside_horizontal(point, view, image.bounds)) continue;
        const auto* resource = image_resource(image.reference, image.viewport);
        const bool focused = focused_action_ && focused_action_->kind == ActionKind::original_image &&
            focused_action_->position.block == unit.block && focused_action_->span == image.span;
        const auto action = image_action_bounds(image);
        const bool visible_button = (!resource || !resource->bitmap || focused) && action.right - action.left >= 44.0F;
        auto hit = Hit{{unit.block, block.spans[image.span].start}, {}};
        hit.image = image.span;
        hit.image_button = visible_button && inside_horizontal(point, view, action) && has_image_action(image.reference);
        if (resource && resource->bitmap) hit.target = link_at(block, hit.position.offset, false);
        return hit;
    }
    if (hovered_action_ && hovered_action_->position.block == unit.block && hovered_action_->kind == ActionKind::inline_code) {
        const auto span = hovered_action_->span;
        const auto& code = block.spans[span];
        const auto button = std::find_if(layout.runs.begin(), layout.runs.end(), [&](const auto& run) {
            return inside_horizontal(point, geometry(run.table), inline_copy_bounds(run, code));
        });
        if (button != layout.runs.end()) {
            return {{unit.block, code.start}, {}, unit.block, span};
        }
    }
    const auto nearest = std::ranges::min_element(layout.runs, {}, [&](const TextRunLayout& run) {
        const auto view = geometry(run.table);
        const auto left = std::max(view.left, run.x - view.offset);
        const auto right = std::min(view.right, run.x + run.width - view.offset);
        if (left >= right) return std::pair{std::numeric_limits<float>::infinity(), 0.0F};
        const auto dx = std::max({0.0F, left - point.x, point.x - right});
        const auto dy = std::max({0.0F, run.y - point.y, point.y - run.y - run.height});
        return block.kind == document::BlockKind::table_row ? std::pair{dx, dy} : std::pair{dy, dx};
    });
    if (nearest == layout.runs.end()) {
        return {{unit.block, unit.start}, {}};
    }
    const auto& run = *nearest;
    if (!run.text) return {{unit.block, run.start}, {}};
    const auto view = geometry(run.table);
    if (view.left >= view.right) return {{unit.block, unit.start}, {}};
    BOOL trailing{};
    BOOL exact{};
    DWRITE_HIT_TEST_METRICS metrics{};
    const auto visible_x = std::clamp(point.x, view.left, view.right);
    if (FAILED(run.text->HitTestPoint(visible_x + view.offset - run.x, point.y - run.y, &trailing, &exact, &metrics))) {
        return {{unit.block, run.start}, {}};
    }
    const auto at = std::min(run.end, run.start + metrics.textPosition);
    const bool on_text = visible_x == point.x && exact && point.y >= run.y && point.y < run.y + run.height;
    auto hit = Hit{bounded({unit.block, std::min(run.end, at + (trailing ? metrics.length : 0))}),
        on_text ? link_at(block, at, !is_full()) : std::wstring_view{}};
    if (on_text && hit.target.empty()) {
        if (const auto action = disclosure_at({unit.block, at})) hit.disclosure = static_cast<std::uint32_t>(action->span);
    }
    if (on_text && is_full()) {
        hit.inline_code = span_at(block, at, InlineStyle::code);
        hit.image = span_at(block, at, InlineStyle::image);
    }
    return hit;
}

D2D1_POINT_2F MarkdownReader::Impl::caret_xy(document::TextPosition position, std::uint32_t* table) {
    if (table) *table = document::no_table;
    if (layout_.size() == 0) {
        return {};
    }
    position = bounded(position);
    const auto unit = layout_.unit_for(position);
    const auto& area = layout_.measure(unit);
    const TextRunLayout* selected = nullptr;
    for (const auto& run : area.runs) {
        if (!run.text) continue;
        if (run.start > position.offset) {
            if (!selected) selected = &run;
            break;
        }
        selected = &run;
        if (position.offset < run.end) break;
    }
    if (selected) {
        const auto& run = *selected;
        const auto index = static_cast<UINT32>(std::clamp(position.offset, run.start, run.end) - run.start);
        DWRITE_HIT_TEST_METRICS metrics{};
        float x{}, y{};
        if (SUCCEEDED(run.text->HitTestTextPosition(index, FALSE, &x, &y, &metrics))) {
            if (table) *table = run.table;
            const auto view = layout_.horizontal_geometry(unit, area, run.table);
            return D2D1::Point2F(run.x + x - view.offset, run.y + y);
        }
    }
    return D2D1::Point2F(area.x, 0.0F);
}

document::TextPosition MarkdownReader::Impl::step_character(TextPosition position, bool forwards, bool word) const noexcept {
    if (model.blocks.empty()) return {};
    const auto& text = model.blocks[position.block].text;
    if ((forwards && position.offset < text.size()) || (!forwards && position.offset > 0)) {
        if (const auto iterator = boundaries(text, word)) {
            const auto offset = static_cast<int32_t>(position.offset);
            const auto destination = forwards ? ubrk_following(iterator.get(), offset) : ubrk_preceding(iterator.get(), offset);
            if (destination != UBRK_DONE) return {position.block, static_cast<std::size_t>(destination)};
        }
    }
    if (forwards) {
        if (position.offset >= text.size()) {
            return position.block + 1 < model.blocks.size() ? TextPosition{position.block + 1, 0} : position;
        }
        ++position.offset;
        if (position.offset < text.size() && IS_LOW_SURROGATE(text[position.offset])) {
            ++position.offset;
        }
    } else if (position.offset != 0) {
        --position.offset;
        if (position.offset != 0 && IS_LOW_SURROGATE(text[position.offset])) {
            --position.offset;
        }
    } else if (position.block != 0) {
        --position.block;
        position.offset = model.blocks[position.block].text.size();
    }
    return position;
}

bool MarkdownReader::Impl::read_only_input(WPARAM character) const noexcept {
    return (character >= 33 && character != 127) || character == VK_BACK || character == 22 || character == 24;
}

bool MarkdownReader::Impl::key_down(WPARAM key, bool repeated) {
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (key == VK_SPACE && GetKeyState(VK_MENU) < 0) {
        suppress_space_character_ = false;
        return false;
    }
    if (control && key == 'C') {
        copy_selection();
        return true;
    }
    if (control && key == 'A') {
        select_all();
        return true;
    }
    if ((key == VK_RETURN || key == VK_SPACE) && focused_action_) {
        suppress_space_character_ = key == VK_SPACE;
        if (!repeated) static_cast<void>(activate_focused_action());
        return true;
    }
    const bool was_focused = focused_action_.has_value();
    focused_action_.reset();
    if (was_focused) InvalidateRect(window, nullptr, FALSE);
    switch (key) {
    case VK_RETURN:
        if (!repeated) activate_caret_link();
        return true;
    case VK_DELETE:
        if (!repeated) PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
        return true;
    case VK_SPACE:
        suppress_space_character_ = true;
        scroll_command(shift ? SB_PAGEUP : SB_PAGEDOWN);
        return true;
    case VK_LEFT:
    case VK_RIGHT: {
        const bool forwards = key == VK_RIGHT;
        const auto destination = !shift && anchor_ != caret_ ? (forwards ? std::max(anchor_, caret_) : std::min(anchor_, caret_))
            : step_character(caret_, forwards, control);
        set_caret(destination, shift);
        return true;
    }
    case VK_HOME:
    case VK_END: {
        const auto end = key == VK_END;
        const auto block = control ? (end ? model.blocks.size() : 0) : caret_.block;
        auto offset = end ? no_current_match : 0;
        if (!control && block < model.blocks.size() && is_full() && model.blocks[block].kind == document::BlockKind::code) {
            const auto& code = model.blocks[block].text;
            if (end) {
                offset = code.find(L'\n', caret_.offset);
            } else if (caret_.offset != 0) {
                const auto line_end = code.rfind(L'\n', caret_.offset - 1);
                if (line_end != code.npos) offset = line_end + 1;
            }
        }
        set_caret(bounded({block, offset}), shift);
        return true;
    }
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {
        const bool forwards = key == VK_DOWN || key == VK_NEXT;
        const bool page = key == VK_PRIOR || key == VK_NEXT;
        if (layout_.size() == 0) return true;
        if (page && !shift) {
            scroll_command(forwards ? SB_PAGEDOWN : SB_PAGEUP);
            return true;
        }
        const auto unit = layout_.unit_for(caret_);
        auto point = caret_xy(caret_);
        const auto step = page ? std::max(28.0F, height_ - 28.0F) : 24.0F;
        point.y += static_cast<float>(layout_.top(unit) - scroll_) + (forwards ? step : -step);
        set_caret(hit_test(point).position, shift);
        return true;
    }
    default: return false;
    }
}

std::optional<MarkdownReader::Impl::Action> MarkdownReader::Impl::action_near(TextPosition position, bool backwards) const {
    const auto better = [&](const Action& candidate, const std::optional<Action>& current) {
        if (focused_action_) {
            if (backwards ? candidate >= *focused_action_ : candidate <= *focused_action_) return false;
        } else if (backwards ? candidate.position > position : candidate.position < position) {
            return false;
        }
        return !current || (backwards ? candidate > *current : candidate < *current);
    };
    while (position.block < model.blocks.size()) {
        const auto& block = model.blocks[position.block];
        const auto add = [&](Action candidate, std::optional<Action>& best) {
            if (better(candidate, best)) best = candidate;
        };
        std::optional<Action> best;
        if (block.disclosure != document::no_disclosure) add({{position.block, 0}, ActionKind::disclosure, block.disclosure}, best);
        for (const auto& item : block.cell_disclosures) add({{position.block, item.summary}, ActionKind::disclosure, item.id}, best);
        if (is_full() && block.kind == document::BlockKind::code && !block.text.empty()) {
            add({{position.block, 0}, ActionKind::code}, best);
        }
        for (std::size_t index = 0; index < block.spans.size(); ++index) {
            const auto& span = block.spans[index];
            if (span.style == InlineStyle::code && is_full()) {
                add({{position.block, span.start}, ActionKind::inline_code, index}, best);
            } else if (span.style == InlineStyle::link && actionable_link(span.target)) {
                add({{position.block, span.start}, ActionKind::link, index}, best);
            } else if (span.style == InlineStyle::image && is_full() && has_image_action(span.target)) {
                add({{position.block, span.start}, ActionKind::original_image, index}, best);
            }
        }
        if (best) return best;
        if (backwards) {
            if (position.block == 0) return std::nullopt;
            --position.block;
            position.offset = model.blocks[position.block].text.size();
        } else {
            ++position.block;
            position.offset = 0;
        }
    }
    return std::nullopt;
}

bool MarkdownReader::Impl::traverse_actions(bool backwards) {
    interact_with_preview();
    const auto start = focused_action_ ? focused_action_->position : caret_;
    focused_action_ = action_near(start, backwards);
    if (automation_) automation_->focus_changed();
    if (!focused_action_) {
        InvalidateRect(window, nullptr, FALSE);
        return false;
    }
    reveal(focused_action_->position);
    if (focused_action_->kind == ActionKind::original_image) {
        const auto unit = layout_.unit_for(focused_action_->position);
        const auto& area = layout_.measure(unit);
        const auto image = std::ranges::find(area.images, focused_action_->span, &ImagePlacement::span);
        if (image != area.images.end()) {
            const auto action = image_action_bounds(*image);
            const auto top = layout_.top(unit);
            if (top + action.bottom > scroll_ + height_) change_scroll(top + action.bottom + 12.0F - height_);
        }
    }
    InvalidateRect(window, nullptr, FALSE);
    return true;
}

bool MarkdownReader::Impl::activate_focused_action() {
    if (!focused_action_) return false;
    const auto action = *focused_action_;
    switch (action.kind) {
    case ActionKind::disclosure: toggle_disclosure(static_cast<std::uint32_t>(action.span), action.position); break;
    case ActionKind::code: copy_code(action.position.block); break;
    case ActionKind::inline_code: copy_inline_code(action.position.block, action.span); break;
    case ActionKind::link: activate_link(model.blocks[action.position.block].spans[action.span].target); break;
    case ActionKind::original_image: open_original(action.position.block, action.span); break;
    }
    return true;
}

void MarkdownReader::Impl::set_caret(TextPosition position, bool extend) {
    caret_ = bounded(position);
    if (!extend) {
        anchor_ = caret_;
    }
    reveal(caret_);
    InvalidateRect(window, nullptr, FALSE);
    selection_changed();
}

void MarkdownReader::Impl::pointer_down(D2D1_POINT_2F point) {
    SetFocus(window);
    SetCapture(window);
    dragging_ = true;
    moved_pointer_ = false;
    press_point_ = last_pointer_ = point;
    press_ = hit_test(point);
    if (layout_.size() != 0) {
        const auto target = horizontal_target_at(layout_.unit_at(scroll_ + point.y), point);
        if (target.unit != no_scroll_group) change_horizontal_scroll(target, layout_.horizontal_offset(target.unit, target.table));
    }
    if (!press_.image_button) focused_action_.reset();
    if (press_.copy_block == no_current_match && !press_.image_button) {
        caret_ = press_.position;
        if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) {
            anchor_ = caret_;
        }
        InvalidateRect(window, nullptr, FALSE);
        selection_changed();
    }
}

void MarkdownReader::Impl::pointer_move(D2D1_POINT_2F point) {
    if (!dragging_) {
        if (!is_full()) return;
        TRACKMOUSEEVENT mouse{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
        TrackMouseEvent(&mouse);
        const auto hit = hit_test(point);
        std::optional<Action> next;
        if (hit.inline_code != no_current_match) {
            const auto& span = model.blocks[hit.position.block].spans[hit.inline_code];
            next = Action{{hit.position.block, span.start}, ActionKind::inline_code, hit.inline_code};
        }
        if (next != hovered_action_) {
            hovered_action_ = next;
            InvalidateRect(window, nullptr, FALSE);
        }
        return;
    }
    last_pointer_ = point;
    if (!moved_pointer_ && std::abs(point.x - press_point_.x) < drag_tolerance
        && std::abs(point.y - press_point_.y) < drag_tolerance) {
        return;
    }
    moved_pointer_ = true;
    if (press_.copy_block == no_current_match && !press_.image_button) {
        point.y = std::clamp(point.y, 0.0F, height_);
        const auto hit = hit_test(point).position;
        if (caret_ != hit) {
            caret_ = hit;
            InvalidateRect(window, nullptr, FALSE);
            selection_changed();
        }
    }
}

void MarkdownReader::Impl::clear_hover() {
    if (hovered_action_) {
        hovered_action_.reset();
        InvalidateRect(window, nullptr, FALSE);
    }
}

void MarkdownReader::Impl::pointer_up(D2D1_POINT_2F point) {
    if (!dragging_) return;
    pointer_move(point);
    const auto hit = hit_test(point);
    const bool activate = !moved_pointer_ && (GetKeyState(VK_SHIFT) & 0x8000) == 0;
    dragging_ = false;
    ReleaseCapture();
    if (activate && press_.image_button && hit.image_button && press_.position.block == hit.position.block && press_.image == hit.image) {
        open_original(hit.position.block, hit.image);
    } else if (activate && press_.copy_block != no_current_match && press_.copy_block == hit.copy_block && press_.inline_code == hit.inline_code) {
        if (hit.inline_code == no_current_match) copy_code(hit.copy_block);
        else copy_inline_code(hit.copy_block, hit.inline_code);
    } else if (activate && !press_.target.empty() && press_.target == hit.target) {
        activate_link(hit.target);
    } else if (activate && hit.disclosure != document::no_disclosure && press_.disclosure == hit.disclosure) {
        const auto& block = model.blocks[hit.position.block];
        const auto item = std::ranges::find(block.cell_disclosures, hit.disclosure, &document::CellDisclosure::id);
        toggle_disclosure(hit.disclosure, {hit.position.block, item == block.cell_disclosures.end() ? 0 : item->summary});
    }
}

void MarkdownReader::Impl::double_click(D2D1_POINT_2F point) {
    if (model.blocks.empty()) return;
    const auto hit = hit_test(point);
    const auto& text = model.blocks[hit.position.block].text;
    auto start = hit.position.offset;
    auto end = start;
    if (const auto iterator = boundaries(text, true); iterator && !text.empty()) {
        const auto at = static_cast<int32_t>(std::min(start, text.size() - 1));
        const auto lower = ubrk_isBoundary(iterator.get(), at) ? at : ubrk_preceding(iterator.get(), at);
        const auto upper = ubrk_following(iterator.get(), at);
        if (lower != UBRK_DONE && upper != UBRK_DONE) {
            start = static_cast<std::size_t>(lower);
            end = static_cast<std::size_t>(upper);
        }
    }
    anchor_ = {hit.position.block, start};
    caret_ = start == end && end < text.size() ? step_character({hit.position.block, end}, true)
        : TextPosition{hit.position.block, end};
    InvalidateRect(window, nullptr, FALSE);
    selection_changed();
}

void MarkdownReader::Impl::show_context_menu(LPARAM point) {
    if (model.blocks.empty()) return;
    POINT screen{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
    const bool keyboard = screen.x == -1 && screen.y == -1;
    const auto origin = keyboard && focused_action_ ? focused_action_->position : caret_;
    auto hit = Hit{origin, link_at(model.blocks[origin.block], origin.offset, !is_full())};
    if (keyboard) {
        const auto caret = caret_xy(origin);
        const auto y = layout_.top(layout_.unit_for(origin)) - scroll_ + caret.y;
        POINT client{static_cast<LONG>(caret.x * scale_), static_cast<LONG>(std::clamp(y, 0.0, static_cast<double>(height_)) * scale_)};
        ClientToScreen(window, &client);
        screen = client;
        if (is_full()) {
            hit.inline_code = span_at(model.blocks[origin.block], origin.offset, InlineStyle::code);
            hit.image = focused_action_ && focused_action_->kind == ActionKind::original_image
                ? focused_action_->span : span_at(model.blocks[origin.block], origin.offset, InlineStyle::image);
        }
    } else {
        auto client = screen;
        ScreenToClient(window, &client);
        hit = hit_test(D2D1::Point2F(static_cast<float>(client.x) / scale_, static_cast<float>(client.y) / scale_));
    }
    using Menu = std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&DestroyMenu)>;
    Menu menu(CreatePopupMenu(), &DestroyMenu);
    if (!menu) return;
    constexpr UINT copy_item = 1, code_item = 2, link_item = 3, image_item = 4;
    if (anchor_ != caret_) AppendMenuW(menu.get(), MF_STRING, copy_item, platform::tr(L"复制"));
    if (is_full() && (model.blocks[hit.position.block].kind == document::BlockKind::code || hit.inline_code != no_current_match)) {
        AppendMenuW(menu.get(), MF_STRING, code_item, platform::tr(L"复制代码"));
    }
    if (!hit.target.empty()) AppendMenuW(menu.get(), MF_STRING, link_item, platform::tr(L"打开链接"));
    if (hit.image != no_current_match && has_image_action(model.blocks[hit.position.block].spans[hit.image].target)) {
        AppendMenuW(menu.get(), MF_STRING, image_item, platform::tr(L"查看原图"));
    }
    if (GetMenuItemCount(menu.get()) == 0) return;
    switch (TrackPopupMenu(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, window, nullptr)) {
    case copy_item: copy_selection(); break;
    case code_item:
        if (hit.inline_code == no_current_match) copy_code(hit.position.block);
        else copy_inline_code(hit.position.block, hit.inline_code);
        break;
    case link_item: activate_link(hit.target); break;
    case image_item: open_original(hit.position.block, hit.image); break;
    default: break;
    }
}

void MarkdownReader::Impl::autoscroll() {
    if (!dragging_) return;
    bool moved = false;
    const float distance = last_pointer_.y < 0.0F ? last_pointer_.y : last_pointer_.y - height_;
    if (last_pointer_.y < 0.0F || last_pointer_.y > height_) {
        change_scroll(scroll_ + std::clamp(distance * 0.45F, -64.0F, 64.0F));
        moved = true;
    }
    if (layout_.size() != 0 && moved_pointer_ && press_.copy_block == no_current_match && !press_.image_button) {
        const auto unit = layout_.unit_at(scroll_ + std::clamp(last_pointer_.y, 0.0F, height_));
        const auto& area = layout_.measure(unit);
        if (layout_.horizontal_range(unit) > 0.0F) {
            const auto dx = last_pointer_.x - std::clamp(last_pointer_.x, area.x, area.x + area.width);
            if (dx != 0.0F) {
                change_horizontal_scroll({unit}, layout_.horizontal_offset(unit) + std::clamp(dx * 0.45F, -64.0F, 64.0F));
                moved = true;
            }
        }
    }
    if (moved) pointer_move(last_pointer_);
}

void MarkdownReader::Impl::copy_selection() {
    update_clipboard(window, selected_text());
}

std::wstring MarkdownReader::Impl::selected_text() const {
    return model.selected_text({anchor_, caret_}, mode);
}

void MarkdownReader::Impl::copy_code(std::size_t block) {
    const document::TextRange range{{block, 0}, {block, model.blocks[block].text.size()}};
    if (update_clipboard(window, model.selected_text(range, document::MarkdownMode::lightweight))) {
        copied_block_ = block;
        copied_inline_ = no_current_match;
        SetTimer(window, 2, 1450, nullptr);
        InvalidateRect(window, nullptr, FALSE);
    }
}

void MarkdownReader::Impl::copy_inline_code(std::size_t block, std::size_t span) {
    const auto& code = model.blocks[block].spans[span];
    const auto text = std::wstring_view(model.blocks[block].text).substr(code.start, code.length);
    if (update_clipboard(window, text)) {
        copied_block_ = block;
        copied_inline_ = span;
        SetTimer(window, 2, 1450, nullptr);
        InvalidateRect(window, nullptr, FALSE);
    }
}

void MarkdownReader::Impl::jump_to_fragment(std::wstring_view target) {
    interact_with_preview();
    if (!target.starts_with(L'#')) return;
    if (target.size() == 1) {
        change_scroll(0);
        return;
    }
    const auto fragment = decode_fragment(target.substr(1));
    if (fragment.empty()) return;
    reveal_disclosure_anchor(fragment);
    if (const auto anchor = model.anchor_position(fragment)) {
        if (anchor->offset == 0) jump_to_block(anchor->block);
        else reveal(*anchor);
    }
}

std::optional<DocumentLink> MarkdownReader::Impl::take_document_link() {
    return std::exchange(document_link_, {});
}

void MarkdownReader::Impl::activate_link(std::wstring_view destination) {
    if (destination.starts_with(L'#')) {
        jump_to_fragment(destination);
    } else if (allowed_external_link(destination)) {
        const std::wstring url(destination);
        ShellExecuteW(window, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (auto link = resolve_document_link(source_path_, destination)) {
        document_link_ = std::move(link);
        if (!PostMessageW(parent_, document_link_requested, 0, reinterpret_cast<LPARAM>(window))) document_link_.reset();
    }
}

void MarkdownReader::Impl::activate_caret_link() {
    const auto target = model.blocks.empty() ? std::wstring_view{} : link_at(model.blocks[caret_.block], caret_.offset, !is_full());
    if (!target.empty()) {
        activate_link(target);
    } else if (const auto action = disclosure_at(caret_)) {
        toggle_disclosure(static_cast<std::uint32_t>(action->span), action->position);
    } else {
        PostMessageW(parent_, edit_requested, 0, reinterpret_cast<LPARAM>(window));
    }
}

void MarkdownReader::Impl::open_original(std::size_t block, std::size_t span) {
    if (block >= model.blocks.size() || span >= model.blocks[block].spans.size()) return;
    const auto& source = model.blocks[block].spans[span];
    if (source.style != InlineStyle::image || !has_image_action(source.target)) return;
    if (!original_request_.start(window, original_image_ready, source_path_, source.target, svg_media_)) {
        platform::show_message_box(parent_, platform::tr(L"无法打开原图"), platform::tr(L"查看原图"), MB_ICONWARNING);
    }
}

void MarkdownReader::Impl::complete_original(WPARAM generation) {
    auto completed = original_request_.take(generation);
    if (!completed) return;
    if (!completed->image || !completed->image->open(window)) {
        platform::show_message_box(parent_, platform::tr(L"无法打开原图"), platform::tr(L"查看原图"), MB_ICONWARNING);
    }
}

} // namespace easymarkdown::reader
