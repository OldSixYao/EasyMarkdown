#include "platform/draft_store_io.h"
#include "platform/draft_store.h"
#include "platform/localization.h"

#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <climits>

namespace easymarkdown::platform {

std::expected<std::filesystem::path, document::FileError> workspace_data_directory() {
    PWSTR raw{};
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> base(raw, &CoTaskMemFree);
    if (FAILED(result) || !base) {
        return workspace_storage::failure(document::FileErrorKind::io, L"无法找到应用数据目录。");
    }
    return std::filesystem::path(base.get()) / L"EasyMarkdown";
}

namespace workspace_storage {
namespace {

using document::FileErrorKind;

constexpr DWORD lock_timeout_ms = 2'000;
constexpr DWORD lock_retry_ms = 15;

bool missing(DWORD error) noexcept {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool regular_file(HANDLE handle) noexcept {
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    return GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandleEx(handle,
        FileAttributeTagInfo, &attributes, sizeof(attributes)) != FALSE &&
        (attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) == 0;
}

bool acquire_record_lock(HANDLE handle) noexcept {
    const auto started = GetTickCount64();
    OVERLAPPED offset{};
    while (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &offset)) {
        if (GetLastError() != ERROR_LOCK_VIOLATION || GetTickCount64() - started >= lock_timeout_ms) {
            return false;
        }
        Sleep(lock_retry_ms);
    }
    return true;
}

std::unexpected<document::FileError> invalid_utf8() {
    return failure(FileErrorKind::invalid_text, L"应用数据包含无效的文字编码。");
}

} // namespace

void CloseHandleDeleter::operator()(HANDLE handle) const noexcept {
    CloseHandle(handle);
}

std::unexpected<document::FileError> failure(FileErrorKind kind, PCWSTR message) {
    return std::unexpected(document::FileError{kind, tr(message), std::nullopt});
}

Result<fs::path> normalized_document_path(const fs::path& path) {
    const auto input = std::wstring_view(path.native());
    if (input.empty() || input.find_first_of(std::wstring_view(L"\0\r\n", 3)) != std::wstring_view::npos) {
        return failure(FileErrorKind::invalid_text, L"应用记录需要有效的文档路径。");
    }
    std::error_code error;
    auto normalized = fs::absolute(path, error).lexically_normal().make_preferred();
    if (error || !normalized.is_absolute() || !normalized.has_filename() || normalized.native().size() >= 32'768) {
        return failure(FileErrorKind::invalid_text, L"应用记录需要有效的文档路径。");
    }
    return normalized;
}

Result<std::string> path_key(const fs::path& normalized_path) {
    const auto& text = normalized_path.native();
    const auto length = static_cast<int>(text.size());
    const int units = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), length,
        nullptr, 0, nullptr, nullptr, 0);
    if (units <= 0) {
        return invalid_utf8();
    }
    std::wstring folded(static_cast<std::size_t>(units), L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), length,
        folded.data(), units, nullptr, nullptr, 0) != units) {
        return invalid_utf8();
    }
    auto key = encode_utf8(folded);
    if (key && key->size() > maximum_path_bytes) {
        return failure(FileErrorKind::too_large, L"文档路径过长。");
    }
    return key;
}

Result<std::string> encode_utf8(std::wstring_view text) {
    if (text.empty()) {
        return std::string{};
    }
    if (text.size() > INT_MAX || text.find(L'\0') != std::wstring_view::npos) {
        return invalid_utf8();
    }
    const auto length = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes == 0) {
        return invalid_utf8();
    }
    std::string encoded(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
        encoded.data(), bytes, nullptr, nullptr) != bytes) {
        return invalid_utf8();
    }
    return encoded;
}

Result<std::wstring> decode_utf8(std::string_view text) {
    if (text.empty()) {
        return std::wstring{};
    }
    if (text.size() > INT_MAX || text.find('\0') != std::string_view::npos) {
        return invalid_utf8();
    }
    const auto length = static_cast<int>(text.size());
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (units == 0) {
        return invalid_utf8();
    }
    std::wstring decoded(static_cast<std::size_t>(units), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, decoded.data(), units) != units) {
        return invalid_utf8();
    }
    return decoded;
}

bool valid_utf8(std::string_view text) noexcept {
    return text.empty() || (text.size() <= INT_MAX && text.find('\0') == std::string_view::npos &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) != 0);
}

Result<OwnedHandle> lock(const fs::path& directory, PCWSTR filename) {
    std::error_code error;
    if (directory.empty() || (!fs::create_directories(directory, error) && error)) {
        return failure(FileErrorKind::io, L"无法创建应用数据目录。");
    }
    const auto path = directory / filename;
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return failure(FileErrorKind::io, L"无法锁定应用数据。");
    }
    OwnedHandle handle(raw);
    if (!regular_file(raw) || !acquire_record_lock(raw)) {
        return failure(FileErrorKind::io, L"无法锁定应用数据。");
    }
    return handle;
}

Result<std::optional<std::string>> read_file(const fs::path& path, std::size_t limit,
    std::optional<std::size_t> prefix) {
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        if (missing(GetLastError())) {
            return std::nullopt;
        }
        return failure(FileErrorKind::io, L"无法打开应用数据。");
    }
    const OwnedHandle handle(raw);
    LARGE_INTEGER size{};
    if (!regular_file(raw) || !GetFileSizeEx(raw, &size) || size.QuadPart < 0) {
        return failure(FileErrorKind::io, L"无法查询应用数据大小。");
    }
    if (static_cast<std::uint64_t>(size.QuadPart) > limit) {
        return failure(FileErrorKind::too_large, L"应用数据超出大小上限。");
    }
    const auto length = static_cast<std::size_t>(size.QuadPart);
    std::string result(prefix ? std::min(length, *prefix) : length, '\0');
    for (std::size_t offset = 0; offset < result.size();) {
        DWORD received{};
        const auto remaining = static_cast<DWORD>(std::min<std::size_t>(result.size() - offset, MAXDWORD));
        if (!ReadFile(raw, result.data() + offset, remaining, &received, nullptr) || received == 0) {
            return failure(FileErrorKind::io, L"无法完整读取应用数据。");
        }
        offset += received;
    }
    return result;
}

Result<void> write_atomic(const fs::path& target, PCWSTR pending_name, std::span<const std::string_view> parts) {
    const auto pending = target.parent_path() / pending_name;
    // The caller holds the storage lock. The previous process may have exited before installing its pending file.
    if (!DeleteFileW(pending.c_str()) && !missing(GetLastError())) {
        return failure(FileErrorKind::io, L"无法清理应用临时文件。");
    }
    const HANDLE raw = CreateFileW(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return failure(FileErrorKind::io, L"无法创建应用临时文件。");
    }
    OwnedHandle handle(raw);
    bool complete = true;
    for (const auto part : parts) {
        if (part.empty()) {
            continue;
        }
        DWORD written{};
        complete = part.size() <= MAXDWORD && WriteFile(raw, part.data(), static_cast<DWORD>(part.size()),
            &written, nullptr) && written == part.size();
        if (!complete) {
            break;
        }
    }
    complete = complete && FlushFileBuffers(raw);
    handle.reset();
    if (!complete || !MoveFileExW(pending.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(pending.c_str());
        return failure(FileErrorKind::io, L"无法保存应用数据。");
    }
    return {};
}

Result<bool> remove_file(const fs::path& path) {
    if (DeleteFileW(path.c_str())) {
        return true;
    }
    if (missing(GetLastError())) {
        return false;
    }
    return failure(FileErrorKind::io, L"无法删除应用记录。");
}

} // namespace workspace_storage
} // namespace easymarkdown::platform
