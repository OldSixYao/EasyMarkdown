#include "platform/update_package_internal.h"

#include <objbase.h>

#include <algorithm>

namespace easymarkdown::platform::updates {
namespace fs = std::filesystem;

namespace detail {

FileHandle open_directory(const fs::path& path) {
    const auto raw = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return {};
    }
    FileHandle directory(raw);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(directory.get(), FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY) {
        return {};
    }
    return directory;
}

std::optional<fs::path> final_directory(HANDLE directory) {
    const DWORD capacity = GetFinalPathNameByHandleW(directory, nullptr, 0, FILE_NAME_NORMALIZED);
    if (capacity == 0 || capacity > 32'768) {
        return std::nullopt;
    }
    std::wstring name(capacity, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(directory, name.data(), capacity, FILE_NAME_NORMALIZED);
    if (length == 0 || length >= capacity) {
        return std::nullopt;
    }
    name.resize(length);
    return fs::path(std::move(name));
}

std::optional<std::wstring> unique_id() {
    GUID id{};
    wchar_t text[39]{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, text, 39) == 0) {
        return std::nullopt;
    }
    return std::wstring(text);
}

}

namespace {

constexpr std::size_t end_size = 22, central_header_size = 46, local_header_size = 30;
constexpr std::uint32_t end_signature = 0x06054b50, central_signature = 0x02014b50, local_signature = 0x04034b50;
constexpr std::uint16_t utf8_flag = 0x0800;
constexpr std::uint16_t stored_method = 0, deflate_method = 8;
constexpr std::uint32_t maximum_license_bytes = 1024 * 1024;
constexpr std::size_t maximum_name_bytes = 32;

struct ArchiveEntry {
    std::uint64_t data_offset{};
    std::uint32_t encoded_length{}, length{}, checksum{};
    std::uint16_t method{};
    std::size_t file{};
};

using ZipEntries = std::array<ArchiveEntry, detail::release_files.size()>;

[[nodiscard]] std::uint16_t number16(std::span<const std::byte> data, std::size_t offset) noexcept {
    const auto low = std::to_integer<unsigned>(data[offset]);
    const auto high = std::to_integer<unsigned>(data[offset + 1]);
    return static_cast<std::uint16_t>(low | (high << 8));
}

[[nodiscard]] std::uint32_t number32(std::span<const std::byte> data, std::size_t offset) noexcept {
    return number16(data, offset) | (static_cast<std::uint32_t>(number16(data, offset + 2)) << 16);
}

[[nodiscard]] bool read_exact(VerifiedPackage& package, std::uint64_t offset, std::span<std::byte> buffer) {
    const auto size = package.read_at(offset, buffer);
    return size && *size == buffer.size();
}

[[nodiscard]] bool regular_type(std::uint32_t attributes) noexcept {
    constexpr std::uint32_t unix_type = 0170000, regular_file = 0100000;
    constexpr std::uint32_t forbidden_dos_attributes = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY |
        FILE_ATTRIBUTE_DEVICE;
    const auto type = (attributes >> 16) & unix_type;
    return (type == 0 || type == regular_file) && (attributes & forbidden_dos_attributes) == 0;
}

[[nodiscard]] bool local_matches(VerifiedPackage& package, std::uint64_t offset,
    std::span<const std::byte> central, std::span<const std::byte> name) {
    std::array<std::byte, local_header_size> local{};
    if (!read_exact(package, offset, local) || number32(local, 0) != local_signature ||
        number16(local, 4) != number16(central, 6) || number16(local, 6) != number16(central, 8) ||
        number16(local, 8) != number16(central, 10) || number16(local, 28) != 0 || number16(local, 26) != name.size() ||
        number32(local, 14) != number32(central, 16) || number32(local, 18) != number32(central, 20) ||
        number32(local, 22) != number32(central, 24)) {
        return false;
    }
    std::array<std::byte, maximum_name_bytes> bytes{};
    auto local_name = std::span(bytes).first(name.size());
    return read_exact(package, offset + local_header_size, local_name) && std::ranges::equal(name, local_name);
}

[[nodiscard]] bool valid_central_record(std::span<const std::byte> record) noexcept {
    const auto version = number16(record, 6);
    const auto flags = number16(record, 8);
    const auto method = number16(record, 10);
    const bool supported = (method == stored_method && number32(record, 20) == number32(record, 24)) ||
        (method == deflate_method && version == 20);
    return number32(record, 0) == central_signature && version >= 10 && version <= 20 && (flags & ~utf8_flag) == 0 &&
        supported &&
        number16(record, 30) == 0 && number16(record, 32) == 0 && number16(record, 34) == 0;
}

[[nodiscard]] std::expected<ArchiveEntry, PackageError> read_entry(VerifiedPackage& package,
    std::uint64_t& cursor, std::uint64_t& next_local, std::uint64_t central_begin, std::uint64_t central_end) {
    std::array<std::byte, central_header_size> record{};
    if (central_end - cursor < record.size() || !read_exact(package, cursor, record) || !valid_central_record(record)) {
        return std::unexpected(PackageError::invalid_zip);
    }
    const auto name_size = number16(record, 28);
    cursor += record.size();
    if (name_size == 0 || name_size > maximum_name_bytes || central_end - cursor < name_size ||
        !regular_type(number32(record, 38))) {
        return std::unexpected(PackageError::unsafe_entry);
    }
    std::array<std::byte, maximum_name_bytes> name_buffer{};
    const auto name = std::span(name_buffer).first(name_size);
    if (!read_exact(package, cursor, name)) {
        return std::unexpected(PackageError::invalid_zip);
    }
    cursor += name_size;
    const std::string_view filename(reinterpret_cast<const char*>(name.data()), name.size());
    const auto allowed = std::ranges::find(detail::release_files, filename);
    const auto file = static_cast<std::size_t>(allowed - detail::release_files.begin());
    const auto encoded = number32(record, 20);
    const auto length = number32(record, 24);
    if (allowed == detail::release_files.end() || encoded == 0 || length == 0 ||
        (file != 0 && length > maximum_license_bytes)) {
        return std::unexpected(PackageError::unsafe_entry);
    }

    const auto offset = number32(record, 42);
    const std::uint64_t data_offset = next_local + local_header_size + name_size;
    if (offset != next_local || data_offset > central_begin || central_begin - data_offset < encoded ||
        !local_matches(package, offset, record, name)) {
        return std::unexpected(PackageError::invalid_zip);
    }
    next_local = data_offset + encoded;
    return ArchiveEntry{data_offset, encoded, length, number32(record, 16), number16(record, 10), file};
}

[[nodiscard]] std::expected<ZipEntries, PackageError> inspect_archive(VerifiedPackage& package) {
    std::array<std::byte, end_size> end{};
    if (package.size() < end.size() || !read_exact(package, package.size() - end.size(), end) ||
        number32(end, 0) != end_signature || number16(end, 4) != 0 || number16(end, 6) != 0 ||
        number16(end, 8) != number16(end, 10) || number16(end, 20) != 0) {
        return std::unexpected(PackageError::invalid_zip);
    }
    const auto count = number16(end, 10);
    if (count > detail::release_files.size()) return std::unexpected(PackageError::unsafe_entry);
    if (count != detail::original_release_file_count && count < detail::webp_release_file_count) {
        return std::unexpected(PackageError::missing_entry);
    }
    const std::uint64_t central_begin = number32(end, 16);
    const auto central_end = package.size() - end.size();
    if (central_begin > central_end || central_end - central_begin != number32(end, 12)) {
        return std::unexpected(PackageError::invalid_zip);
    }
    std::uint64_t next_local{};
    std::uint64_t expanded{};
    auto central_cursor = central_begin;
    ZipEntries entries{};
    for (std::size_t index = 0; index < count; ++index) {
        const auto entry = read_entry(package, central_cursor, next_local, central_begin, central_end);
        if (!entry) {
            return std::unexpected(entry.error());
        }
        if (entries[entry->file].length != 0 || entry->length > maximum_package_bytes - expanded) {
            return std::unexpected(PackageError::unsafe_entry);
        }
        expanded += entry->length;
        entries[entry->file] = *entry;
    }
    if (central_cursor != central_end || next_local != central_begin) {
        return std::unexpected(PackageError::invalid_zip);
    }
    if (std::ranges::any_of(std::span(entries).first(count), [](const auto& entry) { return entry.length == 0; })) {
        return std::unexpected(PackageError::missing_entry);
    }
    return entries;
}

[[nodiscard]] bool read_exact(HANDLE file, std::uint32_t offset, std::span<std::byte> bytes) noexcept {
    const LARGE_INTEGER from{.QuadPart = offset};
    DWORD read{};
    return SetFilePointerEx(file, from, nullptr, FILE_BEGIN) &&
        ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
}

[[nodiscard]] bool matching_image(HANDLE file, std::uint32_t length, Architecture architecture) {
    std::array<std::byte, sizeof(IMAGE_DOS_HEADER)> dos{};
    if (length < dos.size() || !read_exact(file, 0, dos) || number16(dos, 0) != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    constexpr std::size_t fixed_header = 4 + sizeof(IMAGE_FILE_HEADER);
    constexpr std::size_t optional_header_prefix = 70;
    const auto offset = number32(dos, 0x3c);
    std::array<std::byte, fixed_header + optional_header_prefix> pe{};
    if (offset < dos.size() || offset >= length || length - offset < pe.size() || !read_exact(file, offset, pe)) {
        return false;
    }
    const auto machine = architecture == Architecture::x64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_ARM64;
    const auto characteristics = number16(pe, 22);
    const auto section_count = number16(pe, 6);
    const auto optional_size = number16(pe, 20);
    const auto header_size = fixed_header + optional_size + section_count * sizeof(IMAGE_SECTION_HEADER);
    return number32(pe, 0) == IMAGE_NT_SIGNATURE && number16(pe, 4) == machine && section_count > 0 &&
        optional_size >= optional_header_prefix && length - offset >= header_size &&
        (characteristics & (IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL)) == IMAGE_FILE_EXECUTABLE_IMAGE &&
        number16(pe, fixed_header) == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        number16(pe, fixed_header + 68) == IMAGE_SUBSYSTEM_WINDOWS_GUI;
}

[[nodiscard]] constexpr std::array<std::uint32_t, 256> make_crc_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t index = 0; index < table.size(); ++index) {
        auto crc = index;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
        table[index] = crc;
    }
    return table;
}

using ReadBlock = bool (*)(void*, std::size_t, std::byte*, std::size_t);
using WriteBlock = bool (*)(void*, const std::byte*, std::size_t);
extern "C" bool easymarkdown_inflate_zip_member(std::size_t encoded, std::size_t decoded, ReadBlock read, WriteBlock write,
    void* context);

class EntryTransfer {
public:
    EntryTransfer(VerifiedPackage& package, const ArchiveEntry& entry, HANDLE output) noexcept
        : package_(package), entry_(entry), output_(output) {}

    [[nodiscard]] std::expected<void, PackageError> run() {
        const bool complete = entry_.method == stored_method ? copy_stored()
            : easymarkdown_inflate_zip_member(entry_.encoded_length, entry_.length, read_block, write_block, this);
        if (!complete) return std::unexpected(io_failed_ ? PackageError::filesystem : PackageError::invalid_zip);
        if (~crc_ != entry_.checksum) return std::unexpected(PackageError::checksum_mismatch);
        return {};
    }

private:
    static bool read_block(void* context, std::size_t offset, std::byte* bytes, std::size_t length) noexcept {
        auto& transfer = *static_cast<EntryTransfer*>(context);
        try {
            if (read_exact(transfer.package_, transfer.entry_.data_offset + offset, {bytes, length})) return true;
        } catch (...) {
            // The inflater must never receive a C++ exception across the callback.
        }
        transfer.io_failed_ = true;
        return false;
    }

    static bool write_block(void* context, const std::byte* bytes, std::size_t length) noexcept {
        return static_cast<EntryTransfer*>(context)->write({bytes, length});
    }

    bool write(std::span<const std::byte> bytes) noexcept {
        constexpr auto crc_table = make_crc_table();
        for (const auto byte : bytes) {
            crc_ = crc_table[(crc_ ^ std::to_integer<unsigned>(byte)) & 0xff] ^ (crc_ >> 8);
        }
        DWORD written{};
        io_failed_ = !WriteFile(output_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size();
        return !io_failed_;
    }

    bool copy_stored() {
        std::array<std::byte, 64 * 1024> buffer;
        for (std::size_t offset = 0; offset < entry_.length;) {
            const auto bytes = std::span(buffer).first(std::min(buffer.size(), entry_.length - offset));
            if (!read_block(this, offset, bytes.data(), bytes.size()) || !write(bytes)) return false;
            offset += bytes.size();
        }
        return true;
    }

    VerifiedPackage& package_;
    const ArchiveEntry& entry_;
    HANDLE output_;
    std::uint32_t crc_{0xffffffffu};
    bool io_failed_{};
};

[[nodiscard]] std::expected<void, PackageError> stage_file(VerifiedPackage& package, const ArchiveEntry& entry,
    const fs::path& destination) {
    const auto raw = CreateFileW(destination.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return std::unexpected(PackageError::filesystem);
    const detail::FileHandle file(raw);
    const auto copied = EntryTransfer(package, entry, file.get()).run();
    if (!copied) return copied;
    if (entry.file == 0 && !matching_image(file.get(), entry.length, package.architecture())) {
        return std::unexpected(PackageError::wrong_executable);
    }
    if (!FlushFileBuffers(file.get())) {
        return std::unexpected(PackageError::filesystem);
    }
    return {};
}

}

StagedUpdate::~StagedUpdate() {
    if (directory_.empty()) {
        return;
    }
    try {
        auto directory = detail::open_directory(directory_);
        if (!directory) {
            return;
        }
        for (const auto file : detail::release_files) {
            if (!DeleteFileW((directory_ / file).c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
                OutputDebugStringW(L"EasyMarkdown: cannot remove an unused staged update file.\n");
            }
        }
        directory.reset();
        if (!RemoveDirectoryW(directory_.c_str())) {
            OutputDebugStringW(L"EasyMarkdown: cannot remove an unused staged update directory.\n");
        }
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown: staged update cleanup failed.\n");
    }
}

StagedUpdate::StagedUpdate(StagedUpdate&& other) noexcept : directory_(std::exchange(other.directory_, {})) {}

std::expected<StagedUpdate, PackageError> stage_update_package(VerifiedPackage& package, const fs::path& same_volume_parent) {
    const auto entries = inspect_archive(package);
    if (!entries) {
        return std::unexpected(entries.error());
    }
    const auto parent = detail::open_directory(same_volume_parent);
    const auto parent_path = parent ? detail::final_directory(parent.get()) : std::nullopt;
    const auto id = detail::unique_id();
    if (!parent_path || !id) {
        return std::unexpected(PackageError::filesystem);
    }
    auto stage_path = *parent_path / (L".easymarkdown-update-" + *id + L".stage");
    if (!CreateDirectoryW(stage_path.c_str(), nullptr)) {
        return std::unexpected(PackageError::filesystem);
    }
    StagedUpdate stage(std::move(stage_path));
    const auto held_stage = detail::open_directory(stage.directory());
    if (!held_stage) {
        return std::unexpected(PackageError::filesystem);
    }
    for (const auto& entry : *entries) {
        if (entry.length == 0) continue;
        const auto output = stage_file(package, entry, stage.directory() / detail::release_files[entry.file]);
        if (!output) {
            return std::unexpected(output.error());
        }
    }
    return stage;
}

}
