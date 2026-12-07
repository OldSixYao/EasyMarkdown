#include "platform/document_storage.h"
#include "platform/localization.h"

#include <Windows.h>
#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

namespace easymarkdown::platform {
namespace {

using document::FileError;
using document::FileErrorKind;
using document::FileVersion;
using document::SaveResult;
using document::maximum_file_bytes;
namespace fs = std::filesystem;

struct CloseFile {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

struct DestroyHash {
    void operator()(BCRYPT_HASH_HANDLE hash) const noexcept { BCryptDestroyHash(hash); }
};

using FileHandle = std::unique_ptr<void, CloseFile>;
using HashHandle = std::unique_ptr<void, DestroyHash>;

struct OpenFile {
    FileHandle handle;
    std::size_t length;
};

struct StagingPaths {
    fs::path temporary;
    fs::path backup;
};

class TemporaryFile {
public:
    explicit TemporaryFile(const fs::path& path) : path_(path) {}
    ~TemporaryFile() {
        if (created_) {
            DeleteFileW(path_.c_str());
        }
    }

    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;

    [[nodiscard]] const fs::path& path() const { return path_; }
    void mark_created() noexcept { created_ = true; }
    void mark_installed() noexcept { created_ = false; }

private:
    const fs::path& path_;
    bool created_{false};
};

bool missing_file(DWORD status) {
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

std::unexpected<FileError> windows_error(std::wstring_view action, DWORD status,
    std::optional<fs::path> recovery = std::nullopt) {
    wchar_t detail[512]{};
    const auto length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, status, 0, detail, static_cast<DWORD>(std::size(detail)), nullptr);
    const auto message = std::wstring_view(detail, length);
    const auto last = message.find_last_not_of(L"\r\n ");
    auto text = std::wstring(tr(action));
    if (last != std::wstring_view::npos) {
        text.append(L"\n").append(message.substr(0, last + 1));
    } else {
        text.append(tr_format(L"（系统错误 {0}）", {std::to_wstring(status)}));
    }
    return std::unexpected(FileError{FileErrorKind::io, std::move(text), std::move(recovery)});
}

std::unexpected<FileError> hash_error() {
    return std::unexpected(FileError{FileErrorKind::io, tr(L"无法校验文件内容。"), std::nullopt});
}

std::unexpected<FileError> too_large() {
    return std::unexpected(FileError{FileErrorKind::too_large,
        platform::tr_format(L"当前版本支持不超过 {0} MiB 的文本文件。",
            {std::to_wstring(document::maximum_file_mebibytes)}), std::nullopt});
}

std::unexpected<FileError> changed_during_read() {
    return std::unexpected(FileError{FileErrorKind::changed,
        tr(L"读取期间文件发生变化，请重新打开。"), std::nullopt});
}

std::unexpected<FileError> deleted_on_disk() {
    return std::unexpected(FileError{FileErrorKind::changed,
        tr(L"文件已被移动或删除。请将当前内容另存为。"), std::nullopt});
}

std::expected<OpenFile, FileError> open_file(const fs::path& path, DWORD access = GENERIC_READ, DWORD flags = 0) {
    // Sharing permits renames, and excludes a writer for the lifetime of the read handle.
    const auto raw = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | flags, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        const auto status = GetLastError();
        if (missing_file(status)) {
            return std::unexpected(FileError{FileErrorKind::missing, tr(L"找不到文件。"), std::nullopt});
        }
        return windows_error(L"无法打开文件。", status);
    }
    FileHandle handle(raw);
    if (GetFileType(handle.get()) != FILE_TYPE_DISK) {
        return std::unexpected(FileError{FileErrorKind::io, tr(L"请选择普通文件。"), std::nullopt});
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(handle.get(), &length)) {
        return windows_error(L"无法查询文件大小。", GetLastError());
    }
    if (static_cast<unsigned long long>(length.QuadPart) > maximum_file_bytes) {
        return too_large();
    }
    return OpenFile{std::move(handle), static_cast<std::size_t>(length.QuadPart)};
}

std::expected<DocumentBytes, FileError> read_open_file(const OpenFile& file, bool include_content) {
    BCRYPT_HASH_HANDLE raw_hash{};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &raw_hash, nullptr, 0, nullptr, 0, 0))) {
        return hash_error();
    }
    const HashHandle hash(raw_hash);
    DocumentBytes result{std::string(include_content ? file.length : 0, '\0'), {}};
    std::array<unsigned char, 64 * 1024> scratch;
    std::size_t position = 0;
    while (position < file.length) {
        const auto request = static_cast<DWORD>(std::min(scratch.size(), file.length - position));
        auto* target = include_content ? reinterpret_cast<unsigned char*>(result.bytes.data() + position) : scratch.data();
        DWORD received{};
        if (!ReadFile(file.handle.get(), target, request, &received, nullptr)) {
            return windows_error(L"无法读取文件。", GetLastError());
        }
        if (received == 0) {
            return changed_during_read();
        }
        if (!BCRYPT_SUCCESS(BCryptHashData(hash.get(), target, received, 0))) {
            return hash_error();
        }
        position += received;
    }
    DWORD extra{};
    if (!ReadFile(file.handle.get(), scratch.data(), 1, &extra, nullptr)) {
        const auto status = GetLastError();
        if (status != ERROR_HANDLE_EOF) {
            return windows_error(L"无法核对文件大小。", status);
        }
    }
    if (extra != 0) {
        return changed_during_read();
    }
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.get(), result.version.data(),
            static_cast<ULONG>(result.version.size()), 0))) {
        return hash_error();
    }
    return result;
}

std::expected<FileVersion, FileError> hash_bytes(std::string_view bytes) {
    FileVersion version{};
    auto* data = reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data()));
    unsigned char empty{};
    // BCryptHash takes a mutable pointer but reads its input.
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.empty() ? &empty : data,
            static_cast<ULONG>(bytes.size()), version.data(), static_cast<ULONG>(version.size())))) {
        return hash_error();
    }
    return version;
}

std::expected<StagingPaths, FileError> make_staging_paths(const fs::path& directory) {
    GUID guid{};
    wchar_t token[39]{};
    if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, token, static_cast<int>(std::size(token))) == 0) {
        return std::unexpected(FileError{FileErrorKind::io, tr(L"无法生成临时文件名。"), std::nullopt});
    }
    const std::wstring base = std::wstring(L"easymarkdown-").append(token + 1, 36);
    return StagingPaths{directory / (L"." + base + L".tmp"), directory / (base + L".bak")};
}

std::expected<void, FileError> write_temporary(TemporaryFile& temporary, std::string_view bytes) {
    const auto raw = CreateFileW(temporary.path().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return windows_error(L"无法在目标目录创建临时文件。", GetLastError());
    }
    const FileHandle handle(raw);
    temporary.mark_created();
    if (!bytes.empty()) {
        DWORD written{};
        const auto length = static_cast<DWORD>(bytes.size());
        if (!WriteFile(handle.get(), bytes.data(), length, &written, nullptr)) {
            return windows_error(L"无法写入临时文件。", GetLastError());
        }
        if (written != length) {
            return windows_error(L"临时文件写入不完整。", ERROR_WRITE_FAULT);
        }
    }
    if (!FlushFileBuffers(handle.get())) {
        return windows_error(L"无法完成临时文件写入。", GetLastError());
    }
    return {};
}

std::expected<void, FileError> validate_expected(const fs::path& path, const FileVersion& expected_version) {
    const auto current = read_document_version(path);
    if (!current && current.error().kind != FileErrorKind::too_large) {
        return std::unexpected(current.error());
    }
    if (current && !*current) {
        return deleted_on_disk();
    }
    if (!current || **current != expected_version) {
        return std::unexpected(FileError{FileErrorKind::changed,
            tr(L"磁盘上的文件已变化。请重新加载，或将当前内容另存为。"), std::nullopt});
    }
    return {};
}

std::expected<void, FileError> install_new(const fs::path& path, TemporaryFile& temporary) {
    if (!MoveFileExW(temporary.path().c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const auto status = GetLastError();
        if (status == ERROR_ALREADY_EXISTS || status == ERROR_FILE_EXISTS
            || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return std::unexpected(FileError{FileErrorKind::already_exists,
                tr(L"目标文件已存在，请选择另一个文件名。"), std::nullopt});
        }
        return windows_error(L"无法保存新文件。", status);
    }
    temporary.mark_installed();
    return {};
}

std::expected<SaveResult, FileError> replace_existing(const fs::path& path, TemporaryFile& temporary,
    const fs::path& backup, const FileVersion& expected_version, const FileVersion& new_version) {
    if (!ReplaceFileW(path.c_str(), temporary.path().c_str(), backup.c_str(), 0, nullptr, nullptr)) {
        const auto status = GetLastError();
        if (GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return windows_error(L"保存未完成。原文件已保留在备份。", status, backup);
        }
        if (missing_file(status)) {
            return deleted_on_disk();
        }
        return windows_error(L"无法替换原文件。", status);
    }
    temporary.mark_installed();
    if (remove_verified_backup(backup, expected_version)) {
        return SaveResult{new_version, std::nullopt};
    }
    return SaveResult{new_version, backup};
}

}

bool remove_verified_backup(const fs::path& path, const FileVersion& expected_version) {
    const auto file = open_file(path, GENERIC_READ | DELETE, FILE_FLAG_OPEN_REPARSE_POINT);
    if (!file) {
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(file->handle.get(), FileAttributeTagInfo, &attributes, sizeof(attributes))
        || (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }
    const auto contents = read_open_file(*file, false);
    if (!contents || contents->version != expected_version) {
        return false;
    }
    // Keep denying write access until this verified backup is marked for deletion by handle.
    FILE_DISPOSITION_INFO disposition{TRUE};
    return SetFileInformationByHandle(file->handle.get(), FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
}

std::expected<DocumentBytes, FileError> read_document_bytes(const fs::path& path) {
    const auto file = open_file(path);
    if (!file) {
        return std::unexpected(file.error());
    }
    return read_open_file(*file, true);
}

std::expected<std::optional<FileVersion>, FileError> read_document_version(const fs::path& path) {
    const auto file = open_file(path);
    if (!file) {
        if (file.error().kind == FileErrorKind::missing) {
            return std::nullopt;
        }
        return std::unexpected(file.error());
    }
    const auto contents = read_open_file(*file, false);
    if (!contents) {
        return std::unexpected(contents.error());
    }
    return contents->version;
}

std::expected<SaveResult, FileError> save_document_bytes(const fs::path& path, std::string_view bytes,
    std::optional<FileVersion> expected_version, const std::function<void()>& before_install) {
    if (bytes.size() > maximum_file_bytes) {
        return too_large();
    }
    if (path.empty()) {
        return std::unexpected(FileError{FileErrorKind::io, tr(L"没有指定文件名。"), std::nullopt});
    }
    std::error_code error;
    const auto absolute = fs::absolute(path, error);
    if (error || !absolute.has_filename()) {
        return std::unexpected(FileError{FileErrorKind::io, tr(L"无法找到目标目录。"), std::nullopt});
    }
    const auto new_version = hash_bytes(bytes);
    if (!new_version) {
        return std::unexpected(new_version.error());
    }
    if (expected_version == *new_version) {
        const auto valid = validate_expected(absolute, *expected_version);
        if (!valid) {
            return std::unexpected(valid.error());
        }
        return SaveResult{*new_version, std::nullopt};
    }
    const auto names = make_staging_paths(absolute.parent_path());
    if (!names) {
        return std::unexpected(names.error());
    }
    TemporaryFile temporary(names->temporary);
    if (auto write = write_temporary(temporary, bytes); !write) {
        return std::unexpected(std::move(write.error()));
    }
    if (expected_version) {
        if (auto valid = validate_expected(absolute, *expected_version); !valid) {
            return std::unexpected(std::move(valid.error()));
        }
    }
    if (before_install) {
        before_install();
    }
    if (expected_version) {
        return replace_existing(absolute, temporary, names->backup, *expected_version, *new_version);
    }
    if (auto install = install_new(absolute, temporary); !install) {
        return std::unexpected(std::move(install.error()));
    }
    return SaveResult{*new_version, std::nullopt};
}

}
