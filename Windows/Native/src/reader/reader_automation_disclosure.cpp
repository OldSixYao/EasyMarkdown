#include "reader/reader_automation_impl.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace easymarkdown::reader::automation {
namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

MIDL_INTERFACE("C1BE0C8B-4F86-40E8-9C49-02C545B1AF78") IDisclosureIdentity : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE identify(HWND* window, std::uint32_t* id) noexcept = 0;
};

class DisclosureProvider final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IRawElementProviderSimple,
    IRawElementProviderFragment, IExpandCollapseProvider, IDisclosureIdentity, FtmBase> {
public:
    DisclosureProvider(std::shared_ptr<State> state, IRawElementProviderSimple* owner, std::uint32_t id) noexcept
        : state_(std::move(state)), owner_(owner), id_(id) {}

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id, IUnknown** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) noexcept override;
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE SetFocus() noexcept override;
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** result) noexcept override;
    HRESULT STDMETHODCALLTYPE Expand() noexcept override { return change_expansion(true); }
    HRESULT STDMETHODCALLTYPE Collapse() noexcept override { return change_expansion(false); }
    HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(ExpandCollapseState* result) noexcept override;
    HRESULT STDMETHODCALLTYPE identify(HWND* window, std::uint32_t* id) noexcept override;

private:
    [[nodiscard]] HRESULT change_expansion(bool expanded) noexcept;
    [[nodiscard]] HRESULT read_property(const DisclosureRange& item, PROPERTYID property, VARIANT& value);
    [[nodiscard]] std::optional<ExpandCollapseState> expansion() const;
    [[nodiscard]] UiaRect bounds(const DisclosureRange& item) const;

    std::shared_ptr<State> state_;
    ComPtr<IRawElementProviderSimple> owner_;
    std::uint32_t id_;
};

HRESULT DisclosureProvider::get_ProviderOptions(ProviderOptions* result) noexcept {
    if (!result) return E_POINTER;
    *result = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
    return state_->window() ? S_OK : unavailable();
}

HRESULT DisclosureProvider::GetPatternProvider(PATTERNID id, IUnknown** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        if (!state_->disclosure(id_)) return unavailable();
        return id == UIA_ExpandCollapsePatternId ? QueryInterface(__uuidof(IExpandCollapseProvider), reinterpret_cast<void**>(result)) : S_OK;
    });
}

HRESULT DisclosureProvider::GetPropertyValue(PROPERTYID id, VARIANT* result) noexcept {
    if (!result) return E_POINTER;
    VariantInit(result);
    return state_->invoke([&] {
        const auto* item = state_->disclosure(id_);
        return item ? read_property(*item, id, *result) : unavailable();
    });
}

HRESULT DisclosureProvider::read_property(const DisclosureRange& item, PROPERTYID property, VARIANT& value) {
    const auto flag = [&](bool enabled) {
        value.vt = VT_BOOL;
        value.boolVal = enabled ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    };
    switch (property) {
    case UIA_NamePropertyId: {
        const auto& model = state_->callbacks().model();
        const auto text = model.selected_text(item.summary, model.mode);
        value.bstrVal = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
        if (!value.bstrVal) return E_OUTOFMEMORY;
        value.vt = VT_BSTR;
        return S_OK;
    }
    case UIA_ControlTypePropertyId:
        value.vt = VT_I4;
        value.lVal = UIA_ButtonControlTypeId;
        return S_OK;
    case UIA_IsExpandCollapsePatternAvailablePropertyId:
    case UIA_IsContentElementPropertyId:
    case UIA_IsControlElementPropertyId: return flag(true);
    case UIA_IsKeyboardFocusablePropertyId:
    case UIA_IsEnabledPropertyId: return flag(IsWindowEnabled(state_->window()) != FALSE);
    case UIA_HasKeyboardFocusPropertyId:
        return flag(state_->callbacks().focused_disclosure && state_->callbacks().focused_disclosure() == id_);
    case UIA_IsOffscreenPropertyId: return flag(bounds(item).width <= 0);
    case UIA_ExpandCollapseExpandCollapseStatePropertyId:
        if (const auto state = expansion()) {
            value.vt = VT_I4;
            value.lVal = *state;
        }
        return S_OK;
    default: return S_OK;
    }
}

HRESULT DisclosureProvider::get_HostRawElementProvider(IRawElementProviderSimple** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? S_OK : unavailable();
}

HRESULT DisclosureProvider::Navigate(NavigateDirection direction, IRawElementProviderFragment** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        const auto& items = state_->disclosures();
        auto found = std::ranges::lower_bound(items, id_, {}, &DisclosureRange::id);
        if (found == items.end() || found->id != id_) return unavailable();
        if (direction == NavigateDirection_Parent) return owner_->QueryInterface(IID_PPV_ARGS(result));
        if (direction == NavigateDirection_NextSibling && std::next(found) != items.end()) ++found;
        else if (direction == NavigateDirection_PreviousSibling && found != items.begin()) --found;
        else return S_OK;
        const auto provider = make_disclosure_provider(state_, owner_.Get(), found->id);
        return provider ? provider->QueryInterface(IID_PPV_ARGS(result)) : E_OUTOFMEMORY;
    });
}

HRESULT DisclosureProvider::GetRuntimeId(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!state_->window()) return unavailable();
    auto* array = SafeArrayCreateVector(VT_I4, 0, 2);
    if (!array) return E_OUTOFMEMORY;
    LONG values[]{UiaAppendRuntimeId, static_cast<LONG>(id_)};
    for (LONG index = 0; index < 2; ++index) {
        if (const auto status = SafeArrayPutElement(array, &index, &values[index]); FAILED(status)) {
            SafeArrayDestroy(array);
            return status;
        }
    }
    *result = array;
    return S_OK;
}

UiaRect DisclosureProvider::bounds(const DisclosureRange& item) const {
    const auto& callback = state_->callbacks().bounds;
    if (!callback) return {};
    const auto parts = callback(item.summary);
    if (parts.empty()) return {};
    auto left = parts.front().left, top = parts.front().top;
    auto right = left, bottom = top;
    for (const auto& part : parts) {
        left = std::min(left, part.left);
        top = std::min(top, part.top);
        right = std::max(right, part.left + part.width);
        bottom = std::max(bottom, part.top + part.height);
    }
    return {left, top, right - left, bottom - top};
}

HRESULT DisclosureProvider::get_BoundingRectangle(UiaRect* result) noexcept {
    if (!result) return E_POINTER;
    *result = {};
    return state_->invoke([&] {
        const auto* item = state_->disclosure(id_);
        if (!item) return unavailable();
        *result = bounds(*item);
        return S_OK;
    });
}

HRESULT DisclosureProvider::GetEmbeddedFragmentRoots(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? S_OK : unavailable();
}

HRESULT DisclosureProvider::SetFocus() noexcept {
    return state_->invoke([&] {
        const auto* item = state_->disclosure(id_);
        if (!item) return unavailable();
        const auto& callback = state_->callbacks().focus_disclosure;
        if (!callback) return E_NOTIMPL;
        callback(id_, item->summary.start);
        return S_OK;
    });
}

HRESULT DisclosureProvider::get_FragmentRoot(IRawElementProviderFragmentRoot** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? owner_->QueryInterface(IID_PPV_ARGS(result)) : unavailable();
}

std::optional<ExpandCollapseState> DisclosureProvider::expansion() const {
    const auto& callback = state_->callbacks().disclosure_expanded;
    const auto open = callback ? callback(id_) : std::nullopt;
    if (!open) return std::nullopt;
    return *open ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed;
}

HRESULT DisclosureProvider::get_ExpandCollapseState(ExpandCollapseState* result) noexcept {
    if (!result) return E_POINTER;
    return state_->invoke([&] {
        if (!state_->disclosure(id_)) return unavailable();
        const auto current = expansion();
        if (!current) return unavailable();
        *result = *current;
        return S_OK;
    });
}

HRESULT DisclosureProvider::change_expansion(bool expanded) noexcept {
    return state_->invoke([&] {
        const auto* item = state_->disclosure(id_);
        if (!item) return unavailable();
        const auto& callback = state_->callbacks().expand_disclosure;
        if (!callback || !IsWindowEnabled(state_->window())) return static_cast<HRESULT>(UIA_E_INVALIDOPERATION);
        return callback(id_, item->summary.start, expanded) ? S_OK : E_FAIL;
    });
}

HRESULT DisclosureProvider::identify(HWND* window, std::uint32_t* id) noexcept {
    if (!window || !id) return E_POINTER;
    *window = state_->window();
    *id = id_;
    return *window ? S_OK : unavailable();
}

} // namespace

ComPtr<IRawElementProviderSimple> make_disclosure_provider(const std::shared_ptr<State>& state,
    IRawElementProviderSimple* owner, std::uint32_t id) noexcept {
    return Make<DisclosureProvider>(state, owner, id);
}

std::optional<std::uint32_t> disclosure_provider_id(IRawElementProviderSimple* provider, HWND window) noexcept {
    ComPtr<IDisclosureIdentity> identity;
    if (!provider || FAILED(provider->QueryInterface(IID_PPV_ARGS(&identity)))) return std::nullopt;
    HWND host{};
    std::uint32_t id{};
    return SUCCEEDED(identity->identify(&host, &id)) && host == window ? std::optional{id} : std::nullopt;
}

} // namespace easymarkdown::reader::automation
