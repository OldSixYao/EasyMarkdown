#include "reader/reader_automation_impl.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <span>
#include <utility>

namespace easymarkdown::reader::automation {
namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

class Provider final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IRawElementProviderSimple,
    IRawElementProviderFragment, IRawElementProviderFragmentRoot, ITextProvider, FtmBase> {
public:
    explicit Provider(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id, IUnknown** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple* child, ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint point, ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider** result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(SupportedTextSelection* result) noexcept override;
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** result) noexcept override;
    HRESULT STDMETHODCALLTYPE SetFocus() noexcept override;
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** result) noexcept override;
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** result) noexcept override;
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** result) noexcept override;

private:
    [[nodiscard]] HRESULT range_array(std::span<const document::TextRange> ranges, SAFEARRAY** result);
    [[nodiscard]] HRESULT read_property(PROPERTYID id, VARIANT& result) noexcept;
    [[nodiscard]] HRESULT fragment(std::uint32_t id, IRawElementProviderFragment** result) noexcept;

    std::shared_ptr<State> state_;
};

HRESULT Provider::get_ProviderOptions(ProviderOptions* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
    return state_->window() ? S_OK : unavailable();
}

HRESULT Provider::GetPatternProvider(PATTERNID id, IUnknown** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    if (!state_->window()) {
        return unavailable();
    }
    return id == UIA_TextPatternId ? QueryInterface(__uuidof(ITextProvider), reinterpret_cast<void**>(result)) : S_OK;
}

HRESULT Provider::GetPropertyValue(PROPERTYID id, VARIANT* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    VariantInit(result);
    return state_->invoke([&] { return read_property(id, *result); });
}

HRESULT Provider::read_property(PROPERTYID id, VARIANT& result) noexcept {
    const auto assign_string = [&](PCWSTR value) {
        result.bstrVal = SysAllocString(value);
        if (!result.bstrVal) {
            return E_OUTOFMEMORY;
        }
        result.vt = VT_BSTR;
        return S_OK;
    };
    const auto assign_flag = [&](bool value) {
        result.vt = VT_BOOL;
        result.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    };
    switch (id) {
    case UIA_NamePropertyId: {
        wchar_t name[128]{};
        GetWindowTextW(state_->window(), name, 128);
        return assign_string(name[0] ? name : L"EasyMarkdown");
    }
    case UIA_AutomationIdPropertyId: return assign_string(L"MarkdownReader");
    case UIA_ControlTypePropertyId:
        result.vt = VT_I4;
        result.lVal = UIA_DocumentControlTypeId;
        return S_OK;
    case UIA_IsTextPatternAvailablePropertyId:
    case UIA_IsContentElementPropertyId:
    case UIA_IsControlElementPropertyId: return assign_flag(true);
    case UIA_IsEnabledPropertyId:
    case UIA_IsKeyboardFocusablePropertyId: return assign_flag(IsWindowEnabled(state_->window()) != FALSE);
    case UIA_HasKeyboardFocusPropertyId: return assign_flag(::GetFocus() == state_->window() &&
        (!state_->callbacks().focused_disclosure || state_->callbacks().focused_disclosure() == document::no_disclosure));
    default: return S_OK;
    }
}

HRESULT Provider::get_HostRawElementProvider(IRawElementProviderSimple** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return state_->invoke([&] { return UiaHostProviderFromHwnd(state_->window(), result); });
}

HRESULT Provider::range_array(std::span<const document::TextRange> ranges, SAFEARRAY** result) {
    auto& text = state_->text();
    std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> array(
        SafeArrayCreateVector(VT_UNKNOWN, 0, static_cast<ULONG>(ranges.size())), &SafeArrayDestroy);
    if (!array) return E_OUTOFMEMORY;
    for (LONG index = 0; index < static_cast<LONG>(ranges.size()); ++index) {
        ComPtr<ITextRangeProvider> provider;
        const auto status = make_text_range(state_, this, text.offsets(ranges[index]), &provider);
        if (FAILED(status)) return status;
        const auto stored = SafeArrayPutElement(array.get(), &index, static_cast<IUnknown*>(provider.Get()));
        if (FAILED(stored)) return stored;
    }
    *result = array.release();
    return S_OK;
}

HRESULT Provider::GetSelection(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        const auto& callback = state_->callbacks().selection;
        const auto selection = callback ? callback() : document::TextRange{};
        return range_array({&selection, 1}, result);
    });
}

HRESULT Provider::GetVisibleRanges(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        const auto& callback = state_->callbacks().visible_ranges;
        const auto ranges = callback ? callback() : std::vector<document::TextRange>{};
        return range_array(ranges, result);
    });
}

HRESULT Provider::RangeFromChild(IRawElementProviderSimple* child, ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    const auto id = disclosure_provider_id(child, state_->window());
    return state_->invoke([&] {
        const auto* item = id ? state_->disclosure(*id) : nullptr;
        return item ? make_text_range(state_, this, state_->text().offsets(item->summary), result) : E_INVALIDARG;
    });
}

std::optional<POINT> screen_point(double x, double y) noexcept {
    constexpr auto minimum = static_cast<double>(std::numeric_limits<LONG>::min());
    constexpr auto maximum = static_cast<double>(std::numeric_limits<LONG>::max());
    if (!std::isfinite(x) || !std::isfinite(y) || x < minimum || x > maximum || y < minimum || y > maximum) return std::nullopt;
    return POINT{static_cast<LONG>(std::lround(x)), static_cast<LONG>(std::lround(y))};
}

HRESULT Provider::RangeFromPoint(UiaPoint point, ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    const auto rounded = screen_point(point.x, point.y);
    if (!rounded) return E_INVALIDARG;
    return state_->invoke([&] {
        const auto& callback = state_->callbacks().hit_test;
        if (!callback) {
            return E_NOTIMPL;
        }
        const auto offset = state_->text().offset(callback(*rounded));
        return make_text_range(state_, this, {offset, offset}, result);
    });
}

HRESULT Provider::fragment(std::uint32_t id, IRawElementProviderFragment** result) noexcept {
    if (id == document::no_disclosure) return QueryInterface(IID_PPV_ARGS(result));
    const auto child = make_disclosure_provider(state_, this, id);
    return child ? child->QueryInterface(IID_PPV_ARGS(result)) : E_OUTOFMEMORY;
}

HRESULT Provider::Navigate(NavigateDirection direction, IRawElementProviderFragment** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        if (direction != NavigateDirection_FirstChild && direction != NavigateDirection_LastChild) return S_OK;
        const auto& items = state_->disclosures();
        if (items.empty()) return S_OK;
        return fragment(direction == NavigateDirection_FirstChild ? items.front().id : items.back().id, result);
    });
}

HRESULT Provider::GetRuntimeId(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? S_OK : unavailable(); // The window host supplies the root's runtime id.
}

HRESULT Provider::get_BoundingRectangle(UiaRect* result) noexcept {
    if (!result) return E_POINTER;
    *result = {};
    return state_->invoke([&] {
        RECT bounds{};
        if (!GetWindowRect(state_->window(), &bounds)) return unavailable();
        *result = {static_cast<double>(bounds.left), static_cast<double>(bounds.top),
            static_cast<double>(bounds.right - bounds.left), static_cast<double>(bounds.bottom - bounds.top)};
        return S_OK;
    });
}

HRESULT Provider::GetEmbeddedFragmentRoots(SAFEARRAY** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? S_OK : unavailable();
}

HRESULT Provider::SetFocus() noexcept {
    return state_->invoke([&] { ::SetFocus(state_->window()); return S_OK; });
}

HRESULT Provider::get_FragmentRoot(IRawElementProviderFragmentRoot** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->window() ? QueryInterface(IID_PPV_ARGS(result)) : unavailable();
}

HRESULT Provider::ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    const auto rounded = screen_point(x, y);
    if (!rounded) return E_INVALIDARG;
    return state_->invoke([&] {
        RECT bounds{};
        if (!GetWindowRect(state_->window(), &bounds) || !PtInRect(&bounds, *rounded)) return S_OK;
        const auto& callback = state_->callbacks().disclosure_at;
        return fragment(callback ? callback(*rounded) : document::no_disclosure, result);
    });
}

HRESULT Provider::GetFocus(IRawElementProviderFragment** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    return state_->invoke([&] {
        if (::GetFocus() != state_->window()) return S_OK;
        const auto& callback = state_->callbacks().focused_disclosure;
        return fragment(callback ? callback() : document::no_disclosure, result);
    });
}

HRESULT Provider::get_DocumentRange(ITextRangeProvider** result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    *result = nullptr;
    return state_->invoke([&] { return make_text_range(state_, this, {0, state_->text().size()}, result); });
}

HRESULT Provider::get_SupportedTextSelection(SupportedTextSelection* result) noexcept {
    if (!result) {
        return E_POINTER;
    }
    return state_->invoke([&] {
        *result = state_->callbacks().select ? SupportedTextSelection_Single : SupportedTextSelection_None;
        return S_OK;
    });
}

} // namespace

struct State::Request {
    explicit Request(Invocation run) noexcept : operation(run) {}

    std::mutex mutex;
    std::condition_variable completed;
    std::optional<Invocation> operation;
    HRESULT result{unavailable()};
};

State::State(HWND window, ReaderAutomationCallbacks callbacks)
    : window_(window), thread_(GetWindowThreadProcessId(window, nullptr)), callbacks_(std::move(callbacks)) {}

TextIndex& State::text() {
    if (!index_) {
        index_.emplace(callbacks_.model());
    }
    return *index_;
}

const std::vector<DisclosureRange>& State::disclosures() {
    if (!disclosures_) {
        std::vector<DisclosureRange> entries;
        const auto& blocks = callbacks_.model().blocks;
        for (std::size_t index = 0; index < blocks.size(); ++index) {
            const auto& block = blocks[index];
            if (block.disclosure != document::no_disclosure) entries.push_back({block.disclosure, {{index, 0}, {index, block.text.size()}}});
            for (const auto& item : block.cell_disclosures) entries.push_back({item.id, {{index, item.summary}, {index, item.body}}});
        }
        disclosures_.emplace(std::move(entries));
    }
    return *disclosures_;
}

const DisclosureRange* State::disclosure(std::uint32_t id) {
    const auto& items = disclosures();
    const auto found = std::ranges::lower_bound(items, id, {}, &DisclosureRange::id);
    return found != items.end() && found->id == id ? &*found : nullptr;
}

HRESULT State::apply(Invocation operation) noexcept {
    if (!window()) {
        return unavailable();
    }
    try {
        return operation();
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT State::invoke(Invocation operation) noexcept {
    if (GetCurrentThreadId() == thread_) {
        return apply(operation);
    }
    try {
        auto request = std::make_shared<Request>(operation);
        {
            std::scoped_lock lock(mutex_);
            if (!window()) {
                return unavailable();
            }
            pending_.push_back(request);
            if (!PostMessageW(window(), automation_dispatch_message, 0, 0)) {
                pending_.pop_back();
                return unavailable();
            }
        }
        std::unique_lock lock(request->mutex);
        // A timed-out caller can return only after a request has released its output pointers.
        if (!request->completed.wait_for(lock, std::chrono::seconds(3), [&] { return !request->operation; })) {
            request->operation.reset();
            lock.unlock();
            std::scoped_lock queue_lock(mutex_);
            std::erase(pending_, request);
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        return request->result;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

void State::dispatch_pending() noexcept {
    std::vector<std::shared_ptr<Request>> requests;
    {
        std::scoped_lock lock(mutex_);
        requests.swap(pending_);
    }
    for (const auto& request : requests) {
        std::scoped_lock lock(request->mutex);
        if (request->operation) {
            request->result = apply(*request->operation);
            request->operation.reset();
            request->completed.notify_one();
        }
    }
}

void State::remember_range(ITextRangeProvider* range, OffsetRange& offsets, std::uint64_t revision) {
    std::scoped_lock lock(mutex_);
    ranges_.emplace(range, RangeEntry{&offsets, revision});
}

void State::forget_range(ITextRangeProvider* range) noexcept {
    std::scoped_lock lock(mutex_);
    ranges_.erase(range);
}

std::optional<OffsetRange> State::lookup_range(ITextRangeProvider* range) noexcept {
    std::scoped_lock lock(mutex_);
    const auto found = ranges_.find(range);
    return found == ranges_.end() || found->second.revision != revision() ? std::nullopt :
        std::optional<OffsetRange>(*found->second.offsets);
}

void State::disconnect() noexcept {
    window_.store(nullptr);
    dispatch_pending();
    index_.reset();
}

} // namespace easymarkdown::reader::automation

namespace easymarkdown::reader {

class ReaderAutomation::Impl {
public:
    Impl(HWND window, ReaderAutomationCallbacks callbacks)
        : state(std::make_shared<automation::State>(window, std::move(callbacks))) {}

    void raise(EVENTID event) noexcept {
        if (provider && UiaClientsAreListening()) {
            UiaRaiseAutomationEvent(provider.Get(), event);
        }
    }

    std::shared_ptr<automation::State> state;
    Microsoft::WRL::ComPtr<IRawElementProviderSimple> provider;
};

ReaderAutomation::ReaderAutomation(HWND window, ReaderAutomationCallbacks callbacks)
    : impl_(std::make_unique<Impl>(window, std::move(callbacks))) {}

ReaderAutomation::~ReaderAutomation() {
    const auto window = impl_->state->window();
    impl_->state->disconnect();
    if (impl_->provider) {
        UiaReturnRawElementProvider(window, 0, 0, nullptr);
        UiaDisconnectProvider(impl_->provider.Get());
    }
}

LRESULT ReaderAutomation::get_object(WPARAM wparam, LPARAM lparam) noexcept {
    static_assert(automation_root_object == UiaRootObjectId);
    if (static_cast<LONG>(lparam) != automation_root_object || !impl_->state->window()) {
        return 0;
    }
    if (!impl_->provider) {
        impl_->provider = Microsoft::WRL::Make<automation::Provider>(impl_->state);
    }
    return impl_->provider ? UiaReturnRawElementProvider(impl_->state->window(), wparam, lparam,
        impl_->provider.Get()) : 0;
}

void ReaderAutomation::dispatch_pending() noexcept {
    const auto state = impl_->state;
    state->dispatch_pending();
}

void ReaderAutomation::selection_changed() noexcept {
    impl_->raise(UIA_Text_TextSelectionChangedEventId);
}

void ReaderAutomation::text_changed() noexcept {
    impl_->state->reset_text();
    impl_->raise(UIA_Text_TextChangedEventId);
    if (impl_->provider && UiaClientsAreListening()) {
        UiaRaiseStructureChangedEvent(impl_->provider.Get(), StructureChangeType_ChildrenInvalidated, nullptr, 0);
    }
}

void ReaderAutomation::focus_changed() noexcept {
    if (impl_->provider && UiaClientsAreListening() && impl_->state->callbacks().focused_disclosure) {
        const auto id = impl_->state->callbacks().focused_disclosure();
        if (id != document::no_disclosure) {
            const auto child = automation::make_disclosure_provider(impl_->state, impl_->provider.Get(), id);
            if (child) UiaRaiseAutomationEvent(child.Get(), UIA_AutomationFocusChangedEventId);
            return;
        }
    }
    impl_->raise(UIA_AutomationFocusChangedEventId);
}

void ReaderAutomation::disclosure_changed(std::uint32_t id, bool expanded) noexcept {
    if (!impl_->provider || !UiaClientsAreListening()) return;
    const auto child = automation::make_disclosure_provider(impl_->state, impl_->provider.Get(), id);
    if (!child) return;
    VARIANT before{}, after{};
    before.vt = after.vt = VT_I4;
    before.lVal = expanded ? ExpandCollapseState_Collapsed : ExpandCollapseState_Expanded;
    after.lVal = expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed;
    UiaRaiseAutomationPropertyChangedEvent(child.Get(), UIA_ExpandCollapseExpandCollapseStatePropertyId, before, after);
}

} // namespace easymarkdown::reader
