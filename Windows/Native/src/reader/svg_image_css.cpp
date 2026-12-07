#include "reader/svg_image_css.h"

#include <algorithm>
#include <bitset>

namespace easymarkdown::reader::svg {
namespace {

constexpr std::size_t maximum_rules = 128;
constexpr std::size_t maximum_selectors = 256;
constexpr std::size_t maximum_classes = 32;
constexpr std::size_t maximum_selector_classes = 8;
constexpr std::size_t maximum_selector_parts = 4;
constexpr std::size_t maximum_ancestors = 64;
constexpr std::wstring_view whitespace = L" \t\r\n";

bool name_start(wchar_t unit) noexcept {
    return (unit >= L'a' && unit <= L'z') || (unit >= L'A' && unit <= L'Z') || unit == L'_' || unit == L'-' || unit >= 0x80;
}

bool name_unit(wchar_t unit) noexcept { return name_start(unit) || (unit >= L'0' && unit <= L'9'); }

std::wstring_view take_name(std::wstring_view& source) noexcept {
    if (source.empty() || !name_start(source.front())) return {};
    const auto end = std::ranges::find_if_not(source, name_unit);
    const auto length = static_cast<std::size_t>(end - source.begin());
    if (length > 128) return {};
    const auto result = source.substr(0, length);
    source.remove_prefix(length);
    return result;
}

std::optional<std::wstring> strip_comments(std::wstring_view source) {
    std::wstring result;
    result.reserve(source.size());
    while (!source.empty()) {
        const auto comment = source.find(L"/*");
        result.append(source.substr(0, comment));
        if (comment == source.npos) break;
        const auto next = source.find(L"*/", comment + 2);
        if (next == source.npos) return std::nullopt;
        result.push_back(L' ');
        source.remove_prefix(next + 2);
    }
    if (result.find_first_of(L"@\\/") != result.npos) return std::nullopt;
    return result;
}

} // namespace

Classes read_class_names(std::wstring_view text) {
    Classes classes;
    while (!(text = trim(text)).empty() && classes.size() < maximum_classes) {
        const auto end = text.find_first_of(whitespace);
        classes.emplace_back(text.substr(0, end));
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
    }
    return classes;
}

Stylesheet::Rank Stylesheet::CompoundSelector::rank() const noexcept {
    return {static_cast<unsigned>(!id.empty()), static_cast<unsigned>(classes.size()), static_cast<unsigned>(!element.empty())};
}

std::optional<Stylesheet::CompoundSelector> Stylesheet::CompoundSelector::parse(std::wstring_view source) {
    source = trim(source);
    if (source.empty()) return std::nullopt;
    CompoundSelector result;
    if (source.starts_with(L'*')) source.remove_prefix(1);
    else if (source.front() != L'.' && source.front() != L'#') {
        result.element = take_name(source);
        if (result.element.empty()) return std::nullopt;
    }
    while (!source.empty()) {
        const auto kind = source.front();
        if (kind != L'.' && kind != L'#') return std::nullopt;
        source.remove_prefix(1);
        const auto name = take_name(source);
        if (name.empty()) return std::nullopt;
        if (kind == L'#') {
            if (!result.id.empty()) return std::nullopt;
            result.id = name;
        } else {
            if (result.classes.size() >= maximum_selector_classes) return std::nullopt;
            result.classes.emplace_back(name);
        }
    }
    return result;
}

bool Stylesheet::CompoundSelector::matches(const StyleElement& candidate) const noexcept {
    return (element.empty() || element == candidate.tag) && (id.empty() || id == candidate.id) &&
        std::ranges::all_of(classes, [&](const auto& target) { return std::ranges::contains(candidate.classes, target); });
}

std::optional<Stylesheet::Selector> Stylesheet::Selector::parse(std::wstring_view source) {
    constexpr std::wstring_view boundary = L"> \t\r\n";
    source = trim(source);
    Selector result;
    Relation relation = Relation::none;
    for (;;) {
        const auto next = source.find_first_of(boundary);
        auto compound = CompoundSelector::parse(source.substr(0, next));
        if (!compound || result.parts.size() >= maximum_selector_parts) return std::nullopt;
        const auto weight = compound->rank();
        for (std::size_t index = 0; index < weight.size(); ++index) result.rank[index] += weight[index];
        result.parts.push_back({std::move(*compound), relation});
        if (next == source.npos) return result;
        source = trim(source.substr(next));
        const bool direct = source.starts_with(L'>');
        if (direct) source = trim(source.substr(1));
        relation = direct ? Relation::child : Relation::descendant;
    }
}

bool Stylesheet::Selector::matches(const StyleElement& element, std::span<const StyleElement> ancestors) const noexcept {
    if (ancestors.size() > maximum_ancestors || !parts.back().compound.matches(element)) return false;
    if (parts.size() == 1) return true;

    // Propagate viable positions upward in a single bounded scan per selector part.
    std::bitset<maximum_ancestors + 1> possible;
    possible.set(ancestors.size());
    for (std::size_t part = parts.size() - 1; part > 0; --part) {
        if (parts[part].relation_to_previous == Relation::descendant) {
            std::size_t highest = ancestors.size();
            while (highest && !possible.test(highest)) --highest;
            possible.reset();
            for (std::size_t index = 0; index < highest; ++index) possible.set(index);
        } else {
            possible >>= 1;
        }
        for (std::size_t index = 0; index < ancestors.size(); ++index) {
            if (possible.test(index) && !parts[part - 1].compound.matches(ancestors[index])) possible.reset(index);
        }
        if (possible.none()) return false;
    }
    return true;
}

bool Stylesheet::add_rule(std::wstring_view selectors, std::wstring_view source) {
    if (rules_.size() >= maximum_rules || trim(selectors).empty()) return false;
    auto declarations = parse_style_declarations(source);
    if (!declarations) return false;
    Rule rule;
    for (;;) {
        if (++selector_count_ > maximum_selectors) return false;
        const auto comma = selectors.find(L',');
        auto selector = Selector::parse(selectors.substr(0, comma));
        if (!selector) return false;
        rule.selectors.push_back(std::move(*selector));
        if (comma == selectors.npos) break;
        selectors.remove_prefix(comma + 1);
    }
    rule.declarations = std::move(*declarations);
    rules_.push_back(std::move(rule));
    return true;
}

bool Stylesheet::append(std::wstring_view source) {
    if (source.size() > maximum_style_units - source_units_) return false;
    source_units_ += source.size();
    const auto clean = strip_comments(source);
    if (!clean) return false;
    auto remaining = trim(*clean);
    while (!remaining.empty()) {
        const auto open = remaining.find(L'{');
        const auto close = remaining.find(L'}');
        if (open == remaining.npos || close == remaining.npos || close < open ||
            !add_rule(remaining.substr(0, open), remaining.substr(open + 1, close - open - 1))) return false;
        remaining = trim(remaining.substr(close + 1));
    }
    return true;
}

bool Stylesheet::apply(const StyleElement& element, std::span<const StyleElement> ancestors, std::wstring_view inline_style,
    Attributes& attributes) const {
    struct Winner {
        std::array<unsigned, 5> priority;
        std::wstring_view value;
    };
    std::map<std::wstring_view, Winner, std::less<>> winners;
    const auto select = [&](const Attributes& declarations, unsigned important, unsigned inline_rank, const Rank& rank) {
        const std::array priority{important, inline_rank, rank[0], rank[1], rank[2]};
        for (const auto& [name, value] : declarations) {
            const auto previous = winners.find(name);
            if (previous == winners.end() || priority >= previous->second.priority) {
                winners.insert_or_assign(name, Winner{priority, value});
            }
        }
    };
    for (const auto& rule : rules_) {
        for (const auto& selector : rule.selectors) {
            if (!selector.matches(element, ancestors)) continue;
            select(rule.declarations.normal, 0, 0, selector.rank);
            select(rule.declarations.important, 1, 0, selector.rank);
        }
    }
    const auto local = parse_style_declarations(inline_style, true);
    if (!local) return false;
    select(local->normal, 0, 1, {});
    select(local->important, 1, 1, {});
    for (const auto& [key, winner] : winners) attributes.insert_or_assign(std::wstring(key), std::wstring(winner.value));
    return true;
}

} // namespace easymarkdown::reader::svg
