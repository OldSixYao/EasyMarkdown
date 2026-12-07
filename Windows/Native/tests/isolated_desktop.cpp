#include <windows.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

struct CloseDesktopOnExit {
    void operator()(HDESK desktop) const noexcept { CloseDesktop(desktop); }
};

using Handle = std::unique_ptr<void, CloseHandleOnExit>;
using Desktop = std::unique_ptr<std::remove_pointer_t<HDESK>, CloseDesktopOnExit>;

int failure(const wchar_t* operation) {
    std::fwprintf(stderr, L"%ls (Windows error %lu).\n", operation, GetLastError());
    return 1;
}

std::wstring user_object_name(HANDLE object) {
    std::array<wchar_t, 256> value{};
    if (!GetUserObjectInformationW(object, UOI_NAME, value.data(), static_cast<DWORD>(sizeof(value)), nullptr)) {
        return {};
    }
    return value.data();
}

std::wstring environment(const wchar_t* name) {
    std::array<wchar_t, 512> buffer{};
    const auto length = GetEnvironmentVariableW(name, buffer.data(), static_cast<DWORD>(buffer.size()));
    return length && length < buffer.size() ? std::wstring(buffer.data(), length) : std::wstring{};
}

std::wstring quote(std::wstring_view argument) {
    std::wstring result(1, L'"');
    std::size_t slashes = 0;
    for (const auto character : argument) {
        if (character == L'\\') {
            ++slashes;
            continue;
        }
        result.append(character == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        result.push_back(character);
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

Handle duplicate_console_output(DWORD number) {
    const auto original = GetStdHandle(number);
    HANDLE copy{};
    if (original && original != INVALID_HANDLE_VALUE && DuplicateHandle(GetCurrentProcess(), original,
            GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
        return Handle(copy);
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    const auto discard = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &attributes, OPEN_EXISTING, 0, nullptr);
    return Handle(discard == INVALID_HANDLE_VALUE ? nullptr : discard);
}

class ProcessAttributes {
public:
    ProcessAttributes() {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        storage_.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            list_ = list;
        }
    }

    ~ProcessAttributes() {
        if (list_) {
            DeleteProcThreadAttributeList(list_);
        }
    }

    [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return list_; }

private:
    std::vector<std::byte> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
};

class TestData {
public:
    explicit TestData(std::wstring_view identity) {
        std::array<wchar_t, MAX_PATH> path{};
        const auto used = GetTempPathW(static_cast<DWORD>(path.size()), path.data());
        if (!used || used >= path.size()) {
            return;
        }
        std::error_code error;
        root_ = std::filesystem::canonical(path.data(), error);
        if (error) {
            return;
        }
        const auto candidate = root_ / identity;
        if (CreateDirectoryW(candidate.c_str(), nullptr)) {
            directory_ = candidate;
        }
    }

    ~TestData() {
        if (directory_.empty()) {
            return;
        }
        std::error_code error;
        const auto actual = std::filesystem::canonical(directory_, error);
        if (!error && actual == directory_ && actual.parent_path() == root_) {
            std::filesystem::remove_all(actual, error);
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return directory_; }

private:
    std::filesystem::path root_;
    std::filesystem::path directory_;
};

int launch(std::wstring& desktop_name, int count, wchar_t** arguments) {
    const Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
        return failure(L"Could not isolate test processes");
    }
    const Handle output = duplicate_console_output(STD_OUTPUT_HANDLE);
    const Handle errors = duplicate_console_output(STD_ERROR_HANDLE);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    const auto raw_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &attributes, OPEN_EXISTING, 0, nullptr);
    if (raw_input == INVALID_HANDLE_VALUE || !output || !errors) {
        if (raw_input != INVALID_HANDLE_VALUE) { CloseHandle(raw_input); }
        return failure(L"Could not prepare test output");
    }
    const Handle input(raw_input);
    std::array inherited{input.get(), output.get(), errors.get()};
    ProcessAttributes process_attributes;
    if (!process_attributes.get() || !UpdateProcThreadAttribute(process_attributes.get(), 0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), sizeof(inherited), nullptr, nullptr)) {
        return failure(L"Could not restrict inherited test handles");
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.lpDesktop = desktop_name.data();
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.StartupInfo.hStdError = errors.get();
    startup.lpAttributeList = process_attributes.get();

    auto command_line = quote(arguments[0]);
    for (int index = 1; index < count; ++index) {
        command_line.append(L" ").append(quote(arguments[index]));
    }
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(arguments[0], command_line.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
            &startup.StartupInfo, &process)) {
        return failure(L"Could not start a test on the isolated desktop");
    }
    const Handle child(process.hProcess);
    const Handle thread(process.hThread);
    if (!AssignProcessToJobObject(job.get(), child.get()) || ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD error = GetLastError();
        TerminateProcess(child.get(), 1);
        SetLastError(error);
        return failure(L"Could not start the isolated test job");
    }
    constexpr DWORD timeout_ms = 85000;
    if (WaitForSingleObject(child.get(), timeout_ms) != WAIT_OBJECT_0) {
        TerminateJobObject(job.get(), 1);
        std::fputws(L"The isolated test did not finish.\n", stderr);
        return 1;
    }
    DWORD code{};
    return GetExitCodeProcess(child.get(), &code) ? static_cast<int>(code) : failure(L"Could not read test exit code");
}

int verify() {
    const auto expected = environment(L"EASYMARKDOWN_TEST_DESKTOP");
    const Desktop input(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
    const auto active = input ? user_object_name(input.get()) : environment(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    const auto current = user_object_name(GetThreadDesktop(GetCurrentThreadId()));
    if (expected.empty() || active.empty() || current != expected || current == active) {
        std::fputws(L"The test has no verified separation from the input desktop.\n", stderr);
        return 1;
    }
    const HWND test_window = CreateWindowExW(0, L"STATIC", L"EasyMarkdown isolation test", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 240, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!test_window) {
        return failure(L"Could not create a window on the isolated desktop");
    }
    ShowWindow(test_window, SW_SHOWNOACTIVATE);
    const bool isolated = IsWindowVisible(test_window) && GetForegroundWindow() != test_window;
    DestroyWindow(test_window);
    if (!isolated) {
        std::fputws(L"The isolated window check failed.\n", stderr);
        return 1;
    }
    std::wprintf(L"Test window desktop: %ls. Input desktop: %ls.\n", current.c_str(), active.c_str());
    return 0;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    if (count == 2 && std::wstring_view(arguments[1]) == L"--verify") {
        return verify();
    }
    if (count < 2) {
        std::fputws(L"Pass the full executable path followed by its arguments.\n", stderr);
        return 1;
    }
    const Desktop input(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
    const auto input_name = input ? user_object_name(input.get()) : std::wstring{};
    if (input_name.empty()) {
        return failure(L"Could not identify the Windows input desktop");
    }
    auto name = L"EasyMarkdownTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const Desktop desktop(CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr));
    if (!desktop || user_object_name(desktop.get()) != name || input_name == name) {
        return failure(L"Could not create a separate Windows test desktop");
    }
    const TestData data(name);
    if (data.path().empty() || !SetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DATA", data.path().c_str()) ||
        !SetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DESKTOP", name.c_str()) ||
        !SetEnvironmentVariableW(L"EASYMARKDOWN_TEST_INPUT_DESKTOP", input_name.c_str())) {
        return failure(L"Could not create isolated test data");
    }
    // The new desktop is never switched to the input surface.
    return launch(name, count - 1, arguments + 1);
}
