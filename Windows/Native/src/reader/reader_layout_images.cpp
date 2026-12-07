#include "reader/reader_layout.h"

#include <wrl/implements.h>

#include <algorithm>

namespace easymarkdown::reader {
namespace {

class ImageSpace final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteInlineObject> {
public:
    explicit ImageSpace(D2D1_SIZE_F size, float font) noexcept
        : metrics_{size.width, size.height, std::min(size.height, size.height * 0.5F + font * 0.25F), FALSE} {}

    HRESULT STDMETHODCALLTYPE Draw(void*, IDWriteTextRenderer*, FLOAT, FLOAT, BOOL, BOOL, IUnknown*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS* metrics) noexcept override {
        if (!metrics) return E_POINTER;
        *metrics = metrics_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS* metrics) noexcept override {
        if (!metrics) return E_POINTER;
        *metrics = {};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION* before, DWRITE_BREAK_CONDITION* after) noexcept override {
        if (!before || !after) return E_POINTER;
        *before = *after = DWRITE_BREAK_CONDITION_CAN_BREAK;
        return S_OK;
    }

private:
    DWRITE_INLINE_OBJECT_METRICS metrics_;
};

D2D1_SIZE_F display_size(const document::InlineSpan& span, D2D1_SIZE_F intrinsic, float available) noexcept {
    constexpr float maximum_image_height = 16'384.0F;
    const auto author_width = static_cast<float>(span.image_width);
    const auto author_height = static_cast<float>(span.image_height);
    const auto width = author_width > 0 ? author_width : (author_height > 0 ? intrinsic.width * author_height / intrinsic.height : intrinsic.width);
    const auto height = author_height > 0 ? author_height : width * intrinsic.height / intrinsic.width;
    const auto factor = std::min({1.0F, available / width, maximum_image_height / height});
    return D2D1::SizeF(width * factor, height * factor);
}

} // namespace

void ReaderLayout::place_images(TextRunLayout& run, const document::MarkdownBlock& block, std::vector<ImagePlacement>& images) const {
    const auto initial = images.size();
    bool has_inline_objects = false;
    for (std::size_t index = 0; index < block.spans.size(); ++index) {
        const auto& span = block.spans[index];
        if (span.style != document::InlineStyle::image || span.start >= run.end || span.start + span.length <= run.start) continue;
        const auto known = image_sizes_.find(span.target);
        if (!image_feedback_ && known == image_sizes_.end()) continue;
        const bool first = span.start >= run.start;
        D2D1_SIZE_F bitmap{};
        if (first && known != image_sizes_.end() && known->second.intrinsic.width > 0 && known->second.intrinsic.height > 0) {
            bitmap = display_size(span, known->second.intrinsic, run.width);
        }
        const auto size = !first ? D2D1::SizeF() : bitmap.width > 0 ? bitmap : D2D1::SizeF(std::min(300.0F, run.width), 64.0F);
        auto space = Microsoft::WRL::Make<ImageSpace>(size, font_size(block));
        const auto start = std::max(span.start, run.start);
        const auto end = std::min(span.start + span.length, run.end);
        if (!space || FAILED(run.text->SetInlineObject(space.Get(), {static_cast<UINT32>(start - run.start), static_cast<UINT32>(end - start)}))) continue;
        has_inline_objects = true;
        if (first) {
            const auto viewport = known != image_sizes_.end() && known->second.viewport_dependent
                ? SvgViewport{bitmap.width, bitmap.height} : SvgViewport{};
            images.push_back({span.target, D2D1::RectF(0, 0, size.width, size.height), index, bitmap, run.table, viewport});
        }
    }
    if (!has_inline_objects) return;
    // Natural line spacing accounts for the inline object's height and baseline.
    run.text->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_DEFAULT, 0, 0);
    for (auto index = initial; index < images.size(); ++index) {
        auto& image = images[index];
        const auto offset = static_cast<UINT32>(block.spans[image.span].start - run.start);
        DWRITE_HIT_TEST_METRICS hit{};
        float x{}, y{};
        if (SUCCEEDED(run.text->HitTestTextPosition(offset, FALSE, &x, &y, &hit))) {
            const auto width = image.bounds.right;
            const auto height = image.bounds.bottom;
            const auto left = run.x + hit.left;
            const auto top = run.y + hit.top + std::max(0.0F, (hit.height - height) * 0.5F);
            image.bounds = D2D1::RectF(left, top, left + width, top + height);
        }
    }
}

} // namespace easymarkdown::reader
