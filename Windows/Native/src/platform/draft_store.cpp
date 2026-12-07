#include "platform/draft_store.h"
#include "platform/draft_store_io.h"

#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <vector>

namespace easymarkdown::platform {
namespace {

using document::FileErrorKind;
using workspace_storage::failure;
using workspace_storage::Result;
namespace fs = std::filesystem;

constexpr std::string_view signature = "EMDRAFT1";
constexpr std::size_t revision_offset = signature.size();
constexpr std::size_t baseline_offset = revision_offset + DraftRevision{}.size();
constexpr std::size_t format_offset = baseline_offset + document::FileVersion{}.size();
constexpr std::size_t saved_at_offset = format_offset + 4;
constexpr std::size_t key_size_offset = saved_at_offset + sizeof(std::uint64_t);
constexpr std::size_t text_size_offset = key_size_offset + sizeof(std::uint32_t);
constexpr std::size_t header_size = text_size_offset + sizeof(std::uint32_t);
constexpr std::size_t maximum_draft_file_bytes = header_size + workspace_storage::maximum_path_bytes + maximum_draft_text_bytes;
constexpr wchar_t lock_name[] = L"drafts.lock";

struct DraftRecord {
    fs::path directory;
    std::wstring prefix;
    std::string key;
};

struct DraftHeader {
    DraftRevision revision;
    document::FileVersion baseline;
    document::DocumentFormat format;
    std::chrono::sys_seconds time;
    std::size_t key_size;
    std::size_t text_size;
};

struct ExpiredDraft {
    fs::path file;
    std::chrono::sys_seconds time;
    std::uintmax_t bytes;
};

struct LocatedDraft {
    fs::path file;
    DraftHeader header;
    fs::file_time_type written_at;
};

std::unexpected<document::FileError> invalid_draft() {
    return failure(FileErrorKind::invalid_text, L"草稿文件已损坏，无法恢复。");
}

std::unexpected<document::FileError> capacity_reached() {
    return failure(FileErrorKind::too_large, L"草稿存储空间已满。请先保存或清除其他草稿。");
}

bool valid_format(document::DocumentFormat format) noexcept {
    return static_cast<unsigned>(format.encoding) <= static_cast<unsigned>(document::TextEncoding::utf16_be) &&
        (!format.line_ending || static_cast<unsigned>(*format.line_ending) <= static_cast<unsigned>(document::LineEnding::cr));
}

template <typename Unsigned>
void append_integer(std::string& buffer, Unsigned value) {
    for (std::size_t byte = 0; byte < sizeof(value); ++byte) {
        buffer.push_back(static_cast<char>(value >> (8 * byte) & 0xff));
    }
}

template <typename Unsigned>
Unsigned read_integer(std::string_view bytes, std::size_t offset) noexcept {
    Unsigned value = 0;
    for (std::size_t byte = 0; byte < sizeof(value); ++byte) {
        value |= static_cast<Unsigned>(static_cast<unsigned char>(bytes[offset + byte])) << (8 * byte);
    }
    return value;
}

std::string pack_header(const DraftHeader& header) {
    std::string bytes(signature);
    bytes.append(reinterpret_cast<const char*>(header.revision.data()), header.revision.size());
    bytes.append(reinterpret_cast<const char*>(header.baseline.data()), header.baseline.size());
    bytes.push_back(static_cast<char>(header.format.encoding));
    const auto ending = header.format.line_ending ? static_cast<unsigned>(*header.format.line_ending) + 1 : 0;
    bytes.push_back(static_cast<char>(ending));
    bytes.append(2, '\0');
    const auto seconds = static_cast<std::int64_t>(header.time.time_since_epoch().count());
    append_integer(bytes, std::bit_cast<std::uint64_t>(seconds));
    append_integer(bytes, static_cast<std::uint32_t>(header.key_size));
    append_integer(bytes, static_cast<std::uint32_t>(header.text_size));
    return bytes;
}

std::optional<DraftHeader> unpack_header(std::string_view bytes) {
    if (bytes.size() < header_size || !bytes.starts_with(signature)) {
        return std::nullopt;
    }
    const auto encoding = static_cast<unsigned char>(bytes[format_offset]);
    const auto ending = static_cast<unsigned char>(bytes[format_offset + 1]);
    if (encoding > static_cast<unsigned>(document::TextEncoding::utf16_be) ||
        ending > 1 + static_cast<unsigned>(document::LineEnding::cr) ||
        bytes[format_offset + 2] != '\0' || bytes[format_offset + 3] != '\0') {
        return std::nullopt;
    }
    auto header = DraftHeader{};
    std::memcpy(header.revision.data(), bytes.data() + revision_offset, header.revision.size());
    std::memcpy(header.baseline.data(), bytes.data() + baseline_offset, header.baseline.size());
    header.format.encoding = static_cast<document::TextEncoding>(encoding);
    if (ending != 0) {
        header.format.line_ending = static_cast<document::LineEnding>(ending - 1);
    }
    const auto seconds = std::bit_cast<std::int64_t>(read_integer<std::uint64_t>(bytes, saved_at_offset));
    header.time = std::chrono::sys_seconds{std::chrono::seconds{seconds}};
    header.key_size = read_integer<std::uint32_t>(bytes, key_size_offset);
    header.text_size = read_integer<std::uint32_t>(bytes, text_size_offset);
    if (header.key_size == 0 || header.key_size > workspace_storage::maximum_path_bytes ||
        header.text_size > maximum_draft_text_bytes) {
        return std::nullopt;
    }
    return header;
}

std::wstring hex_digest(const document::FileVersion& hash) {
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring name;
    name.reserve(hash.size() * 2);
    for (const auto byte : hash) {
        name.push_back(hex[byte >> 4]);
        name.push_back(hex[byte & 0xf]);
    }
    return name;
}

Result<DraftRecord> identify(const fs::path& directory, const fs::path& path) {
    const auto normalized = workspace_storage::normalized_document_path(path);
    if (!normalized) {
        return std::unexpected(normalized.error());
    }
    auto key = workspace_storage::path_key(*normalized);
    if (!key) {
        return std::unexpected(std::move(key.error()));
    }
    document::FileVersion hash{};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<unsigned char*>(key->data()), static_cast<ULONG>(key->size()),
        hash.data(), static_cast<ULONG>(hash.size())))) {
        return failure(FileErrorKind::io, L"无法识别草稿路径。");
    }

    return DraftRecord{directory, hex_digest(hash), std::move(*key)};
}

fs::path draft_path(const DraftRecord& record, const document::FileVersion& baseline) {
    return record.directory / (record.prefix + L"-" + hex_digest(baseline) + L".draft");
}

bool is_draft_filename(std::wstring_view name) noexcept {
    constexpr std::wstring_view hex = L"0123456789abcdef";
    constexpr std::size_t digits = document::FileVersion{}.size() * 2;
    return name.size() == digits * 2 + 7 && name[digits] == L'-' && name.ends_with(L".draft") &&
        name.substr(0, digits).find_first_not_of(hex) == std::wstring_view::npos &&
        name.substr(digits + 1, digits).find_first_not_of(hex) == std::wstring_view::npos;
}

std::optional<ExpiredDraft> if_expired(const fs::path& file, std::uintmax_t size, std::chrono::sys_seconds cutoff) {
    const auto bytes = workspace_storage::read_file(file, maximum_draft_file_bytes, header_size);
    if (!bytes || !*bytes) {
        return std::nullopt;
    }
    const auto header = unpack_header(**bytes);
    if (!header || header->time >= cutoff || size != header_size + header->key_size + header->text_size) {
        return std::nullopt;
    }
    return ExpiredDraft{file, header->time, size};
}

std::chrono::sys_seconds expiration_cutoff(std::chrono::sys_seconds latest, std::chrono::days expiration) noexcept {
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(std::max(expiration, std::chrono::days::zero()));
    return latest >= std::chrono::sys_seconds::min() + age ? latest - age : std::chrono::sys_seconds::min();
}

Result<void> make_room(const fs::path& next, std::size_t next_bytes, DraftStoreLimits limits,
    std::chrono::sys_seconds time) {
    if (limits.entries == 0 || next_bytes > limits.total_bytes) {
        return capacity_reached();
    }
    std::vector<std::pair<fs::path, std::uintmax_t>> existing;
    auto total_bytes = static_cast<std::uintmax_t>(next_bytes);
    std::size_t count = 1;
    std::error_code error;
    for (fs::directory_iterator it(next.parent_path(), error); !error && it != fs::directory_iterator{}; it.increment(error)) {
        if (it->path() == next || !is_draft_filename(it->path().filename().native()) ||
            !fs::is_regular_file(it->symlink_status(error))) {
            continue;
        }
        const auto size = it->file_size(error);
        if (error) {
            break;
        }
        if (size > (std::numeric_limits<std::uintmax_t>::max)() - total_bytes) {
            return capacity_reached();
        }
        total_bytes += size;
        ++count;
        existing.emplace_back(it->path(), size);
    }
    if (error) {
        return failure(FileErrorKind::io, L"无法检查草稿存储空间。");
    }
    if (total_bytes <= limits.total_bytes && count <= limits.entries) {
        return {};
    }

    const auto cutoff = expiration_cutoff(time, limits.expiration);
    std::vector<ExpiredDraft> expired;
    for (const auto& [path, bytes] : existing) {
        if (auto candidate = if_expired(path, bytes, cutoff)) {
            expired.push_back(std::move(*candidate));
        }
    }
    std::ranges::sort(expired, {}, &ExpiredDraft::time);
    auto end = expired.begin();
    while (end != expired.end() && (total_bytes > limits.total_bytes || count > limits.entries)) {
        total_bytes -= end->bytes;
        --count;
        ++end;
    }
    if (total_bytes > limits.total_bytes || count > limits.entries) {
        return capacity_reached();
    }
    for (auto entry = expired.begin(); entry != end; ++entry) {
        if (const auto removed = workspace_storage::remove_file(entry->file); !removed) {
            return std::unexpected(removed.error());
        }
    }
    return {};
}

std::optional<DraftHeader> verify_prefix(std::string_view contents, const DraftRecord& record) {
    const auto header = unpack_header(contents);
    if (!header || header->key_size != record.key.size() || contents.substr(header_size, header->key_size) != record.key) {
        return std::nullopt;
    }
    return header;
}

Result<std::optional<LocatedDraft>> locate_candidate(const fs::directory_entry& entry, const DraftRecord& record) {
    const auto prefix = workspace_storage::read_file(entry.path(), maximum_draft_file_bytes, header_size + record.key.size());
    if (!prefix) {
        return std::unexpected(prefix.error());
    }
    if (!*prefix) {
        return std::nullopt;
    }
    const auto header = verify_prefix(**prefix, record);
    if (!header || draft_path(record, header->baseline) != entry.path()) {
        return invalid_draft();
    }
    std::error_code ignored_error;
    return LocatedDraft{entry.path(), *header, entry.last_write_time(ignored_error)};
}

Result<std::vector<LocatedDraft>> locate_drafts(const DraftRecord& record) {
    std::vector<LocatedDraft> result;
    std::optional<document::FileError> broken;
    std::error_code error;
    for (fs::directory_iterator it(record.directory, error); !error && it != fs::directory_iterator{}; it.increment(error)) {
        const auto name = it->path().filename().native();
        if (!name.starts_with(record.prefix) || !is_draft_filename(name)) {
            continue;
        }
        auto candidate = locate_candidate(*it, record);
        if (!candidate) {
            broken = std::move(candidate.error());
        } else if (*candidate) {
            result.push_back(std::move(**candidate));
        }
    }
    if (error && error != std::errc::no_such_file_or_directory) {
        return failure(FileErrorKind::io, L"无法检查草稿目录。");
    }
    if (result.empty() && broken) {
        return std::unexpected(std::move(*broken));
    }
    return result;
}

Result<std::optional<RecoveryDraft>> read_draft(const fs::path& file, const DraftRecord& record) {
    auto contents = workspace_storage::read_file(file, maximum_draft_file_bytes);
    if (!contents) {
        return std::unexpected(std::move(contents.error()));
    }
    if (!*contents) {
        return std::nullopt;
    }
    auto& bytes = **contents;
    const auto header = verify_prefix(bytes, record);
    if (!header || draft_path(record, header->baseline) != file ||
        bytes.size() != header_size + header->key_size + header->text_size) {
        return invalid_draft();
    }
    bytes.erase(0, header_size + header->key_size);
    if (!workspace_storage::valid_utf8(bytes)) {
        return invalid_draft();
    }
    return RecoveryDraft{header->baseline, header->format, std::move(bytes), header->time, header->revision};
}

} // namespace

DraftStore::DraftStore(std::filesystem::path app_data, DraftStoreLimits limits)
    : directory_(app_data.empty() ? fs::path{} : app_data / L"Drafts"), limits_(limits) {}

Result<std::optional<RecoveryDraft>> DraftStore::load(const fs::path& document) const {
    if (directory_.empty()) {
        return failure(FileErrorKind::io, L"无法找到草稿目录。");
    }
    const auto record = identify(directory_, document);
    if (!record) {
        return std::unexpected(record.error());
    }
    auto copies = locate_drafts(*record);
    if (!copies) {
        return std::unexpected(std::move(copies.error()));
    }
    std::ranges::sort(*copies, std::greater{}, [](const LocatedDraft& copy) {
        return std::pair{copy.header.time, copy.written_at};
    });
    std::optional<document::FileError> broken;
    for (const auto& copy : *copies) {
        auto draft = read_draft(copy.file, *record);
        if (!draft) {
            broken = std::move(draft.error());
        } else if (*draft) {
            return draft;
        }
    }
    if (broken) {
        return std::unexpected(std::move(*broken));
    }
    return std::nullopt;
}

Result<DraftRevision> DraftStore::save(const fs::path& path, std::string_view text, document::DocumentFormat format,
    const document::FileVersion& baseline, std::chrono::sys_seconds saved_at) const {
    if (text.size() > maximum_draft_text_bytes) {
        return failure(FileErrorKind::too_large, L"草稿文字超出大小上限。");
    }
    if (!valid_format(format) || !workspace_storage::valid_utf8(text)) {
        return failure(FileErrorKind::invalid_text, L"草稿包含无法暂存的文字或格式。");
    }
    const auto record = identify(directory_, path);
    if (!record) {
        return std::unexpected(record.error());
    }
    const auto lock = workspace_storage::lock(directory_, lock_name);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    const auto target = draft_path(*record, baseline);
    if (const auto room = make_room(target, header_size + record->key.size() + text.size(), limits_, saved_at); !room) {
        return std::unexpected(room.error());
    }
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        return failure(FileErrorKind::io, L"无法生成草稿版本。");
    }
    DraftRevision revision;
    static_assert(sizeof(guid) == sizeof(revision));
    std::memcpy(revision.data(), &guid, sizeof(guid));
    const auto header = pack_header({revision, baseline, format, saved_at, record->key.size(), text.size()});
    const std::array<std::string_view, 3> parts{header, record->key, text};
    if (const auto stored = workspace_storage::write_atomic(target, L"draft-pending.tmp", parts); !stored) {
        return std::unexpected(stored.error());
    }
    return revision;
}

Result<bool> DraftStore::remove(const fs::path& path, const DraftRevision& revision) const {
    const auto record = identify(directory_, path);
    if (!record) {
        return std::unexpected(record.error());
    }
    std::error_code error;
    if (!fs::exists(directory_, error) && !error) {
        return false;
    }
    const auto lock = workspace_storage::lock(directory_, lock_name);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    const auto copies = locate_drafts(*record);
    if (!copies) {
        return std::unexpected(copies.error());
    }
    const auto match = std::ranges::find_if(*copies, [&](const LocatedDraft& copy) { return copy.header.revision == revision; });
    return match != copies->end() ? workspace_storage::remove_file(match->file) : Result<bool>(false);
}

} // namespace easymarkdown::platform
