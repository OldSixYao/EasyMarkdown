#include "reader/reader_automation_impl.h"

#include <algorithm>
#include <utility>

namespace easymarkdown::reader::automation {
namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

bool valid(TextUnit unit) noexcept {
    return unit >= TextUnit_Character && unit <= TextUnit_Document;
}

bool valid(TextPatternRangeEndpoint endpoint) noexcept {
    return endpoint == TextPatternRangeEndpoint_Start || endpoint == TextPatternRangeEndpoint_End;
}

std::size_t at(OffsetRange range, TextPatternRangeEndpoint endpoint) noexcept {
    return endpoint == TextPatternRangeEndpoint_Start ? range.start : range.end;
}

class TextRangeProvider final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ITextRangeProvider, FtmBase> {
public:
    TextRangeProvider(std::shared_ptr<State> state, IRawElementProviderSimple* owner, OffsetRange range)
        : state_(std::move(state)), owner_(owner), range_(range), revision_(state_->revision()) {
        state_->remember_range(this, range_, revision_);
    }

    ~TextRangeProvider() override { state_->forget_range(this); }

    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider* other, BOOL* result) noexcept override;
    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint endpoint, ITextRangeProvider* other,
        TextPatternRangeEndpoint peer, int* result) noexcept override;
    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) noexcept override;
    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID id, VARIANT value, BOOL backward,
        ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE FindText(BSTR query, BOOL backward, BOOL ignore_case, ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID id, VARIANT* result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetText(int maximum_length, BSTR* result) noexcept override;
    HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int* result) noexcept override;
    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint endpoint, TextUnit unit,
        int count, int* result) noexcept override;
    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint endpoint, ITextRangeProvider* other,
        TextPatternRangeEndpoint peer) noexcept override;
    HRESULT STDMETHODCALLTYPE Select() noexcept override;
    HRESULT STDMETHODCALLTYPE AddToSelection() noexcept override;
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() noexcept override;
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL align_top) noexcept override;
    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY** result) noexcept override;

private:
    [[nodiscard]] bool current() const noexcept { return state_->window() && revision_ == state_->revision(); }

    template <class Operation>
    HRESULT invoke(Operation&& operation) noexcept {
        return state_->invoke([&] { return current() ? operation() : unavailable(); });
    }

    void set(TextPatternRangeEndpoint endpoint, std::size_t value) noexcept;
    std::shared_ptr<State> state_;
    ComPtr<IRawElementProviderSimple> owner_;
    OffsetRange range_;
    const std::uint64_t revision_;
};

HRESULT TextRangeProvider::Clone(ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return invoke([&] { return make_text_range(state_, owner_.Get(), range_, result); });
}

HRESULT TextRangeProvider::Compare(ITextRangeProvider* other, BOOL* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    if (!other) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        const auto target = state_->lookup_range(other);
        *result = target && range_ == *target ? TRUE : FALSE;
        return S_OK;
    });
}

HRESULT TextRangeProvider::CompareEndpoints(TextPatternRangeEndpoint endpoint, ITextRangeProvider* other,
    TextPatternRangeEndpoint peer, int* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    if (!valid(endpoint) || !valid(peer) || !other) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        const auto target = state_->lookup_range(other);
        if (!target) {
            return E_INVALIDARG;
        }
        const auto left = at(range_, endpoint);
        const auto right = at(*target, peer);
        *result = left < right ? -1 : left != right;
        return S_OK;
    });
}

HRESULT TextRangeProvider::ExpandToEnclosingUnit(TextUnit unit) noexcept {
    if (!valid(unit)) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        range_ = state_->text().enclosing(range_.start, unit);
        return S_OK;
    });
}

HRESULT TextRangeProvider::FindAttribute(TEXTATTRIBUTEID id, VARIANT value, BOOL backward,
    ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    if (!current()) {
        return unavailable();
    }
    if (id == UIA_StyleIdAttributeId && value.vt == VT_I4) {
        return invoke([&] {
            const auto match = state_->text().find_style(range_, value.lVal, backward != FALSE);
            return match ? make_text_range(state_, owner_.Get(), *match, result) : S_OK;
        });
    }
    return id == UIA_IsReadOnlyAttributeId && value.vt == VT_BOOL && value.boolVal == VARIANT_TRUE ? Clone(result) : S_OK;
}

HRESULT TextRangeProvider::FindText(BSTR query, BOOL backward, BOOL ignore_case, ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    const auto length = SysStringLen(query);
    if (!length) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        if (length > range_.end - range_.start) {
            return S_OK;
        }
        const auto text = state_->text().copy(range_);
        const auto found = FindStringOrdinal(backward ? FIND_FROMEND : FIND_FROMSTART, text.data(),
            static_cast<int>(text.size()), query, static_cast<int>(length), ignore_case);
        if (found < 0) {
            return S_OK;
        }
        const auto start = range_.start + static_cast<std::size_t>(found);
        return make_text_range(state_, owner_.Get(), {start, start + length}, result);
    });
}

HRESULT TextRangeProvider::GetAttributeValue(TEXTATTRIBUTEID id, VARIANT* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    VariantInit(result);
    if (!current()) {
        return unavailable();
    }
    if (id == UIA_IsReadOnlyAttributeId) {
        result->vt = VT_BOOL;
        result->boolVal = VARIANT_TRUE;
        return S_OK;
    }
    if (id == UIA_StyleIdAttributeId) {
        return invoke([&] {
            if (const auto style = state_->text().style(range_)) {
                result->vt = VT_I4;
                result->lVal = *style;
                return S_OK;
            }
            const auto mixed = UiaGetReservedMixedAttributeValue(&result->punkVal);
            if (SUCCEEDED(mixed)) {
                result->vt = VT_UNKNOWN;
            }
            return mixed;
        });
    }
    const auto value = UiaGetReservedNotSupportedValue(&result->punkVal);
    if (SUCCEEDED(value)) {
        result->vt = VT_UNKNOWN;
    }
    return value;
}

HRESULT TextRangeProvider::GetBoundingRectangles(SAFEARRAY** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return invoke([&] {
        const auto& bounds = state_->callbacks().bounds;
        const auto rectangles = bounds ? bounds(state_->text().positions(range_)) : std::vector<AutomationRectangle>{};
        auto* array = SafeArrayCreateVector(VT_R8, 0, static_cast<ULONG>(rectangles.size() * 4));
        if (!array) {
            return E_OUTOFMEMORY;
        }
        if (rectangles.empty()) {
            *result = array;
            return S_OK;
        }
        double* values{};
        const auto entered = SafeArrayAccessData(array, reinterpret_cast<void**>(&values));
        if (FAILED(entered)) {
            SafeArrayDestroy(array);
            return entered;
        }
        for (const auto& rectangle : rectangles) {
            *values++ = rectangle.left;
            *values++ = rectangle.top;
            *values++ = rectangle.width;
            *values++ = rectangle.height;
        }
        SafeArrayUnaccessData(array);
        *result = array;
        return S_OK;
    });
}

HRESULT TextRangeProvider::GetEnclosingElement(IRawElementProviderSimple** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return current() ? owner_.CopyTo(result) : unavailable();
}

HRESULT TextRangeProvider::GetText(int maximum_length, BSTR* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    if (maximum_length < -1) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        auto selected = range_;
        if (maximum_length >= 0) {
            selected.end = std::min(range_.end, range_.start + static_cast<std::size_t>(maximum_length));
        }
        auto text = state_->text().copy(selected);
        if (selected.end < range_.end && !text.empty() && IS_HIGH_SURROGATE(text.back())) {
            text.pop_back();
        }
        *result = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
        return *result ? S_OK : E_OUTOFMEMORY;
    });
}

HRESULT TextRangeProvider::Move(TextUnit unit, int count, int* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    if (!valid(unit)) {
        return E_INVALIDARG;
    }
    *result = 0;
    return invoke([&] {
        if (!count) {
            return S_OK;
        }
        auto& index = state_->text();
        const bool degenerate = range_.start == range_.end;
        const auto start = degenerate ? range_.start : index.enclosing(range_.start, unit).start;
        auto next = index.advance(start, unit, count, *result);
        if (!degenerate && *result > 0 && next == index.size()) {
            --*result;
            next = index.enclosing(next, unit).start;
        }
        range_ = degenerate ? OffsetRange{next, next} : index.enclosing(next, unit);
        return S_OK;
    });
}

void TextRangeProvider::set(TextPatternRangeEndpoint endpoint, std::size_t value) noexcept {
    if (endpoint == TextPatternRangeEndpoint_Start) {
        range_ = {value, std::max(value, range_.end)};
    } else {
        range_ = {std::min(value, range_.start), value};
    }
}

HRESULT TextRangeProvider::MoveEndpointByUnit(TextPatternRangeEndpoint endpoint, TextUnit unit,
    int count, int* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    if (!valid(endpoint) || !valid(unit)) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        const auto future = state_->text().advance(at(range_, endpoint), unit, count, *result);
        set(endpoint, future);
        return S_OK;
    });
}

HRESULT TextRangeProvider::MoveEndpointByRange(TextPatternRangeEndpoint endpoint, ITextRangeProvider* other,
    TextPatternRangeEndpoint peer) noexcept {
    if (!valid(endpoint) || !valid(peer) || !other) {
        return E_INVALIDARG;
    }
    return invoke([&] {
        const auto target = state_->lookup_range(other);
        if (!target) {
            return E_INVALIDARG;
        }
        set(endpoint, at(*target, peer));
        return S_OK;
    });
}

HRESULT TextRangeProvider::Select() noexcept {
    return invoke([&] {
        const auto& select = state_->callbacks().select;
        if (!select) {
            return static_cast<HRESULT>(UIA_E_INVALIDOPERATION);
        }
        select(state_->text().positions(range_));
        return S_OK;
    });
}

HRESULT TextRangeProvider::AddToSelection() noexcept {
    return current() ? static_cast<HRESULT>(UIA_E_INVALIDOPERATION) : unavailable();
}

HRESULT TextRangeProvider::RemoveFromSelection() noexcept {
    return current() ? static_cast<HRESULT>(UIA_E_INVALIDOPERATION) : unavailable();
}

HRESULT TextRangeProvider::ScrollIntoView(BOOL align_top) noexcept {
    return invoke([&] {
        const auto& scroll = state_->callbacks().scroll_to;
        if (!scroll) {
            return E_NOTIMPL;
        }
        const auto offset = align_top || range_.start == range_.end ? range_.start : range_.end - 1;
        scroll(state_->text().position(offset), align_top != FALSE);
        return S_OK;
    });
}

HRESULT TextRangeProvider::GetChildren(SAFEARRAY** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return invoke([&] {
        const auto selected = state_->text().positions(range_);
        std::vector<std::uint32_t> children;
        for (const auto& child : state_->disclosures()) {
            if (selected.start <= child.summary.start && child.summary.end <= selected.end) children.push_back(child.id);
        }
        auto* array = SafeArrayCreateVector(VT_UNKNOWN, 0, static_cast<ULONG>(children.size()));
        if (!array) return E_OUTOFMEMORY;
        for (LONG index = 0; index < static_cast<LONG>(children.size()); ++index) {
            const auto child = make_disclosure_provider(state_, owner_.Get(), children[index]);
            const auto stored = child ? SafeArrayPutElement(array, &index, static_cast<IUnknown*>(child.Get())) : E_OUTOFMEMORY;
            if (FAILED(stored)) {
                SafeArrayDestroy(array);
                return stored;
            }
        }
        *result = array;
        return S_OK;
    });
}

} // namespace

HRESULT make_text_range(std::shared_ptr<State> state, IRawElementProviderSimple* owner, OffsetRange range,
    ITextRangeProvider** result) noexcept {
    try {
        auto provider = Make<TextRangeProvider>(std::move(state), owner, range);
        if (!provider) {
            return E_OUTOFMEMORY;
        }
        *result = provider.Detach();
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

} // namespace easymarkdown::reader::automation
