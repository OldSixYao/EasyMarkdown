#include "platform/document_fonts.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <utility>

namespace easymarkdown::platform {
namespace {

using Microsoft::WRL::ComPtr;

ComPtr<IDWriteFontCollection> system_fonts(bool check_for_updates) noexcept {
    ComPtr<IUnknown> shared;
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFontCollection> collection;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &shared)) &&
        SUCCEEDED(shared.As(&factory))) {
        factory->GetSystemFontCollection(&collection, check_for_updates);
    }
    return collection;
}

std::wstring family_name(IDWriteLocalizedStrings& names, const wchar_t* locale, bool first_if_missing = false) {
    UINT32 index{};
    BOOL exists{};
    if (FAILED(names.FindLocaleName(locale, &index, &exists)) || !exists) {
        if (!first_if_missing) return {};
        index = 0;
    }
    UINT32 length{};
    if (FAILED(names.GetStringLength(index, &length)) || length == 0 || length > maximum_document_font_family) return {};
    std::wstring name(length + 1, L'\0');
    if (FAILED(names.GetString(index, name.data(), length + 1))) return {};
    name.resize(length);
    return valid_document_font_family(name) ? name : std::wstring{};
}

} // namespace

std::vector<DocumentFontFamily> system_document_fonts(const wchar_t* locale) {
    const auto collection = system_fonts(true);
    if (!collection) return {};
    const auto count = collection->GetFontFamilyCount();
    std::vector<DocumentFontFamily> fonts;
    fonts.reserve(count);
    for (UINT32 index = 0; index < count; ++index) {
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(collection->GetFontFamily(index, &family)) || FAILED(family->GetFamilyNames(&names))) continue;
        auto canonical = family_name(*names.Get(), L"en-us", true);
        if (canonical.empty()) continue;
        auto label = family_name(*names.Get(), locale);
        if (label.empty()) label = canonical;
        fonts.push_back({std::move(canonical), std::move(label)});
    }
    std::ranges::sort(fonts, {}, &DocumentFontFamily::label);
    return fonts;
}

bool document_font_available(const std::wstring& family) noexcept {
    if (family.empty() || !valid_document_font_family(family)) return false;
    const auto collection = system_fonts(false);
    UINT32 index{};
    BOOL exists{};
    return collection && SUCCEEDED(collection->FindFamilyName(family.c_str(), &index, &exists)) && exists;
}

} // namespace easymarkdown::platform
