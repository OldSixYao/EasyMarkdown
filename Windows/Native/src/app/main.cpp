#include "app/application.h"
#include "app/update_configuration.h"
#include "platform/dialogs.h"
#include "platform/file_associations.h"
#include "platform/localization.h"
#include "platform/update_handoff.h"

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

namespace {

class OleApartment {
public:
    OleApartment() noexcept = default;
    ~OleApartment() { if (ready()) OleUninitialize(); }
    OleApartment(const OleApartment&) = delete;
    OleApartment& operator=(const OleApartment&) = delete;

    [[nodiscard]] bool ready() const noexcept { return SUCCEEDED(result_); }

private:
    HRESULT result_ = OleInitialize(nullptr);
};

constexpr std::wstring_view refresh_editor_registration = L"--easymarkdown-refresh-file-associations";
constexpr std::wstring_view restore_editor_registration = L"--easymarkdown-restore-file-associations";

std::optional<int> installer_command(int count, wchar_t* const* arguments) noexcept {
    if (count != 2 || !arguments) return std::nullopt;
    using easymarkdown::platform::EditorRegistrationAction;
    const std::wstring_view option(arguments[1]);
    if (option != refresh_editor_registration && option != restore_editor_registration) return std::nullopt;
    const auto action = option == refresh_editor_registration ? EditorRegistrationAction::refresh : EditorRegistrationAction::restore;
    try {
        return easymarkdown::platform::update_installed_editor_registration(action).has_value() ? 0 : 1;
    } catch (...) {
        return 1;
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    using easymarkdown::platform::show_error;
    int count = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
    if (const auto result = installer_command(count, arguments.get())) return *result;
    const OleApartment apartment;
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_TAB_CLASSES};
    if (!apartment.ready() || !InitCommonControlsEx(&controls)) {
        show_error(nullptr, L"启动失败", L"无法初始化 Windows 桌面控件。");
        return 1;
    }
    try {
        using easymarkdown::platform::tr;
        namespace updates = easymarkdown::platform::updates;
        updates::UpdateStartup startup;
        std::vector<std::wstring_view> update_arguments;
        if (const auto key = easymarkdown::app::trusted_update_key(); key && count > 1) {
            for (int index = 1; index < count; ++index) {
                update_arguments.emplace_back(arguments.get()[index]);
            }
            startup = updates::run_update_startup(update_arguments, *key, easymarkdown::app::installed_update_target());
            if (startup.exit_code) {
                return *startup.exit_code;
            }
            if (startup.consumed) {
                count = 1;
            }
        }
        easymarkdown::app::Application application(instance);
        if (!application.start(show_command, count, arguments.get())) {
            show_error(nullptr, tr(L"启动失败"), tr(L"无法创建应用窗口。"));
            return 1;
        }
        updates::signal_update_ready(startup);
        if (startup.restart == updates::UpdateRestart::previous_kept) {
            show_error(GetActiveWindow(), tr(L"软件更新"), tr(L"更新未能完成。已恢复先前安装的版本。"));
        }
        return application.run();
    } catch (...) {
        show_error(nullptr, easymarkdown::platform::tr(L"启动失败"),
            easymarkdown::platform::tr(L"应用无法完成启动。"));
        return 1;
    }
}
