#include "app/settings_associations.h"
#include "app/settings_dialog.h"
#include "platform/preferences.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

using namespace easymarkdown;
using platform::AppLanguage;
using platform::Appearance;
using platform::Preferences;
using platform::ReaderWidth;
namespace fs = std::filesystem;

void check(bool condition, const char* explanation) {
    if (!condition) {
        throw std::runtime_error(explanation);
    }
}

std::wstring desktop_name(HDESK desktop) {
    std::array<wchar_t, 256> name{};
    if (!desktop || !GetUserObjectInformationW(desktop, UOI_NAME, name.data(),
            static_cast<DWORD>(name.size() * sizeof(wchar_t)), nullptr)) {
        return {};
    }
    return name.data();
}

std::wstring test_environment(PCWSTR variable) {
    std::array<wchar_t, 256> value{};
    const auto size = GetEnvironmentVariableW(variable, value.data(), static_cast<DWORD>(value.size()));
    return size < value.size() ? std::wstring(value.data(), size) : std::wstring{};
}

void require_isolated_desktop() {
    const auto expected = test_environment(L"EASYMARKDOWN_TEST_DESKTOP");
    const auto test_desktop = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const auto input_desktop = input ? desktop_name(input) : test_environment(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    if (input) {
        CloseDesktop(input);
    }
    check(!expected.empty() && !input_desktop.empty() && test_desktop == expected && test_desktop != input_desktop,
        "The settings dialog tests require an isolated desktop.");
}

struct TemporaryDirectory {
    fs::path root = fs::canonical(fs::temp_directory_path());
    fs::path directory;

    TemporaryDirectory() {
        GUID guid{};
        wchar_t value[39]{};
        check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, value, 39) != 0,
            "create preferences fixture name");
        directory = root / (std::wstring(L"EasyMarkdown-preferences-") + value);
        check(fs::create_directory(directory), "create preferences fixture");
    }

    ~TemporaryDirectory() {
        std::error_code error;
        const auto resolved = fs::weakly_canonical(directory, error);
        if (!error && resolved == directory && resolved.parent_path() == root &&
            resolved.filename().native().starts_with(L"EasyMarkdown-preferences-")) {
            fs::remove_all(resolved, error);
        }
    }
};

Preferences customized() {
    return { Appearance::dark, AppLanguage::traditional_chinese, ReaderWidth::full,
        26, 11, false, false, true };
}

void defaults_and_round_trip() {
    const TemporaryDirectory fixture;
    const auto file = fixture.directory / L"本机设置" / L"应用偏好.ini";
    const auto defaults = platform::load_preferences(file);
    check(defaults == Preferences{}, "missing file should use defaults");
    check(defaults.reader_font_size == 16 && defaults.editor_font_size == 14, "default font sizes");
    check(defaults.font_family.empty(), "default shared font family");
    check(defaults.show_line_numbers && defaults.document_tabs_enabled && !defaults.remote_images,
        "default switches");
    auto settings = customized();
    settings.font_family = L"微软雅黑";
    check(platform::save_preferences(file, settings).has_value(), "save Unicode preference path and font family");
    check(platform::load_preferences(file) == settings, "all settings should survive reload");
    check(platform::save_preferences(file, defaults).has_value(), "replace the saved settings");
    check(platform::load_preferences(file) == defaults, "reload the replacement settings");
    check(std::distance(fs::directory_iterator(file.parent_path()), fs::directory_iterator{}) == 1,
        "clean temporary files after saving");
}

void invalid_values_and_newer_files() {
    const TemporaryDirectory fixture;
    const auto file = fixture.directory / L"preferences.ini";
    {
        std::ofstream output(file, std::ios::binary);
        output << "version=1\r\nappearance=dark\r\nlanguage=unrecognized\r\nreader-width=660\r\n"
               << "reader-font-size=27\r\neditor-font-size=24\r\nshow-line-numbers=0\r\nuser-option=extra\r\n"
               << "document-tabs=-1\r\nremote-images=1\r\n";
    }
    const auto parsed = platform::load_preferences(file);
    check(parsed == Preferences{ Appearance::dark, AppLanguage::system, ReaderWidth::compact,
          16, 24, false, true, true }, "recover each valid field from a partial preference file");
    {
        std::ofstream output(file, std::ios::binary);
        output << "version=1\nfont-family=Times New Roman\nfont-family=\xc3\x28\n"
               << "font-family=" << std::string(130, 'x') << '\n';
    }
    const auto fonts = platform::load_preferences(file);
    check(fonts.font_family == L"Times New Roman", "ignore malformed or oversized font names");
    {
        std::ofstream output(file, std::ios::binary);
        output << "version=20\nappearance=dark\nreader-font-size=23\n";
    }
    check(platform::load_preferences(file) == Preferences{}, "unknown file format should use defaults");
    {
        std::ofstream output(file, std::ios::binary);
        output << "version=1\nappearance=dark\n" << std::string(5000, 'x');
    }
    check(platform::load_preferences(file) == Preferences{}, "limit preference input size");
}

void legacy_font_preferences_migrate() {
    const TemporaryDirectory fixture;
    const auto file = fixture.directory / L"preferences.ini";
    const auto load_family = [&](std::string_view entries) {
        {
            std::ofstream output(file, std::ios::binary);
            output << "version=1\n" << entries;
        }
        return platform::load_preferences(file).font_family;
    };
    check(load_family("reader-font-family=Times New Roman\neditor-font-family=Verdana\n") == L"Times New Roman" &&
        load_family("editor-font-family=Verdana\nreader-font-family=Times New Roman\n") == L"Times New Roman",
        "the legacy reading font takes precedence regardless of file order");
    check(load_family("editor-font-family=Verdana\n") == L"Verdana" &&
        load_family("reader-font-family=\neditor-font-family=Verdana\n") == L"Verdana" &&
        load_family("reader-font-family=\xc3\x28\neditor-font-family=Verdana\n") == L"Verdana",
        "preserve the legacy source font when the reading preference is empty, invalid or missing");
    check(load_family("font-family=Arial\nreader-font-family=Times New Roman\neditor-font-family=Verdana\n") == L"Arial",
        "use the shared preference in a file that also contains older settings");
    check(load_family("font-family=\nreader-font-family=Times New Roman\n").empty(),
        "the explicit shared default takes precedence over the legacy reading choice");
    check(load_family("font-family=\xc3\x28\nreader-font-family=Times New Roman\n") == L"Times New Roman",
        "ignore a malformed shared font without losing a valid legacy choice");
}

void rejected_saves_leave_the_previous_settings() {
    const TemporaryDirectory fixture;
    const auto file = fixture.directory / L"preferences.ini";
    check(platform::save_preferences(file, customized()).has_value(), "write valid settings");
    auto invalid = customized();
    invalid.reader_font_size = 0;
    const auto result = platform::save_preferences(file, invalid);
    check(!result && result.error() == std::errc::invalid_argument, "reject invalid settings before saving");
    auto line_break = customized();
    line_break.font_family = L"Consolas\nremote-images=0";
    check(!platform::save_preferences(file, line_break), "reject separator characters in font names before saving");
    check(platform::load_preferences(file) == customized(), "invalid save overwrote preferences");
    const auto wrong_location = platform::save_preferences(file / L"child.ini", Preferences{});
    check(!wrong_location, "report uncreatable directory");
    check(!platform::save_preferences(fixture.directory, Preferences{}), "reject a directory target");
    check(std::distance(fs::directory_iterator(fixture.directory), fs::directory_iterator{}) == 1,
        "clean temporary files after a failed replacement");
}

void loaded_settings_are_atomic() {
    const TemporaryDirectory fixture;
    const auto file = fixture.directory / L"preferences.ini";
    auto alternate = customized();
    alternate.appearance = Appearance::light;
    alternate.show_line_numbers = true;
    alternate.reader_width = ReaderWidth::wide;
    check(platform::save_preferences(file, alternate).has_value(), "prepare the atomic test");
    std::atomic<bool> done{false};
    std::atomic<bool> writes_ok{true};
    const std::jthread writer([&] {
        for (int i = 0; i < 20; ++i) {
            if (!platform::save_preferences(file, i % 2 == 0 ? customized() : alternate)) {
                writes_ok = false;
                break;
            }
        }
        done = true;
    });
    do {
        const auto result = platform::load_preferences(file);
        check(result == customized() || result == alternate, "reading during a write produced a mixed value");
    } while (!done);
    check(writes_ok, "atomic replacements should succeed during a read");
}

void width_and_interface_language() {
    check(platform::reader_width_dips(ReaderWidth::compact) == 660, "compact width");
    check(platform::reader_width_dips(ReaderWidth::standard) == 780, "standard width");
    check(platform::reader_width_dips(ReaderWidth::wide) == 980, "wide width");
    check(platform::reader_width_dips(ReaderWidth::full) == 0, "full width");
    constexpr std::array<std::wstring_view, 3> ordered{L"fr-CA", L"ZH-tW", L"en-US"};
    constexpr std::array<std::wstring_view, 2> script_overrides_region{L"zh-Hans-HK", L"zh-Hant"};
    constexpr std::array<std::wstring_view, 2> unsupported{L"ja-JP", L"de-DE"};
    check(platform::select_ui_language(AppLanguage::system, ordered) == AppLanguage::traditional_chinese,
        "pick the highest supported system preference");
    check(platform::select_ui_language(AppLanguage::system, script_overrides_region) == AppLanguage::simplified_chinese,
        "explicit Chinese script should override its region");
    check(platform::select_ui_language(AppLanguage::system, unsupported) == AppLanguage::english,
        "fallback for unsupported system languages");
    check(platform::select_ui_language(AppLanguage::english, ordered) == AppLanguage::english,
        "explicit app language should override all OS choices");
    check(platform::resolve_appearance(Appearance::dark) == Appearance::dark &&
        platform::resolve_appearance(Appearance::light) == Appearance::light, "explicit appearance override");
}

struct DialogTest {
    HWND owner{};
    std::wstring_view caption;
    bool inspect_all{};
    bool accept{};
    bool called{};
    bool valid{};
};

thread_local DialogTest* active_dialog_test{};

HWND get_control(HWND parent, app::SettingsControl control) {
    return GetDlgItem(parent, static_cast<int>(control));
}

void exercise_accepted_dialog(DialogTest& test, HWND dialog) {
    const auto appearance = get_control(dialog, app::SettingsControl::appearance);
    const auto language = get_control(dialog, app::SettingsControl::language);
    const auto reader_width = get_control(dialog, app::SettingsControl::reader_width);
    const auto font = get_control(dialog, app::SettingsControl::font_family);
    const auto reader_size = get_control(dialog, app::SettingsControl::reader_font_size);
    const auto editor_size = get_control(dialog, app::SettingsControl::editor_font_size);
    const auto line_numbers = get_control(dialog, app::SettingsControl::line_numbers);
    const auto tabs = get_control(dialog, app::SettingsControl::document_tabs);
    const auto images = get_control(dialog, app::SettingsControl::remote_images);
    const std::array tab_order{appearance, language, reader_width, font, reader_size, editor_size, line_numbers, tabs, images,
        GetDlgItem(dialog, IDOK), GetDlgItem(dialog, IDCANCEL)};
    for (std::size_t index = 0; index < tab_order.size(); ++index) {
        const auto current = tab_order[index];
        const auto next = tab_order[(index + 1) % tab_order.size()];
        if (!current || GetNextDlgTabItem(dialog, current, FALSE) != next ||
            GetNextDlgTabItem(dialog, next, TRUE) != current) {
            test.valid = false;
        }
    }
    PostMessageW(appearance, CB_SETCURSEL, 2, 0);
    PostMessageW(language, CB_SETCURSEL, 2, 0);
    PostMessageW(reader_width, CB_SETCURSEL, 3, 0);
    PostMessageW(reader_size, CB_SETCURSEL, 14, 0);
    PostMessageW(editor_size, CB_SETCURSEL, 0, 0);
    PostMessageW(line_numbers, BM_SETCHECK, BST_UNCHECKED, 0);
    PostMessageW(tabs, BM_SETCHECK, BST_UNCHECKED, 0);
    PostMessageW(images, BM_SETCHECK, BST_CHECKED, 0);
}

LRESULT CALLBACK dialog_hook(int code, WPARAM wparam, LPARAM lparam) {
    auto* test = active_dialog_test;
    const auto dialog = reinterpret_cast<HWND>(wparam);
    if (code == HCBT_ACTIVATE && test && !test->called && GetWindow(dialog, GW_OWNER) == test->owner) {
        test->called = true;
        wchar_t caption[40]{};
        GetWindowTextW(dialog, caption, static_cast<int>(std::size(caption)));
        test->valid = caption == test->caption;
        if (test->inspect_all) {
            exercise_accepted_dialog(*test, dialog);
        } else {
            test->valid = test->valid && get_control(dialog, app::SettingsControl::appearance) &&
                !get_control(dialog, app::SettingsControl::language) && !get_control(dialog, app::SettingsControl::remote_images);
            PostMessageW(get_control(dialog, app::SettingsControl::appearance), CB_SETCURSEL, 2, 0);
        }
        PostMessageW(dialog, WM_COMMAND, test->accept ? IDOK : IDCANCEL, 0);
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void real_native_dialog() {
    require_isolated_desktop();
    const auto owner = CreateWindowExW(0, L"STATIC", L"EasyMarkdown Preferences Test", WS_OVERLAPPEDWINDOW,
        0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "create native dialog owner");
    const auto trigger = CreateWindowExW(0, L"BUTTON", L"Settings", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        12, 12, 88, 28, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(trigger != nullptr, "create settings command that opened the dialog");
    ShowWindow(owner, SW_SHOWNOACTIVATE);
    SetActiveWindow(owner);
    SetFocus(trigger);
    check(GetFocus() == trigger, "give focus to the command that opened settings");
    const auto hook = SetWindowsHookExW(WH_CBT, &dialog_hook, nullptr, GetCurrentThreadId());
    check(hook != nullptr, "attach thread-local dialog test hook");
    DialogTest accept{owner, L"Settings", true, true};
    active_dialog_test = &accept;
    auto accepted = app::show_settings_dialog(owner, Preferences{}, AppLanguage::english,
        {.appearance = true, .language = true, .reader_size = true, .editor_size = true,
         .line_numbers = true, .document_tabs = true, .remote_images = true, .font_family = true});
    const bool focus_after_accept = GetFocus() == trigger;
    DialogTest cancel{owner, L"設定"};
    active_dialog_test = &cancel;
    const auto canceled = app::show_settings_dialog(owner, Preferences{}, AppLanguage::traditional_chinese, { true });
    const bool focus_after_cancel = GetFocus() == trigger;
    active_dialog_test = nullptr;
    UnhookWindowsHookEx(hook);
    DestroyWindow(owner);
    check(accept.called && accept.valid, "show native controls in keyboard order");
    check(accepted && accepted->action == app::SettingsAction::apply && accepted->preferences == customized(),
        "apply native settings controls");
    check(cancel.called && cancel.valid && canceled && canceled->action == app::SettingsAction::canceled,
        "cancel a change and omit controls without a consumer");
    check(focus_after_accept && focus_after_cancel, "restore focus to the owner command after closing modal settings");
}

struct AssociationDialogTest {
    HWND owner{};
    int saved{};
    int registered{};
    int opened{};
    bool valid{};
    bool called{};
    bool foreign_registration{};
    bool settings_unavailable{};
    bool all_current{};
    bool missing_registered_executable{};
    bool previous_copy_registered{};
    std::vector<std::wstring> custom{L"abc"};
    std::vector<std::wstring> current{L"md"};
    std::vector<std::wstring> unassigned;
    std::vector<std::wstring> requested;
};

thread_local AssociationDialogTest* association_test{};

HWND association_control(HWND parent, app::AssociationsControl control) {
    return GetDlgItem(parent, static_cast<int>(control));
}

bool caption_contains(HWND window, std::wstring_view value) {
    wchar_t text[512]{};
    const auto length = GetWindowTextW(window, text, static_cast<int>(std::size(text)));
    return std::wstring_view(text, static_cast<std::size_t>(length)).find(value) != std::wstring_view::npos;
}

enum class UpdateSettingsScenario { check_then_cancel, apply_toggle, install_update, unconfigured };
constexpr UINT cancel_nested_update_message = WM_APP + 1;
constexpr UINT_PTR update_settings_visible_timer = 703;

struct UpdateSettingsProbe {
    HWND owner{};
    HWND dialog{};
    UpdateSettingsScenario scenario{};
    int checks{};
    bool correct_snapshot{};
    bool correct_owner{};
    bool refreshed_time{};
    bool nested_cancel_preserved_settings{};
    bool timer_failed{};
    std::optional<std::chrono::sys_seconds> last_check;
};

thread_local UpdateSettingsProbe* active_update_settings{};

bool update_snapshot(HWND dialog, UpdateSettingsScenario scenario) noexcept {
    using app::SettingsControl;
    const auto button = get_control(dialog, SettingsControl::check_updates);
    const auto daily = get_control(dialog, SettingsControl::automatic_updates);
    const auto version = get_control(dialog, SettingsControl::update_version);
    const auto time = get_control(dialog, SettingsControl::update_last_check);
    const bool configured = scenario != UpdateSettingsScenario::unconfigured;
    return button && daily && version && time && IsWindowEnabled(button) &&
        static_cast<bool>(IsWindowEnabled(daily)) == configured &&
        SendMessageW(daily, BM_GETCHECK, 0, 0) == BST_CHECKED &&
        GetNextDlgTabItem(dialog, button, FALSE) == (configured ? daily : GetDlgItem(dialog, IDOK)) &&
        caption_contains(version, L"Version 7.12.1 (build 402)") &&
        caption_contains(time, configured ? L"No update checks yet." : L"No update signing key configured.");
}

void CALLBACK exercise_visible_update_settings(HWND dialog, UINT, UINT_PTR timer, DWORD) {
    using app::SettingsControl;
    auto* probe = active_update_settings;
    if (!probe || !IsWindowVisible(dialog)) return;
    KillTimer(dialog, timer);
    probe->correct_snapshot = update_snapshot(dialog, probe->scenario);
    const auto daily = get_control(dialog, SettingsControl::automatic_updates);
    const auto check_updates = get_control(dialog, SettingsControl::check_updates);
    if (!daily || !check_updates) {
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        return;
    }
    SendMessageW(daily, BM_SETCHECK, BST_UNCHECKED, 0);
    if (probe->scenario == UpdateSettingsScenario::apply_toggle) {
        PostMessageW(dialog, WM_COMMAND, IDOK, 0);
    } else {
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(static_cast<WORD>(SettingsControl::check_updates), BN_CLICKED),
            reinterpret_cast<LPARAM>(check_updates));
    }
}

LRESULT CALLBACK update_settings_hook(int code, WPARAM wparam, LPARAM lparam) {
    auto* probe = active_update_settings;
    const HWND dialog = reinterpret_cast<HWND>(wparam);
    if (code == HCBT_ACTIVATE && probe && !probe->dialog && GetWindow(dialog, GW_OWNER) == probe->owner) {
        probe->dialog = dialog;
        if (!SetTimer(dialog, update_settings_visible_timer, USER_TIMER_MINIMUM, exercise_visible_update_settings)) {
            probe->timer_failed = true;
            PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void CALLBACK inspect_update_refresh(HWND dialog, UINT, UINT_PTR timer, DWORD) {
    using app::SettingsControl;
    KillTimer(dialog, timer);
    auto& probe = *active_update_settings;
    const auto label = get_control(dialog, SettingsControl::update_last_check);
    const bool configured = probe.scenario != UpdateSettingsScenario::unconfigured;
    probe.refreshed_time = configured
        ? caption_contains(label, L"Last checked") && caption_contains(label, L"2024")
        : caption_contains(label, L"No update signing key configured.");
    PostMessageW(dialog, WM_COMMAND, configured ? IDCANCEL : IDOK, 0);
}

INT_PTR CALLBACK cancel_nested_update(HWND dialog, UINT message, WPARAM, LPARAM lparam) noexcept {
    if (message == WM_INITDIALOG) {
        // The modal loop starts after initialization, when Windows has disabled the owner.
        if (!PostMessageW(dialog, cancel_nested_update_message, 0, lparam)) {
            EndDialog(dialog, IDCANCEL);
        }
        return TRUE;
    }
    if (message == cancel_nested_update_message) {
        auto& probe = *reinterpret_cast<UpdateSettingsProbe*>(lparam);
        const bool owned = GetWindow(dialog, GW_OWNER) == probe.dialog;
        const bool disabled = !IsWindowEnabled(probe.dialog);
        SendMessageW(probe.dialog, WM_CLOSE, 0, 0);
        const bool visible = IsWindowVisible(probe.dialog) != FALSE;
        probe.nested_cancel_preserved_settings = owned && disabled && visible;
        if (!probe.nested_cancel_preserved_settings) {
            std::cerr << "Nested update while running: owned=" << owned << " outerDisabled=" << disabled
                << " outerVisibleAfterClose=" << visible << '\n';
        }
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

void update_settings_panel() {
    require_isolated_desktop();
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Update settings test", WS_OVERLAPPEDWINDOW,
        0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "create owner for update settings tests");
    ShowWindow(owner, SW_SHOWNOACTIVATE);
    SetActiveWindow(owner);
    const auto hook = SetWindowsHookExW(WH_CBT, &update_settings_hook, nullptr, GetCurrentThreadId());
    check(hook != nullptr, "attach thread-local update settings test hook");
    constexpr std::array scenarios{UpdateSettingsScenario::check_then_cancel, UpdateSettingsScenario::apply_toggle,
        UpdateSettingsScenario::install_update, UpdateSettingsScenario::unconfigured};
    for (const auto scenario : scenarios) {
        UpdateSettingsProbe probe{.owner = owner, .scenario = scenario};
        active_update_settings = &probe;
        const app::SettingsSoftwareUpdate software_update{
            L"Version 7.12.1 (build 402)", scenario == UpdateSettingsScenario::unconfigured ? L"No update signing key configured." : L"",
            [&probe] { return probe.last_check; },
            [&](HWND dialog) {
                ++probe.checks;
                probe.correct_owner = dialog == probe.dialog && GetWindow(dialog, GW_OWNER) == owner && !IsWindowEnabled(owner);
                probe.last_check = std::chrono::sys_days{std::chrono::year{2024} / 7 / 5} + std::chrono::hours{12};
                if (scenario == UpdateSettingsScenario::install_update) {
                    return true;
                }
                if (scenario == UpdateSettingsScenario::check_then_cancel) {
                    using namespace app::settings_detail;
                    DialogTemplate modal;
                    modal.add_item(window_button, WS_TABSTOP | BS_DEFPUSHBUTTON, 30, 15, 55, 15, IDCANCEL, L"Cancel");
                    const auto canceled = run_modal_dialog(dialog, modal.finish(L"Update progress test", 115, 45),
                        cancel_nested_update, reinterpret_cast<LPARAM>(&probe));
                    const auto daily = get_control(dialog, app::SettingsControl::automatic_updates);
                    const bool preserved = daily && SendMessageW(daily, BM_GETCHECK, 0, 0) == BST_UNCHECKED;
                    probe.nested_cancel_preserved_settings = probe.nested_cancel_preserved_settings &&
                        canceled && *canceled == IDCANCEL && IsWindowVisible(dialog) && IsWindowEnabled(dialog) && preserved;
                    if (!probe.nested_cancel_preserved_settings) {
                        std::cerr << "Nested update returned: result=" << canceled.value_or(-1)
                            << " outerVisible=" << IsWindowVisible(dialog) << " outerEnabled=" << IsWindowEnabled(dialog)
                            << " draftPreserved=" << preserved << '\n';
                    }
                }
                if (!SetTimer(dialog, 701, USER_TIMER_MINIMUM, &inspect_update_refresh)) {
                    probe.timer_failed = true;
                    PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
                }
                return false;
            },
        };
        const auto result = app::show_settings_dialog(owner, Preferences{}, AppLanguage::english, {}, &software_update);
        active_update_settings = nullptr;
        check(probe.correct_snapshot && result && !probe.timer_failed, "show the update section, version, and its initial status");
        if (scenario == UpdateSettingsScenario::apply_toggle) {
            check(result->action == app::SettingsAction::apply && !result->preferences.automatic_updates && probe.checks == 0,
                "apply only the requested automatic-update preference");
        } else {
            check(probe.checks == 1 && probe.correct_owner, "route manual updates through the modal settings owner");
            if (scenario == UpdateSettingsScenario::install_update) {
                check(result->action == app::SettingsAction::install_update && !result->preferences.automatic_updates,
                    "close the modal before installation and preserve the settings draft");
            } else {
                const auto action = scenario == UpdateSettingsScenario::unconfigured
                    ? app::SettingsAction::apply : app::SettingsAction::canceled;
                check(result->action == action && result->preferences.automatic_updates && probe.refreshed_time,
                    "refresh check time without applying a canceled or disabled update preference");
                check(scenario != UpdateSettingsScenario::check_then_cancel || probe.nested_cancel_preserved_settings,
                    "canceling the nested updater preserves the settings dialog and its draft");
            }
        }
    }
    UnhookWindowsHookEx(hook);
    DestroyWindow(owner);
}

void click_action(HWND dialog, app::AssociationsControl control) {
    SendMessageW(association_control(dialog, control), BM_CLICK, 0, 0);
}

void exercise_custom_extensions(HWND dialog, AssociationDialogTest& test) {
    using app::AssociationsControl;
    const auto list = association_control(dialog, AssociationsControl::file_types);
    const auto edit = association_control(dialog, AssociationsControl::new_extension);
    const auto rows = SendMessageW(list, LB_GETCOUNT, 0, 0);
    check(rows == 12 && test.registered == 0 && test.opened == 0, "load file types before any system actions");

    SetWindowTextW(edit, L" C:\\data.json");
    click_action(dialog, AssociationsControl::add_extension);
    check(test.saved == 0, "reject a path as a custom extension");

    SetWindowTextW(edit, L".JSON");
    click_action(dialog, AssociationsControl::add_extension);
    check(test.saved == 0 && SendMessageW(list, LB_GETCURSEL, 0, 0) > 1,
        "select an existing built-in extension instead of duplicating it");

    SetWindowTextW(edit, L" .LOG ");
    click_action(dialog, AssociationsControl::add_extension);
    check(test.saved == 1 && test.custom == std::vector<std::wstring>{L"abc", L"log"} &&
        SendMessageW(list, LB_GETCOUNT, 0, 0) == rows + 1 && SendMessageW(list, LB_GETCURSEL, 0, 0) == 0,
        "persist, show, and select a newly added normalized extension");
    check(GetFocus() == edit, "keep keyboard focus on the extension entry after adding a type");
    SetWindowTextW(edit, L".log");
    click_action(dialog, AssociationsControl::add_extension);
    check(test.saved == 1, "select a duplicate custom type without saving it again");
    click_action(dialog, AssociationsControl::remove_extension);
    check(test.saved == 2 && test.custom == std::vector<std::wstring>{L"abc"} &&
        SendMessageW(list, LB_GETCOUNT, 0, 0) == rows, "remove only the selected custom type");
    check(GetFocus() == list, "return keyboard focus to the file type list after removing a type");
}

void return_from_system_settings(HWND dialog) {
    SendMessageW(dialog, WM_ACTIVATE, WA_INACTIVE, 0);
    SendMessageW(dialog, WM_ACTIVATE, WA_ACTIVE, 0);
}

void select_association_row(HWND dialog, WPARAM row) {
    constexpr auto id = static_cast<WORD>(app::AssociationsControl::file_types);
    const auto list = GetDlgItem(dialog, id);
    SendMessageW(list, LB_SETCURSEL, row, 0);
    SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, LBN_SELCHANGE), reinterpret_cast<LPARAM>(list));
}

void exercise_selected_association(HWND dialog, AssociationDialogTest& test) {
    using app::AssociationsControl;
    const auto list = association_control(dialog, AssociationsControl::file_types);
    const auto status = association_control(dialog, AssociationsControl::current_handler);
    const auto selected = association_control(dialog, AssociationsControl::set_selected);
    const auto all = association_control(dialog, AssociationsControl::set_all);
    constexpr WPARAM markdown_row = 1;
    select_association_row(dialog, markdown_row);
    check(IsWindowEnabled(selected) && IsWindowEnabled(all) && caption_contains(status, L"some extensions"),
        "offer both actions while Markdown is partially associated");

    test.unassigned = {L"mdown"};
    click_action(dialog, AssociationsControl::set_selected);
    const auto has_requested_aliases = [&] { return caption_contains(status, L"Still to set (2) — .markdown, .mkd"); };
    check(test.registered == 1 && test.opened == 1 && has_requested_aliases() &&
        test.requested == std::vector<std::wstring>{L"markdown", L"mdown", L"mkd"} && std::ranges::contains(test.current, L"mdown"),
        "apply the unassigned alias and open Windows once for the two remaining aliases of the selected format");
    return_from_system_settings(dialog);
    check(has_requested_aliases() && IsWindowEnabled(selected) && SendMessageW(list, LB_GETCURSEL, 0, 0) == markdown_row,
        "returning without confirming keeps the remaining aliases and selection");

    test.current.push_back(L"markdown");
    return_from_system_settings(dialog);
    check(caption_contains(status, L"Still to set (1) — .mkd") && IsWindowEnabled(selected),
        "re-query the aliases after a partial confirmation");

    test.current = {L"md", L"markdown", L"mdown", L"mkd"};
    return_from_system_settings(dialog);
    check(caption_contains(status, L"EasyMarkdown is the default") && !IsWindowEnabled(selected) && IsWindowEnabled(all),
        "disable only the selected action once all its aliases are set");
}

void exercise_all_associations(HWND dialog, AssociationDialogTest& test) {
    using app::AssociationsControl;
    const auto list = association_control(dialog, AssociationsControl::file_types);
    const auto status = association_control(dialog, AssociationsControl::current_handler);
    const auto selected = association_control(dialog, AssociationsControl::set_selected);
    const auto all = association_control(dialog, AssociationsControl::set_all);

    test.foreign_registration = true;
    click_action(dialog, AssociationsControl::set_all);
    check(test.registered == 1 && test.opened == 1 && caption_contains(status, L"registration with the same name"),
        "separate a foreign registration conflict from moving an EasyMarkdown installation");
    test.foreign_registration = false;
    test.settings_unavailable = true;
    click_action(dialog, AssociationsControl::set_all);
    check(test.registered == 2 && test.opened == 2 && caption_contains(status, L"Couldn't open Windows default apps"),
        "report system settings launch failures");

    test.settings_unavailable = false;
    click_action(dialog, AssociationsControl::set_all);
    check(test.registered == 3 && test.opened == 3 && caption_contains(status, L"Still to set (14) — .abc, .txt") &&
        caption_contains(status, L".yaml, .yml") && !caption_contains(status, L".markdown"),
        "offer custom extensions and remaining built-in aliases together, opening settings only once");
    select_association_row(dialog, 0);
    test.current.insert(test.current.end(), {L"abc", L"yaml"});
    return_from_system_settings(dialog);
    check(caption_contains(status, L"Still to set (12) — .txt") && caption_contains(status, L".yml") &&
        !caption_contains(status, L".yaml") && SendMessageW(list, LB_GETCURSEL, 0, 0) == 0,
        "update the batch scope independently of the selected type");

    test.all_current = true;
    return_from_system_settings(dialog);
    check(caption_contains(status, L"All listed file types use EasyMarkdown") && !IsWindowEnabled(selected) &&
        !IsWindowEnabled(all), "report completion and disable both actions when everything is set");
}

void exercise_registration_repair(HWND dialog, AssociationDialogTest& test) {
    using app::AssociationsControl;
    const auto list = association_control(dialog, AssociationsControl::file_types);
    const auto status = association_control(dialog, AssociationsControl::current_handler);
    const auto all = association_control(dialog, AssociationsControl::set_all);
    test.missing_registered_executable = true;
    return_from_system_settings(dialog);
    check(IsWindowEnabled(all) && caption_contains(status, L"Still to set (18)"),
        "offer a repair when existing default associations point to the old installation path");
    SetFocus(all);
    click_action(dialog, AssociationsControl::set_all);
    check(test.registered == 4 && test.opened == 3 && !IsWindowEnabled(all) &&
        caption_contains(status, L"All listed file types use EasyMarkdown") && GetFocus() == list,
        "refresh repaired associations and keep keyboard focus without opening unnecessary system settings");

    const auto selected = association_control(dialog, AssociationsControl::set_selected);
    test.previous_copy_registered = true;
    return_from_system_settings(dialog);
    check(IsWindowEnabled(selected) && IsWindowEnabled(all), "allow switching even if all types already use the previous copy");
    click_action(dialog, AssociationsControl::set_selected);
    check(test.registered == 5 && test.opened == 3 && !IsWindowEnabled(selected) && !IsWindowEnabled(all) &&
        caption_contains(status, L"EasyMarkdown is the default"),
        "switch the launch path for the existing default editor without opening Windows Settings");
}

void exercise_direct_associations(HWND dialog, AssociationDialogTest& test) {
    using app::AssociationsControl;
    const auto status = association_control(dialog, AssociationsControl::current_handler);
    const auto selected = association_control(dialog, AssociationsControl::set_selected);
    const auto all = association_control(dialog, AssociationsControl::set_all);
    const int opened = test.opened;
    test.all_current = false;
    test.current.clear();
    test.unassigned = {L"abc"};
    return_from_system_settings(dialog);
    select_association_row(dialog, 0);
    click_action(dialog, AssociationsControl::set_selected);
    check(test.requested == std::vector<std::wstring>{L"abc"} && test.opened == opened &&
        caption_contains(status, L"EasyMarkdown is the default") && !IsWindowEnabled(selected) && IsWindowEnabled(all),
        "apply a selected unassigned custom type immediately without leaving the dialog");

    const auto extensions = platform::editor_extensions(platform::editor_file_types(test.custom));
    test.unassigned = extensions;
    click_action(dialog, AssociationsControl::set_all);
    check(test.requested.size() + 1 == extensions.size() && !std::ranges::contains(test.requested, L"abc") &&
        test.opened == opened && caption_contains(status, L"All listed file types use EasyMarkdown") && !IsWindowEnabled(all),
        "apply every still unassigned type immediately without opening system settings");
}

void CALLBACK association_dialog_test_timer(HWND dialog, UINT, UINT_PTR timer, DWORD) noexcept {
    KillTimer(dialog, timer);
    auto& test = *association_test;
    try {
        exercise_custom_extensions(dialog, test);
        exercise_selected_association(dialog, test);
        exercise_all_associations(dialog, test);
        exercise_registration_repair(dialog, test);
        exercise_direct_associations(dialog, test);
        test.valid = true;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
}

LRESULT CALLBACK association_dialog_hook(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HCBT_ACTIVATE && association_test && !association_test->called) {
        const auto dialog = reinterpret_cast<HWND>(wparam);
        if (GetWindow(dialog, GW_OWNER) == association_test->owner) {
            association_test->called = true;
            if (SetTimer(dialog, 1, USER_TIMER_MINIMUM, association_dialog_test_timer) == 0) {
                PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
            }
        }
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void real_association_dialog() {
    require_isolated_desktop();
    std::wstring module(32'768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    check(length > 0 && length < module.size(), "resolve the native test executable");
    module.resize(length);
    const fs::path executable(module);
    wchar_t system_directory[MAX_PATH]{};
    const auto system_length = GetSystemDirectoryW(system_directory, static_cast<UINT>(std::size(system_directory)));
    check(system_length > 0 && system_length < std::size(system_directory), "resolve an existing different executable");
    const auto previous_executable = fs::path(system_directory) / L"cmd.exe";
    const auto owner = CreateWindowExW(0, L"STATIC", L"EasyMarkdown Association Test", WS_OVERLAPPEDWINDOW,
        0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "create native association dialog owner");
    const auto hook = SetWindowsHookExW(WH_CBT, &association_dialog_hook, nullptr, GetCurrentThreadId());
    check(hook != nullptr, "attach thread-local association dialog test hook");
    AssociationDialogTest test{owner};
    association_test = &test;
    const auto other_app = [] { return platform::DefaultFileHandler{L"Editor.Other", L"C:\\Other.exe", L"Another editor"}; };
    app::AssociationServices fake{
        .load_extensions = [&] { return test.custom; },
        .save_extensions = [&](std::span<const std::wstring> extensions) -> platform::AssociationResult {
            test.custom.assign(extensions.begin(), extensions.end());
            ++test.saved;
            return {};
        },
        .query_default = [&](std::wstring_view extension) -> std::optional<platform::DefaultFileHandler> {
            if (test.all_current || std::ranges::contains(test.current, extension)) {
                auto path = test.previous_copy_registered ? previous_executable : executable;
                if (test.missing_registered_executable) path.clear();
                return platform::DefaultFileHandler{std::wstring(platform::editor_file_prog_id), std::move(path), L"EasyMarkdown"};
            }
            return std::ranges::contains(test.unassigned, extension) ? std::nullopt : std::optional(other_app());
        },
        .register_app = [&](const fs::path& received) -> platform::AssociationResult {
            if (test.foreign_registration) {
                return std::unexpected(std::error_code(ERROR_ALREADY_EXISTS, std::system_category()));
            }
            if (received != executable) {
                return std::unexpected(std::make_error_code(std::errc::invalid_argument));
            }
            test.missing_registered_executable = false;
            test.previous_copy_registered = false;
            ++test.registered;
            return {};
        },
        .apply_unassigned = [&](std::span<const std::wstring> extensions) -> platform::AssociationResult {
            test.requested.assign(extensions.begin(), extensions.end());
            for (const auto& extension : extensions) {
                if (std::ranges::contains(test.unassigned, extension)) test.current.push_back(extension);
            }
            return {};
        },
        .open_system_settings = [&](HWND) -> platform::AssociationResult {
            ++test.opened;
            if (test.settings_unavailable) {
                return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
            }
            return {};
        },
    };
    const auto result = app::show_file_associations_dialog(owner, executable, AppLanguage::english, std::move(fake));
    association_test = nullptr;
    UnhookWindowsHookEx(hook);
    DestroyWindow(owner);
    check(result && test.called && test.valid, "native association settings should preserve and apply the user's choices");
}

} // namespace

int main(int count, char* arguments[]) {
    try {
        if (count == 2 && std::string_view(arguments[1]) == "--dialog") {
            real_native_dialog();
            std::cout << "PASS real Windows settings dialog\n";
            update_settings_panel();
            std::cout << "PASS software update settings, manual check, and modal cancel/install routing\n";
        } else if (count == 2 && std::string_view(arguments[1]) == "--associations-dialog") {
            real_association_dialog();
            std::cout << "PASS real Windows default editor dialog with isolated settings\n";
        } else {
            defaults_and_round_trip();
            invalid_values_and_newer_files();
            legacy_font_preferences_migrate();
            rejected_saves_leave_the_previous_settings();
            loaded_settings_are_atomic();
            width_and_interface_language();
            std::cout << "PASS preference persistence, invalid input, atomicity and language selection\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
