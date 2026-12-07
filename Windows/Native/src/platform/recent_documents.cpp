#include "platform/recent_documents.h"
#include "platform/draft_store_io.h"

#include <algorithm>

namespace easymarkdown::platform {
namespace {

using document::FileErrorKind;
using workspace_storage::Result;
namespace fs = std::filesystem;

constexpr wchar_t filename[] = L"recent-documents.bin";
constexpr wchar_t lock_name[] = L"recent-documents.lock";
constexpr std::string_view signature = "EMRECENT1\n";
constexpr std::size_t size_limit = signature.size() + maximum_recent_documents * (workspace_storage::maximum_path_bytes + 1);

std::unexpected<document::FileError> invalid_recents() {
    return workspace_storage::failure(FileErrorKind::invalid_text, L"最近文件记录已损坏。");
}

Result<std::vector<fs::path>> decode_list(std::string_view raw) {
    if (!raw.starts_with(signature)) {
        return invalid_recents();
    }
    raw.remove_prefix(signature.size());
    std::vector<fs::path> paths;
    paths.reserve(maximum_recent_documents);
    while (!raw.empty()) {
        const auto separator = raw.find('\n');
        if (separator == 0 || separator == std::string_view::npos || separator > workspace_storage::maximum_path_bytes ||
            paths.size() == maximum_recent_documents) {
            return invalid_recents();
        }
        const auto decoded = workspace_storage::decode_utf8(raw.substr(0, separator));
        if (!decoded || decoded->find(L'\r') != std::wstring::npos) {
            return invalid_recents();
        }
        const fs::path path(*decoded);
        if (!path.is_absolute() || !path.has_filename()) {
            return invalid_recents();
        }
        paths.push_back(path);
        raw.remove_prefix(separator + 1);
    }
    return paths;
}

Result<std::string> encode_list(std::span<const fs::path> paths) {
    std::string bytes(signature);
    for (const auto& path : paths) {
        const auto encoded = workspace_storage::encode_utf8(path.native());
        if (!encoded) {
            return std::unexpected(encoded.error());
        }
        bytes.append(*encoded);
        bytes.push_back('\n');
    }
    return bytes;
}

bool same_path(const fs::path& left, const fs::path& right) {
    const auto& l = left.native();
    const auto& r = right.native();
    return CompareStringOrdinal(l.data(), static_cast<int>(l.size()), r.data(), static_cast<int>(r.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

RecentDocuments::RecentDocuments(fs::path app_data) : directory_(std::move(app_data)) {}

Result<std::vector<fs::path>> RecentDocuments::list() const {
    if (directory_.empty()) {
        return workspace_storage::failure(FileErrorKind::io, L"无法找到最近文件记录目录。");
    }
    const auto raw = workspace_storage::read_file(directory_ / filename, size_limit);
    if (!raw) {
        return std::unexpected(raw.error());
    }
    if (!*raw) {
        return std::vector<fs::path>{};
    }
    return decode_list(**raw);
}

Result<void> RecentDocuments::record(const fs::path& document) const {
    auto path = workspace_storage::normalized_document_path(document);
    if (!path) {
        return std::unexpected(std::move(path.error()));
    }
    const auto lock = workspace_storage::lock(directory_, lock_name);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    auto old = list();
    if (!old) {
        if (old.error().kind != FileErrorKind::invalid_text && old.error().kind != FileErrorKind::too_large) {
            return std::unexpected(std::move(old.error()));
        }
        old.emplace();
    }
    std::erase_if(*old, [&](const fs::path& candidate) { return same_path(*path, candidate); });
    old->insert(old->begin(), std::move(*path));
    if (old->size() > maximum_recent_documents) {
        old->resize(maximum_recent_documents);
    }
    const auto bytes = encode_list(*old);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    const std::array<std::string_view, 1> parts{*bytes};
    return workspace_storage::write_atomic(directory_ / filename, L"recent-documents.tmp", parts);
}

Result<void> RecentDocuments::clear() const {
    const auto lock = workspace_storage::lock(directory_, lock_name);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    if (const auto removed = workspace_storage::remove_file(directory_ / filename); !removed) {
        return std::unexpected(removed.error());
    }
    return {};
}

} // namespace easymarkdown::platform
