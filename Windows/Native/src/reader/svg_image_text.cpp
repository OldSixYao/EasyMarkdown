#include "reader/svg_image_text.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace easymarkdown::reader::svg {
namespace {

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

constexpr std::wstring_view whitespace = L" \t\r\n";
constexpr float layout_edge = 1'048'576;
constexpr float maximum_font_size = 960;

constexpr wchar_t ascii_lower(wchar_t value) noexcept {
    return value >= L'A' && value <= L'Z' ? value + (L'a' - L'A') : value;
}

std::wstring_view attribute(const Attributes& attributes, std::wstring_view key) noexcept {
    const auto found = attributes.find(key);
    return found == attributes.end() ? std::wstring_view{} : std::wstring_view(found->second);
}

bool has_font(IDWriteFontCollection* fonts, const std::wstring& name) noexcept {
    UINT32 index{};
    BOOL exists{};
    return fonts && SUCCEEDED(fonts->FindFamilyName(name.c_str(), &index, &exists)) && exists;
}

std::wstring font_name(std::wstring_view requested, IDWriteFontCollection* fonts) {
    while (!requested.empty()) {
        const auto comma = requested.find(L',');
        auto name = trim(requested.substr(0, comma));
        if (name.size() >= 2 && (name.front() == L'\'' || name.front() == L'"') && name.front() == name.back()) {
            name = trim(name.substr(1, name.size() - 2));
        }
        auto family = std::wstring(name);
        if (has_font(fonts, family)) return family;
        std::ranges::transform(family, family.begin(), ascii_lower);
        if (family == L"serif") return L"Times New Roman";
        if (family == L"sans-serif" || family == L"system-ui") return L"Segoe UI";
        if (family == L"monospace") return L"Consolas";
        if (family == L"cursive") return L"Segoe Script";
        requested.remove_prefix(comma == requested.npos ? requested.size() : comma + 1);
    }
    return L"Times New Roman";
}

const ComPtr<IDWriteFactory>& text_factory() noexcept {
    static const auto factory = [] {
        ComPtr<IDWriteFactory> result;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(result.GetAddressOf()));
        return result;
    }();
    return factory;
}

ComPtr<IDWriteTextLayout> make_layout(IDWriteFactory& factory, std::wstring_view text, const TextStyle& style) {
    ComPtr<IDWriteFontCollection> fonts;
    factory.GetSystemFontCollection(&fonts);
    const auto family = font_name(style.families, fonts.Get());
    const auto font_style = style.italic ? DWRITE_FONT_STYLE_ITALIC :
        style.oblique ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_NORMAL;
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(factory.CreateTextFormat(family.c_str(), fonts.Get(), static_cast<DWRITE_FONT_WEIGHT>(style.weight),
            font_style, DWRITE_FONT_STRETCH_NORMAL, style.size, L"", &format)) ||
        FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(format->SetReadingDirection(style.right_to_left ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT :
            DWRITE_READING_DIRECTION_LEFT_TO_RIGHT)) ||
        FAILED(format->SetTextAlignment(style.right_to_left ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING))) {
        return {};
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory.CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), layout_edge,
            layout_edge, &layout))) return {};
    return layout;
}

class OutlineSink : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDWriteGeometrySink> {
public:
    OutlineSink(std::wstring& path, float x, float y) : path_(path), x_(x), y_(y) {}

    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) noexcept override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) noexcept override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F start, D2D1_FIGURE_BEGIN) noexcept override { command(L'M', {start}); }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 count) noexcept override {
        for (UINT32 index = 0; index < count && !failed_; ++index) command(L'L', {points[index]});
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* segments, UINT32 count) noexcept override {
        for (UINT32 index = 0; index < count && !failed_; ++index) {
            const auto& segment = segments[index];
            command(L'C', {segment.point1, segment.point2, segment.point3});
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) noexcept override {
        if (end == D2D1_FIGURE_END_CLOSED) command(L'Z', {});
    }
    HRESULT STDMETHODCALLTYPE Close() noexcept override { return failed_ ? E_FAIL : S_OK; }

private:
    bool coordinate(float value) {
        if (!std::isfinite(value) || std::abs(value) > layout_edge) return false;
        std::array<char, 32> digits{};
        const auto written = std::to_chars(digits.data(), digits.data() + digits.size(), value,
            std::chars_format::fixed, 3);
        if (written.ec != std::errc{}) return false;
        path_.append(digits.data(), written.ptr);
        path_.push_back(L' ');
        return true;
    }

    void command(wchar_t code, std::initializer_list<D2D1_POINT_2F> points) noexcept {
        if (failed_) return;
        try {
            path_.push_back(code);
            for (const auto& point : points) {
                if (!coordinate(point.x + x_) || !coordinate(point.y + y_)) {
                    failed_ = true;
                    return;
                }
            }
            failed_ = path_.size() > maximum_text_path_units;
        } catch (...) {
            failed_ = true;
        }
    }

    std::wstring& path_;
    float x_;
    float y_;
    bool failed_{};
};

class TextRenderer : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDWriteTextRenderer> {
public:
    explicit TextRenderer(std::wstring& path) : path_(path) {}

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) noexcept override {
        *disabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) noexcept override {
        *transform = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixels) noexcept override {
        *pixels = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE,
        const DWRITE_GLYPH_RUN* glyphs, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) noexcept override {
        const auto sink = Make<OutlineSink>(path_, x, y);
        if (!sink) return E_OUTOFMEMORY;
        const auto status = glyphs->fontFace->GetGlyphRunOutline(glyphs->fontEmSize, glyphs->glyphIndices,
            glyphs->glyphAdvances, glyphs->glyphOffsets, glyphs->glyphCount, glyphs->isSideways,
            (glyphs->bidiLevel & 1u) != 0, sink.Get());
        return FAILED(status) ? status : sink->Close();
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) noexcept override {
        return E_NOTIMPL;
    }

private:
    std::wstring& path_;
};

} // namespace

bool SvgText::append(std::wstring_view source, std::size_t span) {
    if (source.size() > maximum_text_group_units - units_) return false;
    units_ += source.size();
    if (runs.empty() || runs.back().span != span) {
        if (runs.size() >= maximum_text_spans) return false;
        runs.push_back({{}, span});
    }
    auto& last = runs.back().content;
    for (const auto unit : source) {
        const bool previous_space = !last.empty() ? last.back() == L' ' : runs.size() > 1 &&
            !runs[runs.size() - 2].content.empty() && runs[runs.size() - 2].content.back() == L' ';
        if (whitespace.contains(unit)) {
            if (has_text_ && !previous_space) last.push_back(L' ');
        } else {
            last.push_back(unit);
            has_text_ = true;
        }
    }
    if (last.empty()) runs.pop_back();
    return true;
}

void SvgText::finish() noexcept {
    if (!runs.empty() && runs.back().content.ends_with(L' ')) {
        runs.back().content.pop_back();
        if (runs.back().content.empty()) runs.pop_back();
    }
}

std::optional<TextStyle> inherit_text_style(const TextStyle& inherited, const Attributes& attributes) {
    auto result = inherited;
    const auto families = attribute(attributes, L"font-family");
    if (!families.empty() && families != L"inherit") result.families = families;
    const auto size = attribute(attributes, L"font-size");
    if (!size.empty() && size != L"inherit") {
        const auto computed = text_length(size, inherited.size);
        if (!computed || *computed < 0.5f || *computed > maximum_font_size) return std::nullopt;
        result.size = *computed;
    }
    const auto weight = attribute(attributes, L"font-weight");
    if (weight == L"normal") result.weight = 400;
    else if (weight == L"bold") result.weight = 700;
    else if (weight == L"bolder") result.weight = inherited.weight < 400 ? 400 : inherited.weight < 700 ? 700 : 900;
    else if (weight == L"lighter") result.weight = inherited.weight <= 400 ? 100 : inherited.weight <= 700 ? 400 : 700;
    else if (weight.size() == 3) result.weight = static_cast<unsigned>(weight[0] - L'0') * 100;
    const auto posture = attribute(attributes, L"font-style");
    if (!posture.empty() && posture != L"inherit") {
        result.italic = posture == L"italic";
        result.oblique = posture == L"oblique";
    }
    const auto anchor = attribute(attributes, L"text-anchor");
    if (anchor == L"start") result.anchor = TextStyle::Anchor::start;
    if (anchor == L"middle") result.anchor = TextStyle::Anchor::middle;
    if (anchor == L"end") result.anchor = TextStyle::Anchor::end;
    const auto direction = attribute(attributes, L"direction");
    if (direction == L"ltr" || direction == L"rtl") result.right_to_left = direction == L"rtl";
    return result;
}

std::optional<TextOutline> outline_text(std::wstring_view text, const TextStyle& style) {
    const auto& factory = text_factory();
    if (!factory) return std::nullopt;
    const auto layout = make_layout(*factory.Get(), text, style);
    DWRITE_TEXT_METRICS metrics{};
    DWRITE_LINE_METRICS line{};
    UINT32 lines{};
    if (!layout || FAILED(layout->GetMetrics(&metrics)) ||
        FAILED(layout->GetLineMetrics(&line, 1, &lines)) || lines != 1) return std::nullopt;
    TextOutline result{.advance = metrics.widthIncludingTrailingWhitespace};
    const auto renderer = Make<TextRenderer>(result.path);
    if (!renderer || FAILED(layout->Draw(nullptr, renderer.Get(), 0.0f, -line.baseline))) return std::nullopt;
    return result;
}

} // namespace easymarkdown::reader::svg
