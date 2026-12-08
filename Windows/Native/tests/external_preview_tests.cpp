#include "app/external_preview.h"
#include "document/markdown.h"
#include "editor/scintilla_editor.h"
#include "platform/localization.h"

#include <Scintilla.h>
#include <ole2.h>

#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {

namespace app = easymarkdown::app;
namespace document = easymarkdown::document;
namespace platform = easymarkdown::platform;
namespace fs = std::filesystem;

void check(bool predicate, const char* detail) {
    if (!predicate) {
        throw std::runtime_error(detail);
    }
}

std::wstring named_desktop(HDESK desktop) {
    wchar_t name[256]{};
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), nullptr) ? name : L"";
}

std::wstring environment(PCWSTR key) {
    const auto needed = GetEnvironmentVariableW(key, nullptr, 0);
    if (needed <= 1 || needed > 32767) {
        return {};
    }
    std::wstring value(needed, L'\0');
    const auto size = GetEnvironmentVariableW(key, value.data(), needed);
    if (!size || size >= needed) {
        return {};
    }
    value.resize(size);
    return value;
}

bool equal_case_insensitive(std::wstring_view left, std::wstring_view right) {
    return left.size() == right.size() && CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

void require_isolated_desktop() {
    const auto expected = environment(L"EASYMARKDOWN_TEST_DESKTOP");
    const auto current = named_desktop(GetThreadDesktop(GetCurrentThreadId()));
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    auto active = named_desktop(input);
    if (input) {
        CloseDesktop(input);
    }
    if (active.empty()) {
        active = environment(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    }
    check(!expected.empty() && !active.empty() && equal_case_insensitive(expected, current) &&
        !equal_case_insensitive(expected, active), "run only through the isolated Windows desktop launcher");
}

class Owner {
public:
    explicit Owner(HINSTANCE instance) {
        handle_ = CreateWindowExW(0, L"STATIC", L"EasyMarkdown external preview check", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 900, 650, nullptr, nullptr, instance, nullptr);
        try {
            check(handle_ != nullptr, "create the owner window");
            trigger_ = CreateWindowExW(0, L"BUTTON", L"Original command", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                20, 20, 145, 32, handle_, nullptr, instance, nullptr);
            check(trigger_ != nullptr, "create the owner's original focus target");
            ShowWindow(handle_, SW_SHOW);
        } catch (...) {
            if (handle_) {
                DestroyWindow(handle_);
            }
            throw;
        }
    }

    ~Owner() { DestroyWindow(handle_); }
    Owner(const Owner&) = delete;
    Owner& operator=(const Owner&) = delete;

    HWND handle() const noexcept { return handle_; }
    HWND trigger() const noexcept { return trigger_; }

private:
    HWND handle_{};
    HWND trigger_{};
};

HWND preview_of(HWND owner) {
    struct Match {
        HWND owner;
        HWND dialog{};
    } state{owner};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND child, LPARAM data) -> BOOL {
        auto& lookup = *reinterpret_cast<Match*>(data);
        wchar_t name[32]{};
        GetClassNameW(child, name, static_cast<int>(std::size(name)));
        if (GetWindow(child, GW_OWNER) == lookup.owner && std::wstring_view(name) == L"#32770") {
            lookup.dialog = child;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&state));
    return state.dialog;
}

void check_child_bounds(HWND dialog, HWND child, HWND button) {
    RECT client{}, content{}, footer{};
    check(GetClientRect(dialog, &client) && GetWindowRect(child, &content) && GetWindowRect(button, &footer),
        "read the actual preview and button geometry");
    MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&content), 2);
    MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&footer), 2);
    check(content.left >= 0 && content.top >= 0 && content.right <= client.right &&
        content.bottom <= footer.top && footer.bottom <= client.bottom && content.bottom - content.top > 40,
        "resized dialog keeps preview and actions within the window");
}

struct Scenario {
    HWND owner;
    int view_id;
    int action;
    std::string_view source;
    bool limited;
    std::exception_ptr failure;
    bool checked{};
};

thread_local Scenario* active_scenario{};

void check_read_only(HWND control, const Scenario& scenario) {
    constexpr char attempted_edit[] = "should not replace the text";
    check(SendMessageW(control, SCI_GETREADONLY, 0, 0) != 0, "external source is read-only");
    SendMessageW(control, SCI_SELECTALL, 0, 0);
    SendMessageW(control, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(attempted_edit));
    const auto length = static_cast<std::size_t>(SendMessageW(control, SCI_GETLENGTH, 0, 0));
    check(length == scenario.source.size(), "a read-only preview refused a replacement");
    std::string bytes(length + 1, '\0');
    SendMessageW(control, SCI_GETTEXT, length + 1, reinterpret_cast<LPARAM>(bytes.data()));
    check(std::string_view(bytes.data(), length) == scenario.source, "source fallback displays the entire external snapshot");
}

void CALLBACK inspect_dialog(HWND, UINT, UINT_PTR timer, DWORD) noexcept {
    auto& scenario = *active_scenario;
    const auto dialog = preview_of(scenario.owner);
    if (!dialog || !IsWindowVisible(dialog)) {
        return;
    }
    KillTimer(nullptr, timer);
    try {
        check(!IsWindowEnabled(scenario.owner), "the existing document is modal-protected while previewing");
        check(GetAncestor(dialog, GA_ROOTOWNER) == scenario.owner, "preview shares the document owner's image budget");
        const auto content = GetDlgItem(dialog, scenario.view_id);
        const auto close = GetDlgItem(dialog, IDCANCEL);
        check(content && close && IsWindowVisible(content) && GetFocus() == content,
            "preview contains the expected control with keyboard focus");
        if (scenario.view_id == app::external_preview_source_id) {
            check_read_only(content, scenario);
            char family[128]{};
            SendMessageW(content, SCI_STYLEGETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(family));
            check(std::string_view(family) == "Verdana", "the external source preview uses the shared document font");
        }
        check((GetDlgItem(dialog, app::external_preview_limit_notice_id) != nullptr) == scenario.limited,
            "the preview reports a limit only when showing a bounded Markdown snapshot");
        check((GetWindowLongPtrW(dialog, GWL_STYLE) & WS_THICKFRAME) != 0 &&
            SetWindowPos(dialog, nullptr, 0, 0, 875, 535, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE),
            "the real dialog supports resizing");
        check_child_bounds(dialog, content, close);
        scenario.checked = true;
    } catch (...) {
        scenario.failure = std::current_exception();
    }
    if (scenario.action == IDCANCEL) {
        SendMessageW(dialog, WM_CLOSE, 0, 0);
    } else {
        SendMessageW(GetDlgItem(dialog, scenario.action), BM_CLICK, 0, 0);
    }
}

void run_preview(const Owner& owner, std::wstring_view path, std::string_view text, int view_id,
    int action, app::ExternalPreviewChoice expected, bool limited = false) {
    const auto folder = fs::path(environment(L"EASYMARKDOWN_TEST_DATA"));
    check(folder.is_absolute() && fs::is_directory(folder), "use the isolated test data folder");
    const auto fixture = folder / path;
    constexpr std::string_view later_bytes = "Newer disk version. Never change me.\n";
    {
        std::ofstream file(fixture, std::ios::binary | std::ios::trunc);
        file.write(later_bytes.data(), static_cast<std::streamsize>(later_bytes.size()));
        check(file.good(), "prepare the existing disk version in the test data folder");
    }
    Scenario scenario{owner.handle(), view_id, action, text, limited};
    active_scenario = &scenario;
    SetFocus(owner.trigger());
    check(GetFocus() == owner.trigger(), "the focused owner is prepared before opening the preview");
    const auto timer = SetTimer(nullptr, 0, 40, inspect_dialog);
    check(timer != 0, "set the local isolated dialog inspection timer");
    const platform::Preferences preferences{.font_family = L"Verdana"};
    const auto result = app::show_external_preview(owner.handle(), fixture,
        document::DocumentSnapshot{std::string(text), {}, {}}, preferences, true);
    KillTimer(nullptr, timer);
    active_scenario = nullptr;
    if (scenario.failure) {
        std::rethrow_exception(scenario.failure);
    }
    check(scenario.checked && result && result->choice == expected, "window renders and returns only the requested action");
    std::ifstream file(fixture, std::ios::binary);
    const std::string actual(std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{});
    check(actual == later_bytes, "viewing even an older snapshot keeps the newer disk version unchanged");
    check(!preview_of(owner.handle()) && IsWindowEnabled(owner.handle()) && GetFocus() == owner.trigger(),
        "closing preview returns keyboard focus to the previous control");
}

void verify_dialogs(HINSTANCE instance) {
    const Owner owner(instance);
    run_preview(owner, L"snapshot.md", "# 中文\n\nNo live links.", app::external_preview_reader_id,
        IDCANCEL, app::ExternalPreviewChoice::closed);
    constexpr std::string_view json = "{\"external\":\"中文\"}\r\n";
    run_preview(owner, L"snapshot.json", json, app::external_preview_source_id,
        app::external_preview_load_id, app::ExternalPreviewChoice::load);
    const std::string oversized(document::full_utf16_limit + 10, 'x');
    run_preview(owner, L"oversized.md", oversized, app::external_preview_reader_id,
        app::external_preview_save_as_id, app::ExternalPreviewChoice::save_as, true);
}

} // namespace

int main() {
    try {
        require_isolated_desktop();
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        check(SUCCEEDED(OleInitialize(nullptr)), "initialize COM in the test UI thread");
        const auto instance = GetModuleHandleW(nullptr);
        check(easymarkdown::editor::register_control(instance), "register the application Scintilla control");
        platform::set_ui_language(platform::AppLanguage::english);
        verify_dialogs(instance);
        easymarkdown::editor::release_control();
        OleUninitialize();
        std::cout << "External Markdown, configuration source, bounded preview and the return actions passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
