#include "reader/markdown_reader_impl.h"
#include "reader/local_image_queue.h"
#include "reader/remote_image.h"
#include "platform/localization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <utility>

namespace easymarkdown::reader {
namespace {

using document::BlockKind;
using document::InlineStyle;
using document::TextRange;

class PaintCycle {
public:
    explicit PaintCycle(HWND window) noexcept : window_(window) { BeginPaint(window_, &data_); }
    ~PaintCycle() { EndPaint(window_, &data_); }
    PaintCycle(const PaintCycle&) = delete;
    PaintCycle& operator=(const PaintCycle&) = delete;
    [[nodiscard]] const PAINTSTRUCT& data() const noexcept { return data_; }

private:
    HWND window_;
    PAINTSTRUCT data_{};
};

class DrawCycle {
public:
    DrawCycle(ID2D1RenderTarget& target, ID2D1RenderTarget*& current) noexcept : target_(current) {
        target_ = &target;
        target_->BeginDraw();
    }
    ~DrawCycle() { if (target_) target_->EndDraw(); }
    DrawCycle(const DrawCycle&) = delete;
    DrawCycle& operator=(const DrawCycle&) = delete;
    [[nodiscard]] HRESULT finish() noexcept { return std::exchange(target_, nullptr)->EndDraw(); }

private:
    ID2D1RenderTarget*& target_;
};

class HorizontalClip {
public:
    HorizontalClip(ID2D1RenderTarget* target, D2D1_RECT_F bounds, bool enabled, float offset) noexcept
        : target_(enabled ? target : nullptr) {
        if (!target_) return;
        target_->GetTransform(&previous_);
        target_->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
        target_->SetTransform(D2D1::Matrix3x2F::Translation(-offset, 0.0F) * previous_);
    }
    ~HorizontalClip() {
        if (!target_) return;
        target_->SetTransform(previous_);
        target_->PopAxisAlignedClip();
    }
    HorizontalClip(const HorizontalClip&) = delete;
    HorizontalClip& operator=(const HorizontalClip&) = delete;

private:
    ID2D1RenderTarget* target_;
    D2D1_MATRIX_3X2_F previous_{};
};

D2D1_COLOR_F system_color(int index) noexcept {
    const auto rgb = GetSysColor(index);
    return D2D1::ColorF(GetRValue(rgb) / 255.0F, GetGValue(rgb) / 255.0F, GetBValue(rgb) / 255.0F);
}

D2D1_RECT_F move_y(D2D1_RECT_F bounds, float top) noexcept {
    return D2D1::RectF(bounds.left, bounds.top + top, bounds.right, bounds.bottom + top);
}

std::array<D2D1_COLOR_F, 9> text_colors(bool dark, D2D1_COLOR_F link) noexcept {
    return {link,
        D2D1::ColorF(dark ? 0x9CAC91 : 0x516947), // comment
        D2D1::ColorF(dark ? 0xACBEFF : 0x50349A), // keyword
        D2D1::ColorF(dark ? 0xF1A797 : 0x96372A), // string
        D2D1::ColorF(dark ? 0xA3D7BB : 0x216447), // number
        D2D1::ColorF(dark ? 0x9FD9F0 : 0x005978), // property
        D2D1::ColorF(dark ? 0xF4C889 : 0x805112), // markup
        D2D1::ColorF(dark ? 0xAAB4C9 : 0x505971), // punctuation
        D2D1::ColorF(dark ? 0xF3979D : 0x9D2638)}; // error
}

} // namespace

MarkdownReader::Impl::Palette MarkdownReader::Impl::get_colors() const noexcept {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
        && (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0) {
        const auto paper = system_color(COLOR_WINDOW);
        const auto text = system_color(COLOR_WINDOWTEXT);
        return {paper, text, text, text, text, paper, text,
            system_color(COLOR_HIGHLIGHT), text, text, true};
    }
    if (dark_) {
        return {D2D1::ColorF(0x1E2024), D2D1::ColorF(0xE8EBF1), D2D1::ColorF(0xABB4C3),
            D2D1::ColorF(0x6F7B90), D2D1::ColorF(0x454B57), D2D1::ColorF(0x282C33), D2D1::ColorF(0xA5C4FF),
            D2D1::ColorF(0x344D79), D2D1::ColorF(0x514628), D2D1::ColorF(0x604A1F)};
    }
    return {system_color(COLOR_WINDOW), system_color(COLOR_WINDOWTEXT), D2D1::ColorF(0x586274),
        D2D1::ColorF(0x8998AF), D2D1::ColorF(0xCFD6E0), D2D1::ColorF(0xF0F3F7), D2D1::ColorF(0x255792),
        D2D1::ColorF(0xCEDFFC), D2D1::ColorF(0xF8EAC9), D2D1::ColorF(0xFFCD78)};
}

bool MarkdownReader::Impl::ensure_target() {
    if (target_) return true;
    RECT client{};
    GetClientRect(window, &client);
    if (client.right <= 0 || client.bottom <= 0) return false;
    const auto pixels = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
    // Software drawing avoids initializing the graphics driver for a document viewport.
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(), 96.0F * scale_, 96.0F * scale_);
    if (FAILED(factory_->CreateHwndRenderTarget(properties, D2D1::HwndRenderTargetProperties(window, pixels), &target_))) {
        return false;
    }
    if (FAILED(target_->CreateSolidColorBrush(palette_.text, &brush_))) {
        discard_target();
        return false;
    }
    return true;
}

void MarkdownReader::Impl::discard_target() noexcept {
    brush_.Reset();
    for (auto& brush : colored_brushes_) brush.Reset();
    ++brush_generation_;
    target_.Reset();
    release_hidden_images();
    layout_.discard_effects();
}

void MarkdownReader::Impl::paint() {
    const PaintCycle cycle(window);
    const auto fallback = [&] {
        if (!draw_snapshot(cycle.data().hdc)) {
            const auto color = palette_.paper;
            const auto rgb = RGB(std::lround(color.r * 255.0F), std::lround(color.g * 255.0F), std::lround(color.b * 255.0F));
            SetDCBrushColor(cycle.data().hdc, rgb);
            FillRect(cycle.data().hdc, &cycle.data().rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
    };
    if (dormant_position_ && (preview_snapshot_ || !preview_window_visible())) {
        fallback();
        return;
    }
    wake_preview();
    if (!ensure_target()) {
        fallback();
        retry_failed_paint();
        return;
    }
    if (layout_.size() != 0) {
        scroll_ = layout_.prepare(scroll_, height_);
        update_scrollbar();
        update_visible_images();
        for (auto& image : images_) image.visible = false;
    }
    if (wait_for_snapshot_images()) {
        fallback();
        return;
    }
    DrawCycle drawing(*target_.Get(), drawing_target_);
    draw_viewport(GetFocus() == window && anchor_ == caret_);
    if (FAILED(drawing.finish())) {
        discard_target();
        fallback();
        retry_failed_paint();
    } else {
        paint_retries_ = 0;
        preview_snapshot_.reset();
        snapshot_handoff_due_.reset();
        KillTimer(window, preview_redraw_timer_);
        image_visibility_dirty_ = false;
        bool handoff = false;
        for (auto& image : responsive_images_) {
            const auto drawn = std::exchange(image.drawn, {});
            if (!drawn || drawn == image.last_drawn) continue;
            handoff |= static_cast<bool>(image.last_drawn);
            image.last_drawn = drawn;
        }
        if (handoff) {
            prune_image_variants();
            watch_image_budget();
        }
        schedule_animation_timer();
    }
}

void MarkdownReader::Impl::draw_viewport(bool show_caret) {
    drawing_target_->Clear(palette_.paper);
    if (layout_.size() == 0) return;
    const auto first = layout_.unit_at(scroll_);
    auto last = first;
    for (; last < layout_.size() && layout_.top(last) < scroll_ + height_; ++last) {
        static_cast<void>(layout_.measure(last));
    }
    for (auto index = first; index < last; ++index) {
        draw_unit(index, layout_.measure(index), static_cast<float>(layout_.top(index) - scroll_));
    }
    if (show_caret) {
        const auto caret_unit = layout_.unit_for(caret_);
        if (caret_unit >= first && caret_unit < last) {
            std::uint32_t table{};
            const auto caret = caret_xy(caret_, &table);
            const float y = caret.y + static_cast<float>(layout_.top(caret_unit) - scroll_);
            const auto& area = layout_.measure(caret_unit);
            const auto clip = layout_.horizontal_geometry(caret_unit, area, table);
            if (caret.x >= clip.left && caret.x <= clip.right) {
                fill(D2D1::RectF(caret.x, y + 2.0F, caret.x + 1.0F, y + 20.0F), palette_.text);
            }
        }
    }
}

std::optional<MarkdownReader::Impl::PreviewSnapshot> MarkdownReader::Impl::capture_viewport() {
    if (width_ <= 0 || height_ <= 0 || !ensure_target()) return {};
    const auto source = target_->GetPixelSize();
    const auto longest = std::max(source.width, source.height);
    if (!longest) return {};
    const auto factor = std::min(1.0, static_cast<double>(preview_snapshot_edge) / longest);
    const auto fit = [factor](UINT32 edge) { return static_cast<UINT32>(std::max(1L, std::lround(edge * factor))); };
    const auto pixels = D2D1::SizeU(fit(source.width), fit(source.height));
    const auto size = D2D1::SizeF(width_, height_);
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> surface;
    if (FAILED(target_->CreateCompatibleRenderTarget(&size, &pixels, &format, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_GDI_COMPATIBLE,
            &surface))) return {};
    for (auto& image : images_) image.visible = false;
    DrawCycle drawing(*surface.Get(), drawing_target_);
    draw_viewport(false);
    auto snapshot = ReaderSnapshot::copy(*surface.Get());
    if (FAILED(drawing.finish()) || !snapshot) return {};
    PreviewSnapshot result{std::move(*snapshot), {}};
    for (const auto& image : images_) {
        if (image.visible && image.bitmap) result.visible_images.push_back(image.request);
    }
    return result;
}

bool MarkdownReader::Impl::draw_snapshot(HDC destination) const noexcept {
    RECT client{};
    return preview_snapshot_ && GetClientRect(window, &client) && preview_snapshot_->bitmap.draw(destination, client);
}

bool MarkdownReader::Impl::wait_for_snapshot_images() noexcept {
    if (!preview_snapshot_ || !snapshot_handoff_due_) return false;
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(*snapshot_handoff_due_ - std::chrono::steady_clock::now());
    if (remaining.count() <= 0) return false;
    const bool pending = std::ranges::any_of(preview_snapshot_->visible_images, [this](const auto& request) {
        return std::ranges::any_of(wanted_images_, [&](const auto& wanted) {
            const bool same_picture = wanted == request || (wanted.viewport && request.viewport && wanted.reference == request.reference);
            return same_picture && !image_resource(wanted.reference, wanted.viewport);
        });
    });
    return pending && SetTimer(window, preview_redraw_timer_, static_cast<UINT>(remaining.count()), nullptr) != 0;
}

void MarkdownReader::Impl::retry_failed_paint() noexcept {
    constexpr unsigned maximum_retries = 3;
    if (paint_retries_ >= maximum_retries || !preview_window_visible()) return;
    ++paint_retries_;
    SetTimer(window, preview_redraw_timer_, 100, nullptr);
}

void MarkdownReader::Impl::draw_unit(std::size_t unit, const UnitLayout& layout, float top) {
    const auto& flow = layout_.flow(unit);
    const auto& block = model.blocks[flow.block];
    const auto right = layout.x + layout.width;
    const auto bounds = D2D1::RectF(layout.x, top, right, top + layout.body_height);
    if (block.kind == BlockKind::separator) {
        fill(D2D1::RectF(bounds.left, top + 8.0F, bounds.right, top + 9.0F), palette_.border);
        return;
    }
    if (block.quoted) {
        fill(D2D1::RectF(layout.x - 11.0F, top, layout.x - 8.0F, top + layout.body_height), palette_.stripe);
    }
    if (block.kind == BlockKind::code) {
        fill(bounds, palette_.surface);
        fill(D2D1::RectF(bounds.left, bounds.top, bounds.left + 1.0F, bounds.bottom), palette_.border);
        fill(D2D1::RectF(bounds.right - 1.0F, bounds.top, bounds.right, bounds.bottom), palette_.border);
        if (flow.first) fill(D2D1::RectF(bounds.left, bounds.top, bounds.right, bounds.top + 1.0F), palette_.border);
        if (flow.last) fill(D2D1::RectF(bounds.left, bounds.bottom - 1.0F, bounds.right, bounds.bottom), palette_.border);
    }
    if (block.kind == BlockKind::heading && block.level == 2 && flow.last) {
        fill(D2D1::RectF(bounds.left, bounds.bottom + 4.0F, bounds.right, bounds.bottom + 5.0F), palette_.border);
    }
    if (flow.first && !block.marker.empty()) {
        draw_label(block.marker, D2D1::RectF(std::max(0.0F, layout.x - 30.0F), top + 2.0F, layout.x, top + 31.0F), palette_.muted);
    }
    if (flow.first && block.disclosure != document::no_disclosure) draw_disclosure(block.disclosure, disclosure_button(layout), top);
    if (layout.copy_button.right > layout.copy_button.left) {
        const auto button = move_y(layout.copy_button, top);
        const bool focused = focused_action_ && focused_action_->kind == ActionKind::code && focused_action_->position.block == flow.block;
        stroke(button, focused ? palette_.text : palette_.border);
        const std::wstring_view text = platform::tr(copied_block_ == flow.block && copied_inline_ == no_current_match ? L"已复制" : L"复制");
        draw_label(text, D2D1::RectF(button.left + 7.0F, button.top + 4.0F, button.right - 3.0F, button.bottom), palette_.muted);
    }
    if (block.kind == BlockKind::table_row) draw_table_cells(unit, layout, top);
    draw_flow_content(unit, layout, top);
}

void MarkdownReader::Impl::draw_table_cells(std::size_t unit, const UnitLayout& area, float top) {
    for (const auto& cell : area.table_cells) {
        const auto cell_top = top + cell.top;
        const auto cell_bottom = top + cell.bottom;
        if (cell_top >= height_ || cell_bottom <= 0) continue;
        const auto view = layout_.horizontal_geometry(unit, area, cell.table);
        if (view.left >= view.right || cell.right - view.offset <= view.left || cell.left - view.offset >= view.right) continue;
        const HorizontalClip clip(drawing_target_, D2D1::RectF(view.left, cell_top, view.right, cell_bottom),
            view.offset != 0 || cell.nested || layout_.horizontal_range(unit) > 0.0F, view.offset);
        if (cell.header) fill(D2D1::RectF(cell.left, cell_top, cell.right, cell_bottom), palette_.surface);
        fill(D2D1::RectF(cell.left, cell_top, cell.left + 1.0F, cell_bottom), palette_.border);
        fill(D2D1::RectF(cell.right - 1.0F, cell_top, cell.right, cell_bottom), palette_.border);
        if (!cell.continued) fill(D2D1::RectF(cell.left, cell_top, cell.right, cell_top + 1.0F), palette_.border);
        if (!cell.continues) fill(D2D1::RectF(cell.left, cell_bottom - 1.0F, cell.right, cell_bottom), palette_.border);
    }
}

void MarkdownReader::Impl::draw_flow_content(std::size_t unit, const UnitLayout& layout, float top) {
    const auto block = layout_.flow(unit).block;
    const auto bottom = top + layout.body_height;
    const bool outer_clips = layout_.horizontal_range(unit) > 0.0F;
    for (const auto& item : layout.disclosures) {
        if (top + item.bounds.top >= height_ || top + item.bounds.bottom <= 0) continue;
        const auto view = layout_.horizontal_geometry(unit, layout, item.table);
        if (view.left >= view.right || item.bounds.right - view.offset <= view.left || item.bounds.left - view.offset >= view.right) continue;
        const HorizontalClip clip(drawing_target_, D2D1::RectF(view.left, top, view.right, bottom), true, view.offset);
        draw_disclosure(item.id, item.bounds, top);
    }
    for (const auto& run : layout.runs) {
        if (top + run.y >= height_ || top + run.y + run.height + 22.0F <= 0.0F) continue;
        const auto view = layout_.horizontal_geometry(unit, layout, run.table);
        if (view.left >= view.right || run.x + run.width - view.offset <= view.left || run.x - view.offset >= view.right) continue;
        const HorizontalClip clip(drawing_target_, D2D1::RectF(view.left, top, view.right, bottom),
            outer_clips || run.table != document::no_table, view.offset);
        if (!run.highlights.empty()) {
            const auto color = palette_.high_contrast ? palette_.text : D2D1::ColorF(dark_ ? 0x625326 : 0xFFF0A0);
            for (const auto& highlight : run.highlights) {
                const auto start = run.start + highlight.startPosition;
                draw_highlight(run, {{block, start}, {block, start + highlight.length}}, block, top, color);
            }
        }
        draw_matches(run, block, top);
        draw_text(run, top, palette_.text);
        draw_inline_copy(run, block, top);
    }
    for (const auto& image : layout.images) {
        if (top + image.bounds.top >= height_ || top + image.bounds.bottom <= 0) continue;
        const auto view = layout_.horizontal_geometry(unit, layout, image.table);
        if (view.left >= view.right || image.bounds.right - view.offset <= view.left || image.bounds.left - view.offset >= view.right) continue;
        const HorizontalClip clip(drawing_target_, D2D1::RectF(view.left, top, view.right, bottom),
            outer_clips || image.table != document::no_table, view.offset);
        auto* resource = drawable_image(image, block);
        if (resource) {
            auto bitmap = image.bounds;
            bitmap.right = bitmap.left + image.bitmap_size.width;
            bitmap.bottom = bitmap.top + image.bitmap_size.height;
            const auto rect = move_y(bitmap, top);
            drawing_target_->DrawBitmap(resource->bitmap.Get(), rect, 1.0F, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            resource->visible = true;
        }
        draw_image_feedback(image, block, top, resource != nullptr);
    }
}

D2D1_RECT_F MarkdownReader::Impl::disclosure_button(const UnitLayout& layout) noexcept {
    return D2D1::RectF(std::max(0.0F, layout.x - 20.0F), 0.0F, layout.x, 24.0F);
}

void MarkdownReader::Impl::draw_disclosure(std::uint32_t id, D2D1_RECT_F bounds, float top) {
    bounds = move_y(bounds, top);
    if (bounds.bottom <= 0.0F || bounds.top >= height_) return;
    if (focused_action_ && focused_action_->kind == ActionKind::disclosure && focused_action_->span == id) {
        stroke(bounds, palette_.text);
    }
    const bool expanded = expanded_disclosures_[id];
    draw_label(expanded ? L"▾" : L"▸", D2D1::RectF(bounds.left + 4.0F, bounds.top + 1.0F, bounds.right, bounds.bottom), palette_.text);
}

const MarkdownReader::Impl::ImageResource* MarkdownReader::Impl::image_resource(std::wstring_view reference, SvgViewport viewport) const noexcept {
    const auto item = std::ranges::find_if(images_, [&](const auto& image) {
        return image.request.reference == reference && image.request.viewport == viewport;
    });
    return item == images_.end() ? nullptr : &*item;
}

MarkdownReader::Impl::ImageResource* MarkdownReader::Impl::drawable_image(const ImagePlacement& image, std::size_t block) noexcept {
    const ImageOccurrence occurrence{block, image.span};
    const auto placement = image.viewport
        ? std::ranges::lower_bound(responsive_images_, occurrence, {}, &ResponsiveImage::occurrence)
        : responsive_images_.end();
    const bool tracked = placement != responsive_images_.end() && placement->occurrence == occurrence;
    ImageResource* previous = nullptr;
    for (auto& resource : images_) {
        if (resource.request.reference != image.reference) continue;
        if (resource.request.viewport == image.viewport) {
            if (!resource.bitmap) return nullptr;
            if (tracked && drawing_target_ == target_.Get()) placement->drawn = image.viewport;
            return &resource;
        }
        if (tracked && placement->last_drawn &&
            resource.request.viewport == placement->last_drawn && resource.bitmap) previous = &resource;
    }
    return previous;
}

bool MarkdownReader::Impl::has_image_action(std::wstring_view reference) const noexcept {
    const auto kind = original_image_source(reference);
    return kind == OriginalImageSource::remote || (kind == OriginalImageSource::local && !source_path_.empty());
}

D2D1_RECT_F MarkdownReader::Impl::image_action_bounds(const ImagePlacement& image) const noexcept {
    constexpr float width = 100.0F;
    constexpr float margin = 6.0F;
    constexpr float height = 24.0F;
    const float right = std::max(image.bounds.left, image.bounds.right - margin);
    if (image.bounds.right - image.bounds.left < 225.0F) {
        const auto left = image.bounds.left + margin;
        return D2D1::RectF(left, image.bounds.top + 32.0F, std::min(right, left + width), image.bounds.top + 32.0F + height);
    }
    return D2D1::RectF(right - width, image.bounds.top + 20.0F, right, image.bounds.top + 20.0F + height);
}

void MarkdownReader::Impl::draw_image_feedback(const ImagePlacement& image, std::size_t block, float top, bool displayed) {
    const bool focused = focused_action_ && focused_action_->kind == ActionKind::original_image &&
        focused_action_->position.block == block && focused_action_->span == image.span;
    if (displayed && !focused) return;
    const auto bounds = move_y(image.bounds, top);
    if (focused && displayed) stroke(bounds, palette_.link);
    if (!displayed) {
        fill(bounds, palette_.surface);
        stroke(bounds, palette_.border);
    }
    const auto action = move_y(image_action_bounds(image), top);
    const bool can_open = has_image_action(image.reference) && action.right - action.left >= 44.0F;
    if (!displayed) {
        const auto* resource = image_resource(image.reference, image.viewport);
        PCWSTR label = L"图片不可用";
        if (is_remote_image_reference(image.reference) && !remote_images_allowed_) label = L"远程图片未加载";
        else if (resource && resource->deferred_bytes != 0) label = L"图片暂缓加载";
        else if (!resource && (has_image_action(image.reference) || is_data_image_reference(image.reference))) {
            const bool requested = std::ranges::any_of(wanted_images_, [&](const auto& request) {
                return request.reference == image.reference && request.viewport == image.viewport;
            });
            label = requested ? L"正在加载图片…" : L"图片暂缓加载";
        }
        const bool stacked = image.bounds.right - image.bounds.left < 225.0F;
        draw_label(platform::tr(label), D2D1::RectF(bounds.left + 9.0F, bounds.top + (stacked ? 8.0F : 24.0F),
            can_open && !stacked ? action.left - 4.0F : bounds.right - 5.0F, bounds.bottom), palette_.muted);
    }
    if (can_open) {
        fill(action, palette_.surface);
        stroke(action, focused ? palette_.text : palette_.border);
        draw_label(platform::tr(L"查看原图"), D2D1::RectF(action.left + 6.0F, action.top + 4.0F, action.right - 3.0F,
            action.bottom), palette_.link);
    }
}

void MarkdownReader::Impl::draw_text(const TextRunLayout& run, float top, D2D1_COLOR_F color) {
    if (!run.text) return;
    if (!run.colors.empty() && run.brush_generation != brush_generation_) {
        const auto colors = text_colors(dark_, palette_.link);
        for (const auto& effect : run.colors) {
            auto& effect_brush = colored_brushes_[effect.color];
            if (!effect_brush && !palette_.high_contrast) {
                target_->CreateSolidColorBrush(colors[effect.color], &effect_brush);
            }
            run.text->SetDrawingEffect(palette_.high_contrast ? nullptr : effect_brush.Get(), effect.range);
        }
        run.brush_generation = brush_generation_;
    }
    brush_->SetColor(color);
    const auto origin = D2D1::Point2F(run.x, top + run.y);
    const auto clip = D2D1::RectF(run.x, top + run.y, run.x + run.width, top + run.y + run.height);
    drawing_target_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
    drawing_target_->DrawTextLayout(origin, run.text.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    drawing_target_->PopAxisAlignedClip();
}

void MarkdownReader::Impl::draw_matches(const TextRunLayout& run, std::size_t block, float top) {
    const auto first = std::lower_bound(matches_.begin(), matches_.end(), document::TextPosition{block, run.start},
        [](const auto& range, const auto& position) { return range.end <= position; });
    for (auto found = first; found != matches_.end() && found->start < document::TextPosition{block, run.end}; ++found) {
        const auto index = static_cast<std::size_t>(found - matches_.begin());
        draw_highlight(run, *found, block, top, index == current_match_ ? palette_.current : palette_.match);
    }
    if (anchor_ != caret_) {
        draw_highlight(run, {std::min(anchor_, caret_), std::max(anchor_, caret_)}, block, top, palette_.selection);
    }
    if (focused_action_ && focused_action_->kind == ActionKind::link && focused_action_->position.block == block) {
        const auto start = focused_action_->position;
        const auto& link = model.blocks[block].spans[focused_action_->span];
        draw_highlight(run, {start, {block, start.offset + link.length}}, block, top, palette_.selection);
    }
}

D2D1_RECT_F MarkdownReader::Impl::inline_copy_bounds(const TextRunLayout& run, const document::InlineSpan& span) const {
    if (!run.text || span.start < run.start || span.start >= run.end) return {};
    const auto end = std::min(span.start + span.length, run.end);
    float x{}, y{};
    DWRITE_HIT_TEST_METRICS metrics{};
    if (FAILED(run.text->HitTestTextPosition(static_cast<UINT32>(end - run.start - 1), TRUE, &x, &y, &metrics))) return {};
    constexpr float width = 55.0F;
    const float right = run.x + run.width;
    const float limit = std::max(run.x, right - width - 2.0F);
    const float left = std::clamp(run.x + x + 3.0F, run.x, limit);
    const float top = run.y + y;
    return D2D1::RectF(left, top, std::min(right, left + width), top + 22.0F);
}

void MarkdownReader::Impl::draw_inline_copy(const TextRunLayout& run, std::size_t block, float top) {
    const auto is_inline = [block](const std::optional<Action>& action) {
        return action && action->kind == ActionKind::inline_code && action->position.block == block;
    };
    const Action* action = is_inline(focused_action_) ? &*focused_action_ : (is_inline(hovered_action_) ? &*hovered_action_ : nullptr);
    if (!action) return;
    const auto button = move_y(inline_copy_bounds(run, model.blocks[block].spans[action->span]), top);
    if (button.right <= button.left) return;
    fill(button, palette_.surface);
    stroke(button, is_inline(focused_action_) ? palette_.text : palette_.border);
    const auto* text = platform::tr(copied_block_ == block && copied_inline_ == action->span ? L"已复制" : L"复制");
    draw_label(text, D2D1::RectF(button.left + 7.0F, button.top + 2.0F, button.right - 3.0F, button.bottom), palette_.muted);
}

void MarkdownReader::Impl::draw_highlight(const TextRunLayout& run, TextRange range, std::size_t block,
    float top, D2D1_COLOR_F color) {
    if (!run.text || block < range.start.block || block > range.end.block) return;
    const auto start = std::max(run.start, block == range.start.block ? range.start.offset : 0);
    const auto end = std::min(run.end, block == range.end.block ? range.end.offset : run.end);
    if (start >= end) return;
    UINT32 needed{};
    std::array<DWRITE_HIT_TEST_METRICS, 12> local{};
    const auto collect = [&](DWRITE_HIT_TEST_METRICS* data, UINT32 size) {
        return run.text->HitTestTextRange(static_cast<UINT32>(start - run.start), static_cast<UINT32>(end - start),
            run.x, top + run.y, data, size, &needed);
    };
    const HRESULT status = collect(local.data(), static_cast<UINT32>(local.size()));
    std::vector<DWRITE_HIT_TEST_METRICS> extra;
    if (status == E_NOT_SUFFICIENT_BUFFER) {
        extra.resize(needed);
        if (FAILED(collect(extra.data(), needed))) return;
    } else if (FAILED(status)) {
        return;
    }
    const auto* metrics = extra.empty() ? local.data() : extra.data();
    for (std::size_t index = 0; index < needed; ++index) {
        const auto& part = metrics[index];
        const auto bounds = D2D1::RectF(part.left, part.top, part.left + std::max(2.0F, part.width), part.top + part.height);
        if (palette_.high_contrast) {
            stroke(bounds, color);
        } else {
            fill(bounds, color);
        }
    }
}

void MarkdownReader::Impl::draw_label(std::wstring_view label, const D2D1_RECT_F& bounds, D2D1_COLOR_F color) {
    brush_->SetColor(color);
    drawing_target_->DrawText(label.data(), static_cast<UINT32>(label.size()), layout_.ui_text(), bounds, brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void MarkdownReader::Impl::fill(D2D1_RECT_F bounds, D2D1_COLOR_F color) noexcept {
    brush_->SetColor(color);
    drawing_target_->FillRectangle(bounds, brush_.Get());
}

void MarkdownReader::Impl::stroke(D2D1_RECT_F bounds, D2D1_COLOR_F color) noexcept {
    brush_->SetColor(color);
    drawing_target_->DrawRectangle(bounds, brush_.Get());
}

std::vector<ImageRequest> MarkdownReader::Impl::visible_image_requests(std::vector<ResponsiveImage>& responsive) const {
    struct Candidate { std::wstring_view reference; SvgViewport viewport; double distance; ImageOccurrence occurrence; };
    constexpr double prefetch = 100.0;
    const auto bottom = scroll_ + height_;
    const auto first = layout_.unit_at(std::max(0.0, scroll_ - prefetch));
    std::vector<Candidate> candidates;
    for (auto index = first; index < layout_.size() && layout_.top(index) < bottom + prefetch; ++index) {
        const auto* unit = layout_.cached(index);
        if (!unit) continue;
        const auto top = layout_.top(index);
        for (const auto& image : unit->images) {
            if (image.reference.empty() || (!remote_images_allowed_ && is_remote_image_reference(image.reference))) continue;
            const auto view = layout_.horizontal_geometry(index, *unit, image.table);
            const auto parent_hidden = std::max(0.0F, view.left - view.right);
            const auto distance = std::max({0.0, scroll_ - (top + image.bounds.bottom), top + image.bounds.top - bottom,
                static_cast<double>(view.left - image.bounds.right + view.offset),
                static_cast<double>(image.bounds.left - view.offset - view.right), static_cast<double>(parent_hidden)});
            if (distance <= prefetch) candidates.push_back({image.reference, image.viewport, distance, {layout_.flow(index).block, image.span}});
        }
    }
    std::ranges::stable_sort(candidates, {}, &Candidate::distance);
    std::vector<ImageRequest> needed;
    for (const auto& candidate : candidates) {
        const auto already_requested = std::ranges::any_of(needed, [&](const auto& request) {
            return request.reference == candidate.reference && request.viewport == candidate.viewport;
        });
        if (!already_requested && needed.size() == local_image_cache_entries) continue;
        if (!already_requested) needed.push_back({std::wstring(candidate.reference), candidate.viewport});
        if (candidate.viewport) responsive.push_back({candidate.occurrence, candidate.reference, candidate.viewport, {}, {}});
    }
    std::ranges::sort(responsive, {}, &ResponsiveImage::occurrence);
    auto prior = responsive_images_.begin();
    for (auto& item : responsive) {
        prior = std::ranges::lower_bound(prior, responsive_images_.end(), item.occurrence, {}, &ResponsiveImage::occurrence);
        if (prior != responsive_images_.end() && prior->occurrence == item.occurrence) item.last_drawn = prior->last_drawn;
    }
    return needed;
}

void MarkdownReader::Impl::update_visible_images() {
    if (!image_window_visible()) {
        release_hidden_images();
        return;
    }
    if (!is_full() || source_path_.empty() || layout_.size() == 0) return;
    std::vector<ResponsiveImage> responsive;
    auto needed = visible_image_requests(responsive);
    if (needed == wanted_images_ && responsive == responsive_images_ && !image_requests_dirty_) return;
    wanted_images_ = std::move(needed);
    responsive_images_ = std::move(responsive);
    prune_image_variants();
    queue_missing_images();
    image_requests_dirty_ = false;
    watch_image_budget();
}

void MarkdownReader::Impl::prune_image_variants() {
    std::vector<std::pair<std::wstring_view, SvgViewport>> previous;
    for (const auto& placement : responsive_images_) {
        if (!placement.last_drawn || placement.last_drawn == placement.requested) continue;
        const auto* replacement = image_resource(placement.reference, placement.requested);
        if (replacement && !replacement->bitmap) continue;
        const auto old = std::pair{placement.reference, placement.last_drawn};
        if (!std::ranges::contains(previous, old)) previous.push_back(old);
    }
    std::erase_if(images_, [&](const auto& image) {
        if (std::ranges::contains(wanted_images_, image.request)) return false;
        // Drop old bitmaps after presentation, or when a deferred replacement needs their budget.
        return !image.bitmap || !std::ranges::contains(previous,
            std::pair{std::wstring_view(image.request.reference), image.request.viewport});
    });
}

void MarkdownReader::Impl::refresh_svg_media() noexcept {
    BOOL animations = TRUE;
    const bool reduce_motion = SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) && !animations;
    const SvgMedia media{dark_, reduce_motion};
    if (svg_media_ == media) return;
    svg_media_ = media;
    // Pending pixels were decoded under the previous preferences. Keep raster bitmaps
    // and the known image geometry while the visible SVGs are decoded again.
    if (decode_queue_) decode_queue_->set_svg_media(media);
    if (std::erase_if(images_, [](const auto& image) { return image.svg_source; })) image_requests_dirty_ = true;
    invalidate_image_visibility();
    invalidate_snapshot();
}

void MarkdownReader::Impl::queue_missing_images() {
    auto needed = wanted_images_;
    std::erase_if(needed, [&](const auto& request) {
        return image_resource(request.reference, request.viewport) != nullptr;
    });
    if (!decode_queue_ && !needed.empty()) {
        decode_queue_ = std::make_unique<ImageDecodeQueue>(window, image_ready, image_cache_, document_window_);
        decode_queue_->set_svg_media(svg_media_);
    }
    if (decode_queue_) decode_queue_->replace_requests(source_path_, std::move(needed), remote_images_allowed_);
}

void MarkdownReader::Impl::commit_images() {
    if (!decode_queue_ || !target_) return;
    if (!image_window_visible()) {
        release_hidden_images();
        return;
    }
    const auto anchor = layout_.anchor_at(scroll_);
    bool updated = false;
    bool received = false;
    bool requests_changed = false;
    for (auto& completed : decode_queue_->take_completed()) {
        if (!std::ranges::contains(wanted_images_, completed.request)
            || image_resource(completed.request.reference, completed.request.viewport)) {
            continue;
        }
        if (const auto intrinsic = completed.responsive_intrinsic_size; intrinsic) {
            layout_.set_image_size(completed.request.reference, D2D1::SizeF(intrinsic.width, intrinsic.height), true);
            if (!completed.request.viewport) {
                updated = true;
                requests_changed = true;
                continue;
            }
        } else if (completed.request.viewport && completed.image) {
            // The source can be replaced while hidden. A newly ordinary image is shared again.
            const auto [width, height] = completed.image->layout_size();
            layout_.set_image_size(completed.request.reference, D2D1::SizeF(width, height));
            completed.request.viewport = {};
            updated = requests_changed = true;
            if (image_resource(completed.request.reference, {})) continue;
        }
        ImageResource resource{{}, std::move(completed.request), {}, {}, false, completed.deferred_bytes, completed.svg_source};
        if (auto& image = completed.image) {
            const auto size = D2D1::SizeU(image->width, image->height);
            const auto pixels = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            const auto properties = D2D1::BitmapProperties(pixels, 96.0F, 96.0F);
            if (SUCCEEDED(target_->CreateBitmap(size, image->pixels.data(), image->stride(), properties, &resource.bitmap))) {
                if (!resource.request.viewport) {
                    const auto [width, height] = image->layout_size();
                    layout_.set_image_size(resource.request.reference, D2D1::SizeF(width, height));
                }
                resource.reservation = std::move(completed.reservation);
                if (auto& animation = completed.animation) {
                    const auto duration = animation->poster_duration;
                    const auto reuse_poster = animation->repeat_count && !animation->loop_point;
                    resource.animation = ImageResource::Animation{std::move(*animation), GifPlaybackClock(duration),
                        reuse_poster ? std::move(image) : std::nullopt};
                }
                updated = true;
            }
        }
        images_.push_back(std::move(resource));
        received = true;
    }
    if (received) {
        if (!requests_changed) prune_image_variants();
        watch_image_budget();
    }
    if (updated) change_scroll(layout_.offset_of(anchor), true);
    else if (received) InvalidateRect(window, nullptr, FALSE);
    if (requests_changed) image_requests_dirty_ = true;
}

void MarkdownReader::Impl::watch_image_budget() {
    std::size_t smallest{};
    for (const auto& resource : images_) {
        const auto bytes = resource.deferred_bytes;
        if (bytes != 0 && (smallest == 0 || bytes < smallest)) smallest = bytes;
    }
    image_cache_.watch(window, document_window_, smallest);
}

void MarkdownReader::Impl::retry_deferred_images() {
    if (!image_window_visible()) {
        release_hidden_images();
        return;
    }
    if (std::erase_if(images_, [this](const auto& image) {
        return image.deferred_bytes != 0 && image_cache_.can_reserve(document_window_, image.deferred_bytes);
    }) != 0) {
        queue_missing_images();
        InvalidateRect(window, nullptr, FALSE);
    }
    watch_image_budget();
}

void MarkdownReader::Impl::release_hidden_images() noexcept {
    invalidate_image_visibility();
    image_requests_dirty_ = false;
    image_cache_.unwatch(window);
    if (decode_queue_) decode_queue_->clear();
    wanted_images_.clear();
    responsive_images_.clear();
    images_.clear();
}

void MarkdownReader::Impl::set_images_suspended(bool suspended) noexcept {
    if (images_suspended_ != suspended) {
        images_suspended_ = suspended;
        refresh_visibility();
    }
}

void MarkdownReader::Impl::refresh_visibility() noexcept {
    if (image_window_visible()) {
        invalidate_image_visibility();
        InvalidateRect(window, nullptr, FALSE);
    } else {
        release_hidden_images();
    }
}

void MarkdownReader::Impl::invalidate_image_visibility() noexcept {
    image_visibility_dirty_ = true;
    cancel_animation_timer();
}

void MarkdownReader::Impl::cancel_animation_timer() noexcept {
    if (animation_timer_due_ && window) KillTimer(window, animation_timer_);
    animation_timer_due_.reset();
}

bool MarkdownReader::Impl::image_window_visible() const noexcept {
    return !dormant_position_ && !images_suspended_ && preview_window_visible();
}

void MarkdownReader::Impl::schedule_animation_timer() noexcept {
    const bool visible = !image_visibility_dirty_ && image_window_visible();
    const auto now = GifPlaybackClock::Clock::now();
    std::optional<GifPlaybackClock::TimePoint> next;
    for (auto& image : images_) {
        if (!image.animation) continue;
        auto& clock = image.animation->clock;
        clock.set_visible(visible && image.visible, now);
        const auto deadline = clock.deadline();
        if (deadline && (!next || *deadline < *next)) next = deadline;
    }
    if (next == animation_timer_due_) return;
    cancel_animation_timer();
    if (!next) return;
    const auto delay = std::chrono::ceil<std::chrono::milliseconds>(*next - now);
    const auto bounded = std::clamp<std::int64_t>(delay.count(), USER_TIMER_MINIMUM, USER_TIMER_MAXIMUM);
    if (SetTimer(window, animation_timer_, static_cast<UINT>(bounded), nullptr) != 0) animation_timer_due_ = next;
}

void MarkdownReader::Impl::animate_images() {
    cancel_animation_timer();
    if (!image_window_visible()) {
        release_hidden_images();
        return;
    }
    if (image_visibility_dirty_) return;
    const auto now = GifPlaybackClock::Clock::now();
    bool updated = false;
    for (auto& image : images_) {
        if (image.animation && image.visible) updated |= advance_image_animation(image, now);
    }
    if (updated) InvalidateRect(window, nullptr, FALSE);
    schedule_animation_timer();
}

bool MarkdownReader::Impl::advance_image_animation(ImageResource& image, GifPlaybackClock::TimePoint now) noexcept {
    auto& playback = *image.animation;
    bool updated = false;
    // Apply overdue deltas in sequence and bound the amount of work in a timer callback.
    constexpr unsigned maximum_steps = 4;
    for (unsigned index = 0; index < maximum_steps; ++index) {
        const auto step = playback.clock.advance(playback.sequence, now);
        if (step.kind == GifStepKind::wait) break;
        HRESULT status = S_OK;
        if (step.kind == GifStepKind::patch || step.kind == GifStepKind::loop) {
            const auto& frame = step.kind == GifStepKind::loop ? playback.sequence.loop_point->restart : playback.sequence.frames[step.patch];
            if (!frame.pixels.empty()) {
                const D2D1_RECT_U area{frame.left, frame.top, frame.left + frame.width, frame.top + frame.height};
                status = image.bitmap->CopyFromMemory(&area, frame.pixels.data(), frame.stride());
                updated |= SUCCEEDED(status);
            }
        } else if (step.kind == GifStepKind::poster && playback.loop_poster) {
            const auto& poster = *playback.loop_poster;
            status = image.bitmap->CopyFromMemory(nullptr, poster.pixels.data(), poster.stride());
            updated |= SUCCEEDED(status);
        }
        if (step.kind == GifStepKind::complete || FAILED(status)) {
            const auto size = image.bitmap->GetPixelSize();
            const auto bitmap_bytes = static_cast<std::size_t>(size.width) * size.height * 4u;
            image.animation.reset();
            image.reservation.shrink_to(bitmap_bytes);
            break;
        }
    }
    return updated;
}

} // namespace easymarkdown::reader
