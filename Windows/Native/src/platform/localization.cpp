#include "platform/localization.h"
#include "platform/preferences.h"

#include <algorithm>
#include <array>
#include <atomic>

namespace easymarkdown::platform {
namespace {

struct Translation {
    std::wstring_view source;
    std::wstring_view traditional;
    std::wstring_view english;
};

consteval auto make_catalogue() {
    auto entries = std::to_array<Translation>({
#include "platform/localization_catalogue.inc"
    });
    std::ranges::sort(entries, {}, &Translation::source);
    return entries;
}

constexpr auto catalogue = make_catalogue();

constexpr int field_at(std::wstring_view text, std::size_t offset) noexcept {
    if (text.size() - offset < 3 || text[offset] != L'{' || text[offset + 2] != L'}') {
        return -1;
    }
    const auto digit = text[offset + 1];
    return digit >= L'0' && digit <= L'9' ? digit - L'0' : -1;
}

constexpr auto count_fields(std::wstring_view text) noexcept {
    std::array<unsigned, 10> fields{};
    for (std::size_t offset = 0; offset < text.size(); ++offset) {
        if (const int field = field_at(text, offset); field >= 0) {
            ++fields[static_cast<std::size_t>(field)];
            offset += 2;
        }
    }
    return fields;
}

consteval bool validate_catalogue() {
    std::wstring_view previous;
    for (const auto& entry : catalogue) {
        if (entry.source <= previous || entry.traditional.empty() || entry.english.empty()) {
            return false;
        }
        const auto fields = count_fields(entry.source);
        if (fields != count_fields(entry.traditional) || fields != count_fields(entry.english)) {
            return false;
        }
        previous = entry.source;
    }
    return true;
}

static_assert(validate_catalogue());
constinit std::atomic<AppLanguage> language{AppLanguage::simplified_chinese};

} // namespace

void set_ui_language(AppLanguage resolved) noexcept {
    language.store(resolved, std::memory_order_relaxed);
}

std::wstring_view tr(std::wstring_view source) noexcept {
    const auto selected = language.load(std::memory_order_relaxed);
    if (selected != AppLanguage::traditional_chinese && selected != AppLanguage::english) {
        return source;
    }
    const auto entry = std::ranges::lower_bound(catalogue, source, {}, &Translation::source);
    if (entry == catalogue.end() || entry->source != source) {
        return source;
    }
    return selected == AppLanguage::traditional_chinese ? entry->traditional : entry->english;
}

const wchar_t* tr(const wchar_t* source) noexcept {
    return source ? tr(std::wstring_view{source}).data() : nullptr;
}

std::wstring tr_format(std::wstring_view source, std::initializer_list<std::wstring_view> values) {
    const auto translated = tr(source);
    std::wstring output;
    output.reserve(translated.size());
    for (std::size_t offset = 0; offset < translated.size(); ++offset) {
        const int field = field_at(translated, offset);
        if (field >= 0 && static_cast<std::size_t>(field) < values.size()) {
            output.append(values.begin()[field]);
            offset += 2;
        } else {
            output.push_back(translated[offset]);
        }
    }
    return output;
}

} // namespace easymarkdown::platform
