#include "app/window_commands.h"
#include "platform/localization.h"
#include "platform/preferences.h"

#include <windows.h>

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using easymarkdown::platform::AppLanguage;
using easymarkdown::platform::set_ui_language;
using easymarkdown::platform::tr;
using easymarkdown::platform::tr_format;
using namespace std::string_view_literals;

void expect(bool condition, const char* detail) {
    if (!condition) {
        throw std::runtime_error(detail);
    }
}

void simplified_is_the_initial_language() {
    expect(tr(L"打开文件") == L"打开文件"sv, "default native file picker title");
    set_ui_language(AppLanguage::simplified_chinese);
    expect(tr(L"保存(&S)\tCtrl+S") == L"保存(&S)\tCtrl+S"sv, "explicit simplified menu text");
}

void english_covers_distinct_surfaces() {
    set_ui_language(AppLanguage::english);
    expect(tr(L"保存(&S)\tCtrl+S") == L"&Save\tCtrl+S"sv, "menu accelerator preserves shortcut");
    expect(tr(L"文档大纲") == L"Document Outline"sv, "outline label");
    expect(tr(L"未保存的更改") == L"Unsaved Changes"sv, "prompt title");
    expect(tr(L"恢复草稿") == L"Recover Draft"sv, "draft recovery action");
    expect(tr(L"阅读正文") == L"Document content"sv, "reader automation name");
    expect(tr_format(L"当前版本支持不超过 {0} MiB 的文本文件。", {L"24"}) == L"Text files up to 24 MiB are supported."sv,
        "file limit message");
    expect(tr(L"无法保存应用数据。") == L"Could not save app data."sv, "workspace IO failure");
}

void traditional_chinese_uses_established_terminology() {
    set_ui_language(AppLanguage::traditional_chinese);
    expect(tr(L"保存") == L"儲存"sv, "traditional save terminology");
    expect(tr(L"另存为(&A)") == L"另存為(&A)"sv, "traditional command accelerator");
    expect(tr(L"文档大纲") == L"文件大綱"sv, "traditional outline terminology");
    expect(tr(L"当前是只读模式，是否开始编辑？") == L"目前是唯讀模式，是否開始編輯？"sv,
        "traditional read-only prompt");
    expect(tr(L"正在加载图片…") == L"正在載入圖片…"sv, "traditional reader image status");
}

void preserves_unknown_text_and_view_boundaries() {
    set_ui_language(AppLanguage::english);
    const wchar_t unknown[]{L"不在目录中的字串：中文 \U0001F642"};
    expect(tr(unknown) == unknown, "unknown null-terminated strings preserve the incoming pointer");
    expect(tr(nullptr) == nullptr, "nullable Win32 pointer is preserved");
    const auto lookup = L"【保存】"sv.substr(1, 2);
    expect(tr(lookup) == L"Save"sv, "string view lookup uses its length");
    set_ui_language(AppLanguage::system);
    expect(tr(lookup) == lookup, "unresolved system is a fallback to the source language");
}

void formats_dynamic_text_without_reinterpreting_arguments() {
    set_ui_language(AppLanguage::english);
    expect(tr_format(L"共 {0} 处", {L"14"}) == L"Matches: 14", "localized match count");
    expect(tr_format(L"版本 {0}（构建号 {1}）", {L"0.1.47", L"48"}) == L"Version 0.1.47 (build 48)",
        "localized version and build number");
    expect(tr_format(L"打开文件失败：{0}", {L"C:\\文件\\{1}\U0001F642.md"}) ==
        L"Could not open file: C:\\文件\\{1}\U0001F642.md", "argument remains literal and keeps its Unicode text");
    expect(tr_format(L"{1} {0} {1} {7}", {L"first", L"second"}) == L"second first second {7}",
        "ordered, repeated and missing positional arguments");
}

std::wstring environment(const wchar_t* variable) {
    std::array<wchar_t, 512> buffer{};
    const auto length = GetEnvironmentVariableW(variable, buffer.data(), static_cast<DWORD>(buffer.size()));
    return length != 0 && length < buffer.size() ? std::wstring(buffer.data(), length) : std::wstring{};
}

std::wstring desktop_name(HDESK desktop) {
    std::array<wchar_t, 256> buffer{};
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, buffer.data(),
        static_cast<DWORD>(sizeof(buffer)), nullptr) ? std::wstring(buffer.data()) : std::wstring{};
}

std::filesystem::path isolated_preferences() {
    namespace fs = std::filesystem;
    const auto expected = environment(L"EASYMARKDOWN_TEST_DESKTOP");
    const HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const auto active = input ? desktop_name(input) : environment(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    if (input) {
        CloseDesktop(input);
    }
    const auto current = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    expect(!expected.empty() && !active.empty() && current == expected && current != active,
        "desktop localization requires the isolated test launcher");
    const fs::path fixture = environment(L"EASYMARKDOWN_TEST_DATA");
    const auto temp = fs::canonical(fs::temp_directory_path());
    expect(fixture == temp / expected && expected.starts_with(L"EasyMarkdownTest-") &&
        fixture == fs::canonical(fixture), "could not verify the isolated preference location");
    return fixture / L"preferences.ini";
}

class AppProcess {
public:
    explicit AppProcess(const wchar_t* executable) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        expect(CreateProcessW(executable, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE,
            "could not start EasyMarkdown");
        CloseHandle(process.hThread);
        process_ = process.hProcess;
        pid_ = process.dwProcessId;
    }

    ~AppProcess() {
        if (running()) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 5000);
        }
        CloseHandle(process_);
    }

    AppProcess(const AppProcess&) = delete;
    AppProcess& operator=(const AppProcess&) = delete;

    [[nodiscard]] bool running() const noexcept { return WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }
    [[nodiscard]] DWORD pid() const noexcept { return pid_; }

    void close(HWND window) const {
        expect(PostMessageW(window, WM_CLOSE, 0, 0) != FALSE, "could not close EasyMarkdown");
        expect(WaitForSingleObject(process_, 5000) == WAIT_OBJECT_0, "EasyMarkdown did not close");
        DWORD code{};
        expect(GetExitCodeProcess(process_, &code) && code == 0, "EasyMarkdown exited unsuccessfully");
    }

private:
    HANDLE process_{};
    DWORD pid_{};
};

HWND wait_for_window(const AppProcess& app, const wchar_t* class_name, const wchar_t* title) {
    const auto start = GetTickCount64();
    while (app.running() && GetTickCount64() - start < 5000) {
        HWND window{};
        while ((window = FindWindowExW(nullptr, window, class_name, title)) != nullptr) {
            DWORD owner{};
            GetWindowThreadProcessId(window, &owner);
            if (owner == app.pid() && IsWindowVisible(window)) {
                return window;
            }
        }
        Sleep(25);
    }
    throw std::runtime_error("could not find the EasyMarkdown window");
}

void check_localized_window(const wchar_t* executable, const std::filesystem::path& preferences,
    std::string_view locale, std::wstring_view open_label, std::wstring_view file_label, const wchar_t* picker_title) {
    const HANDLE raw = CreateFileW(preferences.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    expect(raw != INVALID_HANDLE_VALUE, "could not create isolated preferences");
    const auto data = std::string("version=1\nlanguage=") + std::string(locale) + '\n';
    DWORD written{};
    const bool write_ok = WriteFile(raw, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != FALSE;
    CloseHandle(raw);
    expect(write_ok && written == data.size(), "could not set the isolated language preference");

    AppProcess app(executable);
    const auto window = wait_for_window(app, L"EasyMarkdown.Native", nullptr);
    std::array<wchar_t, 128> text{};
    DWORD_PTR copied{};
    expect(SendMessageTimeoutW(GetDlgItem(window, easymarkdown::app::open_button_id), WM_GETTEXT, text.size(),
        reinterpret_cast<LPARAM>(text.data()), SMTO_ABORTIFHUNG, 2000, &copied) != 0 &&
        std::wstring_view(text.data(), copied) == open_label, "the open button did not use the selected language");
    const int menu_length = GetMenuStringW(GetMenu(window), 0, text.data(), static_cast<int>(text.size()), MF_BYPOSITION);
    expect(menu_length > 0 && std::wstring_view(text.data(), static_cast<std::size_t>(menu_length)) == file_label,
        "the File menu did not use the selected language");

    expect(PostMessageW(window, WM_COMMAND, static_cast<WPARAM>(easymarkdown::app::WindowCommand::open), 0) != FALSE,
        "could not open the file picker");
    const auto picker = wait_for_window(app, L"#32770", picker_title);
    expect(PostMessageW(picker, WM_CLOSE, 0, 0) != FALSE, "could not cancel the file picker");
    const auto closing = GetTickCount64();
    while (IsWindow(picker) && GetTickCount64() - closing < 3000) {
        Sleep(25);
    }
    expect(!IsWindow(picker), "the file picker did not close");
    app.close(window);
}

void verify_desktop_languages(const wchar_t* executable) {
    const auto preferences = isolated_preferences();
    check_localized_window(executable, preferences, "en", L"Open File…", L"&File", L"Open File");
    check_localized_window(executable, preferences, "zh-Hant", L"開啟檔案…", L"檔案(&F)", L"開啟檔案");
    std::cout << "English and Traditional Chinese verified in native windows and file pickers.\n";
}

} // namespace

int wmain(int argument_count, wchar_t** arguments) {
    try {
        if (argument_count == 2) {
            verify_desktop_languages(arguments[1]);
            return 0;
        }
        simplified_is_the_initial_language();
        english_covers_distinct_surfaces();
        traditional_chinese_uses_established_terminology();
        preserves_unknown_text_and_view_boundaries();
        formats_dynamic_text_without_reinterpreting_arguments();
        std::cout << "5 localization tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
