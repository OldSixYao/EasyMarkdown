#include "app/document_tabs.h"

#include <algorithm>
#include <limits>
#include <system_error>
#include <utility>

namespace easymarkdown::app {
namespace {

namespace fs = std::filesystem;

bool same_name(std::wstring_view left, std::wstring_view right) noexcept {
    if (left == right) {
        return true;
    }
    if (left.empty() || left.size() != right.size() || left.size() > std::numeric_limits<int>::max()) {
        return false;
    }
    const auto length = static_cast<int>(left.size());
    return CompareStringOrdinal(left.data(), length, right.data(), length, TRUE) == CSTR_EQUAL;
}

bool same_document(const DocumentIdentity& left, const DocumentIdentity& right) noexcept {
    if (left.path.native() == right.path.native()) {
        return true;
    }
    if (left.file_id && right.file_id) {
        return left.file_id == right.file_id;
    }
    return same_name(left.path.native(), right.path.native());
}

std::optional<DocumentFileId> file_identity(const fs::path& path) noexcept {
    const HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    FILE_ID_INFO information{};
    const bool found = GetFileInformationByHandleEx(file, FileIdInfo, &information, sizeof(information)) != FALSE;
    CloseHandle(file);
    if (!found || std::ranges::all_of(information.FileId.Identifier, [](unsigned char byte) { return byte == 0; })) {
        return std::nullopt;
    }
    DocumentFileId result{information.VolumeSerialNumber};
    std::ranges::copy(information.FileId.Identifier, result.file.begin());
    return result;
}

fs::path parent_suffix(const fs::path& parent, std::size_t components) {
    auto root = parent;
    for (; components > 0 && root.has_relative_path(); --components) {
        root = root.parent_path();
    }
    return components > 0 ? parent : parent.lexically_relative(root);
}

} // namespace

DocumentIdentity identify_document(const fs::path& path) {
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    auto full_path = fs::absolute(path, error);
    if (error) {
        full_path = path;
    }
    auto normalized = full_path.lexically_normal().make_preferred();
    const auto id = file_identity(normalized);
    return {std::move(normalized), id};
}

bool DocumentTabs::set_enabled(bool enabled) {
    if (enabled == enabled_) {
        return false;
    }

    std::vector<Group> regrouped;
    if (enabled && !entries_.empty()) {
        Group joined_group{{}, active_};
        joined_group.order.reserve(entries_.size());
        for (const auto& group : groups_) {
            joined_group.order.insert(joined_group.order.end(), group.order.begin(), group.order.end());
        }
        regrouped.push_back(std::move(joined_group));
    } else {
        regrouped.reserve(entries_.size());
        for (const auto& group : groups_) {
            for (const auto id : group.order) {
                regrouped.push_back({{id}, id});
            }
        }
    }
    groups_ = std::move(regrouped);
    enabled_ = enabled;
    return true;
}

bool DocumentTabs::insert(DocumentTab tab, DocumentTabId origin) {
    if (!tab.id || tab.identity.path.empty() || entry(tab.id) || find(tab.identity)) {
        return false;
    }
    const auto index = enabled_ ? group_index(origin ? origin : active_) : groups_.size();
    entries_.reserve(entries_.size() + 1);
    if (index == groups_.size()) {
        groups_.push_back({{tab.id}, tab.id});
    } else {
        auto& group = groups_[index];
        group.order.push_back(tab.id);
        group.selected = tab.id;
    }
    active_ = tab.id;
    entries_.push_back(std::move(tab));
    return true;
}

bool DocumentTabs::update(DocumentTab tab) {
    auto existing = std::ranges::find(entries_, tab.id, &DocumentTab::id);
    if (existing == entries_.end() || tab.identity.path.empty()) {
        return false;
    }
    const auto duplicate = std::ranges::find_if(entries_, [&](const DocumentTab& other) {
        return other.id != tab.id && same_document(tab.identity, other.identity);
    });
    if (duplicate != entries_.end()) {
        return false;
    }
    *existing = std::move(tab);
    return true;
}

void DocumentTabs::remove(DocumentTabId id) noexcept {
    const auto index = group_index(id);
    if (index == groups_.size()) {
        return;
    }
    auto& group = groups_[index];
    const auto member = std::ranges::find(group.order, id);
    const auto position = static_cast<std::size_t>(member - group.order.begin());
    group.order.erase(member);
    std::erase_if(entries_, [id](const DocumentTab& tab) { return tab.id == id; });
    if (group.order.empty()) {
        groups_.erase(groups_.begin() + static_cast<std::ptrdiff_t>(index));
    } else if (group.selected == id) {
        group.selected = group.order[std::min(position, group.order.size() - 1)];
    }
    if (active_ == id) {
        active_ = groups_.empty() ? 0 : groups_[std::min(index, groups_.size() - 1)].selected;
    }
}

bool DocumentTabs::select(DocumentTabId id) noexcept {
    const auto index = group_index(id);
    if (index == groups_.size()) {
        return false;
    }
    groups_[index].selected = id;
    active_ = id;
    return true;
}

bool DocumentTabs::detach(DocumentTabId id) {
    const auto index = group_index(id);
    if (index == groups_.size() || groups_[index].order.size() < 2) {
        return false;
    }
    groups_.insert(groups_.begin() + static_cast<std::ptrdiff_t>(index), Group{{id}, id});
    auto& remaining = groups_[index + 1];
    const auto member = std::ranges::find(remaining.order, id);
    const auto position = static_cast<std::size_t>(member - remaining.order.begin());
    remaining.order.erase(member);
    if (remaining.selected == id) {
        remaining.selected = remaining.order[std::min(position, remaining.order.size() - 1)];
    }
    active_ = id;
    return true;
}

bool DocumentTabs::reorder(DocumentTabId id, std::size_t destination) noexcept {
    const auto index = group_index(id);
    if (index == groups_.size() || destination >= groups_[index].order.size()) {
        return false;
    }
    auto& order = groups_[index].order;
    auto from = std::ranges::find(order, id);
    auto to = order.begin() + static_cast<std::ptrdiff_t>(destination);
    if (from == to) {
        return false;
    }
    if (from < to) {
        std::rotate(from, from + 1, to + 1);
    } else {
        std::rotate(to, from, from + 1);
    }
    return true;
}

const DocumentTab* DocumentTabs::entry(DocumentTabId id) const noexcept {
    const auto found = std::ranges::find(entries_, id, &DocumentTab::id);
    return found == entries_.end() ? nullptr : &*found;
}

DocumentTabId DocumentTabs::find(const DocumentIdentity& identity) const noexcept {
    const auto found = std::ranges::find_if(entries_, [&](const DocumentTab& tab) {
        return same_document(tab.identity, identity);
    });
    return found == entries_.end() ? 0 : found->id;
}

DocumentTabId DocumentTabs::selected(DocumentTabId id) const noexcept {
    const auto index = group_index(id);
    return index == groups_.size() ? 0 : groups_[index].selected;
}

DocumentTabId DocumentTabs::adjacent(DocumentTabId id, bool backwards) const noexcept {
    const auto order = group(id);
    if (order.size() < 2) {
        return 0;
    }
    const auto index = static_cast<std::size_t>(std::ranges::find(order, id) - order.begin());
    return order[(index + (backwards ? order.size() - 1 : 1)) % order.size()];
}

std::span<const DocumentTabId> DocumentTabs::group(DocumentTabId id) const noexcept {
    const auto index = group_index(id);
    return index == groups_.size() ? std::span<const DocumentTabId>{} : std::span<const DocumentTabId>{groups_[index].order};
}

std::vector<DocumentTabId> DocumentTabs::visible() const {
    std::vector<DocumentTabId> selected;
    selected.reserve(groups_.size());
    for (const auto& group : groups_) {
        selected.push_back(group.selected);
    }
    return selected;
}

std::wstring DocumentTabs::label(DocumentTabId id) const {
    const auto* tab = entry(id);
    if (!tab) {
        return {};
    }
    const auto name = tab->identity.path.filename();
    auto label = (tab->modified ? std::wstring(L"* ") : std::wstring{}) + name.native();
    std::vector<fs::path> other_parents;
    for (const auto candidate : group(id)) {
        const auto* other = entry(candidate);
        if (other && candidate != id && same_name(other->identity.path.filename().native(), name.native())) {
            other_parents.push_back(other->identity.path.parent_path());
        }
    }
    if (other_parents.empty()) {
        return label;
    }

    const auto parent = tab->identity.path.parent_path();
    for (std::size_t depth = 1;; ++depth) {
        const auto suffix = parent_suffix(parent, depth);
        const auto ambiguous = std::ranges::any_of(other_parents, [&](const fs::path& path) {
            return same_name(suffix.native(), parent_suffix(path, depth).native());
        });
        if (!ambiguous || suffix == parent) {
            return label.append(L" — ").append(suffix.native());
        }
    }
}

std::size_t DocumentTabs::group_index(DocumentTabId id) const noexcept {
    const auto found = std::ranges::find_if(groups_, [id](const Group& group) {
        return std::ranges::find(group.order, id) != group.order.end();
    });
    return static_cast<std::size_t>(found - groups_.begin());
}

} // namespace easymarkdown::app
