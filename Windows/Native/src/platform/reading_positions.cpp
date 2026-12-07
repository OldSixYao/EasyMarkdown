#include "platform/reading_positions.h"
#include "platform/draft_store_io.h"

#include <bcrypt.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace easymarkdown::platform {
namespace {

using document::FileErrorKind;
using workspace_storage::failure;
using workspace_storage::Result;
namespace fs = std::filesystem;

using PathDigest = document::FileVersion;
using StoredPositions = std::array<std::optional<ReadingPosition>, 2>;

constexpr wchar_t filename[] = L"reading-positions.bin";
constexpr wchar_t lock_name[] = L"reading-positions.lock";
constexpr std::string_view signature = "EMRDPOS1";
constexpr std::size_t number_size = sizeof(std::uint32_t);
constexpr std::size_t position_size = 5 * number_size;
constexpr std::size_t mode_offset = PathDigest{}.size();
constexpr std::size_t positions_offset = mode_offset + number_size;
constexpr std::size_t entry_size = positions_offset + StoredPositions{}.size() * position_size;
constexpr std::size_t header_size = signature.size() + number_size;
constexpr std::size_t maximum_table_size = header_size + maximum_reading_position_documents * entry_size;
constexpr float maximum_rendered_offset = 65536.0F;

struct Entry {
    PathDigest path;
    StoredPositions positions;
};

std::unexpected<document::FileError> invalid_storage() {
    return failure(FileErrorKind::invalid_text, L"阅读位置记录已损坏。");
}

std::unexpected<document::FileError> invalid_position() {
    return failure(FileErrorKind::invalid_text, L"阅读位置超出可用范围。");
}

std::optional<std::size_t> index_of(ReadingPositionKind kind) noexcept {
    switch (kind) {
    case ReadingPositionKind::source: return 0;
    case ReadingPositionKind::reading: return 1;
    }
    return std::nullopt;
}

bool valid_position(ReadingPosition value) noexcept {
    const std::array offsets{value.anchor, value.caret, value.top, value.horizontal_offset};
    const auto bounded = std::ranges::all_of(offsets, [](auto offset) {
        return offset >= 0 && offset <= std::numeric_limits<std::int32_t>::max();
    });
    return bounded && std::isfinite(value.rendered_top_offset) && std::abs(value.rendered_top_offset) <= maximum_rendered_offset;
}

Result<PathDigest> identify_path(const fs::path& path) {
    const auto normalized = workspace_storage::normalized_document_path(path);
    if (!normalized) {
        return std::unexpected(normalized.error());
    }
    auto key = workspace_storage::path_key(*normalized);
    if (!key) {
        return std::unexpected(std::move(key.error()));
    }
    PathDigest digest{};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<unsigned char*>(key->data()), static_cast<ULONG>(key->size()),
        digest.data(), static_cast<ULONG>(digest.size())))) {
        return failure(FileErrorKind::io, L"无法识别阅读位置记录。");
    }
    return digest;
}

void append_uint32(std::string& bytes, std::uint32_t value) {
    for (std::size_t index = 0; index < number_size; ++index) {
        bytes.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
    }
}

std::uint32_t read_uint32(std::string_view bytes, std::size_t start) noexcept {
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < number_size; ++index) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[start + index])) << (index * 8);
    }
    return value;
}

void append_position(std::string& bytes, ReadingPosition value) {
    append_uint32(bytes, static_cast<std::uint32_t>(value.anchor));
    append_uint32(bytes, static_cast<std::uint32_t>(value.caret));
    append_uint32(bytes, static_cast<std::uint32_t>(value.top));
    append_uint32(bytes, static_cast<std::uint32_t>(value.horizontal_offset));
    append_uint32(bytes, std::bit_cast<std::uint32_t>(value.rendered_top_offset));
}

ReadingPosition read_position(std::string_view bytes, std::size_t start) noexcept {
    return {static_cast<std::intptr_t>(read_uint32(bytes, start)),
        static_cast<std::intptr_t>(read_uint32(bytes, start + number_size)),
        static_cast<std::intptr_t>(read_uint32(bytes, start + 2 * number_size)),
        static_cast<std::intptr_t>(read_uint32(bytes, start + 3 * number_size)),
        std::bit_cast<float>(read_uint32(bytes, start + 4 * number_size))};
}

std::string pack_entries(std::span<const Entry> entries) {
    std::string bytes(signature);
    bytes.reserve(header_size + entries.size() * entry_size);
    append_uint32(bytes, static_cast<std::uint32_t>(entries.size()));
    for (const auto& entry : entries) {
        bytes.append(reinterpret_cast<const char*>(entry.path.data()), entry.path.size());
        const std::uint32_t present = (entry.positions[0] ? 1u : 0u) | (entry.positions[1] ? 2u : 0u);
        append_uint32(bytes, present);
        for (const auto& position : entry.positions) {
            append_position(bytes, position.value_or(ReadingPosition{}));
        }
    }
    return bytes;
}

std::optional<Entry> unpack_entry(std::string_view raw) {
    const auto present = read_uint32(raw, mode_offset);
    if (present == 0 || present > 3) {
        return std::nullopt;
    }
    Entry entry{};
    std::memcpy(entry.path.data(), raw.data(), entry.path.size());
    for (std::size_t index = 0; index < entry.positions.size(); ++index) {
        const auto value = read_position(raw, positions_offset + index * position_size);
        if ((present & (1u << index)) != 0) {
            if (!valid_position(value)) {
                return std::nullopt;
            }
            entry.positions[index] = value;
        } else if (value != ReadingPosition{}) {
            return std::nullopt;
        }
    }
    return entry;
}

Result<std::vector<Entry>> unpack_entries(std::string_view raw) {
    if (!raw.starts_with(signature) || raw.size() < header_size) {
        return invalid_storage();
    }
    const auto count = read_uint32(raw, signature.size());
    if (count > maximum_reading_position_documents || raw.size() != header_size + count * entry_size) {
        return invalid_storage();
    }
    std::vector<Entry> entries;
    entries.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto entry = unpack_entry(raw.substr(header_size + index * entry_size, entry_size));
        if (!entry || std::ranges::find(entries, entry->path, &Entry::path) != entries.end()) {
            return invalid_storage();
        }
        entries.push_back(*entry);
    }
    return entries;
}

Result<std::vector<Entry>> read_entries(const fs::path& directory) {
    if (directory.empty()) {
        return failure(FileErrorKind::io, L"无法找到应用数据目录。");
    }
    const auto bytes = workspace_storage::read_file(directory / filename, maximum_table_size);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    return *bytes ? unpack_entries(**bytes) : Result<std::vector<Entry>>(std::in_place);
}

} // namespace

ReadingPositions::ReadingPositions(fs::path app_data) : directory_(std::move(app_data)) {}

Result<std::optional<ReadingPosition>> ReadingPositions::load(const fs::path& path, ReadingPositionKind kind) const {
    const auto mode = index_of(kind);
    if (!mode) {
        return invalid_position();
    }
    const auto key = identify_path(path);
    if (!key) {
        return std::unexpected(key.error());
    }
    const auto entries = read_entries(directory_);
    if (!entries) {
        return std::unexpected(entries.error());
    }
    const auto entry = std::ranges::find(*entries, *key, &Entry::path);
    return entry != entries->end() ? entry->positions[*mode] : std::nullopt;
}

Result<void> ReadingPositions::record(const fs::path& path, ReadingPositionKind kind, ReadingPosition position) const {
    const auto mode = index_of(kind);
    if (!mode || !valid_position(position)) {
        return invalid_position();
    }
    const auto key = identify_path(path);
    if (!key) {
        return std::unexpected(key.error());
    }
    const auto lock = workspace_storage::lock(directory_, lock_name);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    auto entries = read_entries(directory_);
    if (!entries) {
        if (entries.error().kind != FileErrorKind::invalid_text && entries.error().kind != FileErrorKind::too_large) {
            return std::unexpected(std::move(entries.error()));
        }
        entries.emplace();
    }
    const auto previous = std::ranges::find(*entries, *key, &Entry::path);
    Entry next{*key, {}};
    if (previous != entries->end()) {
        if (previous == entries->begin() && previous->positions[*mode] == position) {
            return {};
        }
        next = *previous;
        entries->erase(previous);
    }
    next.positions[*mode] = position;
    entries->insert(entries->begin(), next);
    if (entries->size() > maximum_reading_position_documents) {
        entries->pop_back();
    }
    const auto bytes = pack_entries(*entries);
    const std::array<std::string_view, 1> parts{bytes};
    return workspace_storage::write_atomic(directory_ / filename, L"reading-positions.tmp", parts);
}

} // namespace easymarkdown::platform
