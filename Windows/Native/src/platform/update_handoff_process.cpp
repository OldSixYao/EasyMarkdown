#include "platform/update_handoff_internal.h"

#include <TlHelp32.h>

#include <algorithm>
#include <limits>
#include <vector>

namespace easymarkdown::platform::updates::handoff {
namespace {

using Buffer = std::array<unsigned char, 64 * 1024>;

class ProcessAttributes {
public:
    explicit ProcessAttributes(std::span<HANDLE> handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size) {
            return;
        }
        storage_.resize(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            list_ = list;
            ready_ = UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                handles.data(), handles.size_bytes(), nullptr, nullptr) != FALSE;
        }
    }

    ~ProcessAttributes() {
        if (list_) {
            DeleteProcThreadAttributeList(list_);
        }
    }

    [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return ready_ ? list_ : nullptr; }

private:
    std::vector<std::byte> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
    bool ready_{};
};

[[nodiscard]] bool bounded_size(HANDLE file) noexcept {
    LARGE_INTEGER length{};
    return GetFileSizeEx(file, &length) && length.QuadPart > 0 &&
        static_cast<std::uint64_t>(length.QuadPart) <= maximum_package_bytes;
}

[[nodiscard]] bool hexadecimal(wchar_t character) noexcept {
    return (character >= L'0' && character <= L'9') || (character >= L'a' && character <= L'f') ||
        (character >= L'A' && character <= L'F');
}

[[nodiscard]] FileHandle snapshot_processes() noexcept {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    return snapshot == INVALID_HANDLE_VALUE ? FileHandle{} : FileHandle(snapshot);
}

}

std::optional<fs::path> running_image(HANDLE process, DWORD format) {
    std::wstring path(32'768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (process) {
        if (!QueryFullProcessImageNameW(process, format, path.data(), &length)) {
            return std::nullopt;
        }
    } else {
        length = GetModuleFileNameW(nullptr, path.data(), length);
    }
    if (length == 0 || length >= path.size()) {
        return std::nullopt;
    }
    path.resize(length);
    return fs::path(std::move(path));
}

bool same_path(const fs::path& left, const fs::path& right) noexcept {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

FileHandle open_image(const fs::path& path) {
    if (!path.is_absolute()) {
        return {};
    }
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return {};
    }
    FileHandle file(raw);
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
        (attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || !bounded_size(file.get())) {
        return {};
    }
    return file;
}

std::optional<FILE_ID_INFO> file_identity(HANDLE image) {
    FILE_ID_INFO result{};
    if (image && GetFileInformationByHandleEx(image, FileIdInfo, &result, sizeof(result))) {
        return result;
    }
    return std::nullopt;
}

bool same_file(const FILE_ID_INFO& left, const FILE_ID_INFO& right) noexcept {
    return left.VolumeSerialNumber == right.VolumeSerialNumber &&
        std::ranges::equal(left.FileId.Identifier, right.FileId.Identifier);
}

bool same_image_bytes(HANDLE left, HANDLE right) {
    if (!SetFilePointerEx(left, {}, nullptr, FILE_BEGIN) || !SetFilePointerEx(right, {}, nullptr, FILE_BEGIN)) {
        return false;
    }
    Buffer left_bytes{}, right_bytes{};
    while (true) {
        DWORD left_read{}, right_read{};
        if (!ReadFile(left, left_bytes.data(), static_cast<DWORD>(left_bytes.size()), &left_read, nullptr) ||
            !ReadFile(right, right_bytes.data(), static_cast<DWORD>(right_bytes.size()), &right_read, nullptr) ||
            left_read != right_read || !std::equal(left_bytes.begin(), left_bytes.begin() + left_read, right_bytes.begin())) {
            return false;
        }
        if (left_read == 0) {
            return true;
        }
    }
}

bool copy_file(const fs::path& source, const fs::path& destination) {
    const auto input = open_image(source);
    if (!input) {
        return false;
    }
    const auto raw = CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return false;
    }
    const FileHandle output(raw);
    Buffer bytes{};
    while (true) {
        DWORD length{}, written{};
        if (!ReadFile(input.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &length, nullptr)) {
            return false;
        }
        if (!length) {
            return FlushFileBuffers(output.get()) != FALSE;
        }
        if (!WriteFile(output.get(), bytes.data(), length, &written, nullptr) || length != written) {
            return false;
        }
    }
}

bool valid_stage(const fs::path& directory) {
    const auto leaf = directory.filename().native();
    if (!directory.is_absolute() || !std::wstring_view(leaf).starts_with(staging_prefix) ||
        !std::wstring_view(leaf).ends_with(staging_suffix) || leaf.size() != staging_prefix.size() + 38 + staging_suffix.size()) {
        return false;
    }
    const auto id = std::wstring_view(leaf).substr(staging_prefix.size(), 38);
    if (id.front() != L'{' || id.back() != L'}') {
        return false;
    }
    for (std::size_t index = 1; index < id.size() - 1; ++index) {
        const bool dash = index == 9 || index == 14 || index == 19 || index == 24;
        if (dash ? id[index] != L'-' : !hexadecimal(id[index])) {
            return false;
        }
    }
    return true;
}

void remove_staging_files(const fs::path& directory, bool include_helper) noexcept {
    try {
        if (!valid_stage(directory)) {
            return;
        }
        auto held = detail::open_directory(directory);
        if (!held) {
            return;
        }
        DeleteFileW((directory / package_name).c_str());
        if (include_helper) {
            DeleteFileW((directory / executable_name).c_str());
            held.reset();
            RemoveDirectoryW(directory.c_str());
        }
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown: update-helper cleanup failed.\n");
    }
}

bool is_parent_process(HANDLE candidate) noexcept {
    const auto pid = GetProcessId(candidate);
    const auto own_pid = GetCurrentProcessId();
    if (!pid || pid == own_pid) {
        return false;
    }
    const auto processes = snapshot_processes();
    if (!processes) {
        return false;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(processes.get(), &entry)) {
        return false;
    }
    do {
        if (entry.th32ProcessID == own_pid) {
            return entry.th32ParentProcessID == pid;
        }
    } while (Process32NextW(processes.get(), &entry));
    return false;
}

bool installation_available(const fs::path& native_image, HANDLE expected_parent) {
    const auto parent_pid = GetProcessId(expected_parent);
    const auto own_pid = GetCurrentProcessId();
    const auto processes = snapshot_processes();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!parent_pid || !processes || !Process32FirstW(processes.get(), &entry)) {
        return false;
    }
    do {
        if (entry.th32ProcessID == own_pid || entry.th32ProcessID == parent_pid ||
            CompareStringOrdinal(entry.szExeFile, -1, executable_name, -1, TRUE) != CSTR_EQUAL) {
            continue;
        }
        const FileHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID));
        if (!process) {
            if (GetLastError() == ERROR_INVALID_PARAMETER) { // Exited after the snapshot.
                continue;
            }
            return false;
        }
        if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
            continue;
        }
        const auto path = running_image(process.get(), PROCESS_NAME_NATIVE);
        if (!path || same_path(*path, native_image)) {
            return false;
        }
    } while (Process32NextW(processes.get(), &entry));
    return GetLastError() == ERROR_NO_MORE_FILES;
}

std::wstring handle_argument(HANDLE handle) {
    return std::to_wstring(reinterpret_cast<std::uintptr_t>(handle));
}

FileHandle inherited_handle(std::wstring_view argument) noexcept {
    if (argument.empty() || argument.front() == L'0') {
        return {};
    }
    std::uintptr_t number = 0;
    for (const auto character : argument) {
        if (character < L'0' || character > L'9') {
            return {};
        }
        const auto digit = static_cast<unsigned>(character - L'0');
        if (number > (std::numeric_limits<std::uintptr_t>::max() - digit) / 10) {
            return {};
        }
        number = number * 10 + digit;
    }
    const auto raw = reinterpret_cast<HANDLE>(number);
    DWORD flags{};
    if (!raw || raw == INVALID_HANDLE_VALUE || !GetHandleInformation(raw, &flags) || !(flags & HANDLE_FLAG_INHERIT)) {
        return {};
    }
    return FileHandle(raw);
}

FileHandle share_handle(HANDLE handle, DWORD access) {
    HANDLE duplicate{};
    const auto process = GetCurrentProcess();
    if (!DuplicateHandle(process, handle, process, &duplicate, access, TRUE, 0)) {
        return {};
    }
    return FileHandle(duplicate);
}

FileHandle launch_process(const fs::path& image, std::wstring_view arguments, std::span<HANDLE> handles) {
    ProcessAttributes attributes(handles);
    if (!attributes.get()) {
        return {};
    }
    auto command = L"\"" + image.native() + L"\" " + std::wstring(arguments);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes.get();
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
            image.parent_path().c_str(), &startup.StartupInfo, &child)) {
        return {};
    }
    const FileHandle thread(child.hThread);
    return FileHandle(child.hProcess);
}

}
