#include "app/main_window.h"
#include "app/application.h"
#include "app/editing_toolbar.h"
#include "app/settings_associations.h"
#include "app/settings_dialog.h"
#include "app/software_updates.h"
#include "app/update_configuration.h"
#include "document/code_highlight.h"
#include "platform/dialogs.h"
#include "platform/localization.h"
#include "platform/task_dialog_theme.h"
#include "platform/window_theme.h"

namespace easymarkdown::app {
namespace {

using platform::tr;

constexpr wchar_t repository_url[] = L"https://github.com/OldSixYao/EasyMarkdown";

HRESULT CALLBACK about_callback(HWND dialog, UINT notice, WPARAM, LPARAM, LONG_PTR) noexcept {
    if (notice == TDN_HYPERLINK_CLICKED) {
        ShellExecuteW(dialog, L"open", repository_url, nullptr, nullptr, SW_SHOWNORMAL);
    }
    return S_OK;
}

std::filesystem::path executable_path() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) {
        return {};
    }
    path.resize(length);
    return path;
}

} // namespace

void MainWindow::configure_editor(editor::ScintillaEditor& view) {
    const auto& preferences = application_.preferences();
    platform::apply_control_theme(view.handle());
    view.set_appearance(static_cast<float>(preferences.editor_font_size), preferences.show_line_numbers, dark_,
        preferences.font_family);
    if (session_) {
        view.set_source_language(document::language_for_path(session_->path));
    }
}

void MainWindow::configure_reader(reader::MarkdownReader& view) {
    const auto& preferences = application_.preferences();
    platform::apply_control_theme(view.handle());
    view.set_formatting(static_cast<float>(preferences.reader_font_size),
        static_cast<float>(platform::reader_width_dips(preferences.reader_width)), dark_, preferences.font_family);
    view.set_remote_images_allowed(preferences.remote_images);
}

void MainWindow::apply_preferences(const platform::Preferences& preferences) {
    platform::apply_window_theme(window_, platform::resolve_appearance(preferences.appearance) == platform::Appearance::dark, false);
    dark_ = platform::window_is_dark(window_);
    workspace_toolbar_.refresh_theme();
    platform::set_tooltip_theme(workspace_tooltip_, dark_);
    application_.tabs().refresh_theme(window_);
    set_editing_toolbar_appearance(editing_toolbar_);
    if (editor_) {
        configure_editor(*editor_);
    }
    if (source_preview_) {
        configure_editor(*source_preview_);
        source_preview_->set_line_numbers(false);
    }
    if (reader_) {
        configure_reader(*reader_);
        reader_->refresh_appearance();
    }
    status_.set_appearance(dark_);
}

void MainWindow::show_settings() {
    constexpr SettingsOptions options{.appearance = true, .language = true, .reader_size = true, .editor_size = true,
        .line_numbers = true, .document_tabs = true, .remote_images = true, .font_family = true};
    auto draft = application_.preferences();
    while (window_) {
        std::unique_ptr<ReadyUpdate> pending;
        const SettingsSoftwareUpdate updates{
            .version = installed_version_label(),
            .unavailable_notice = application_.updates_unavailable_notice(),
            .last_check = [this] { return application_.last_update_check(); },
            .check = [&](HWND dialog) {
                pending = application_.check_updates_from_settings(dialog);
                return pending != nullptr;
            },
        };
        const auto result = show_settings_dialog(window_, draft, application_.language(), options, &updates);
        if (!result) {
            platform::show_error(window_, tr(L"设置"), tr(L"无法显示设置窗口。"));
            return;
        }
        if (result->action == SettingsAction::apply) {
            application_.update_preferences(result->preferences);
            return;
        }
        if (result->action == SettingsAction::canceled || !pending ||
            application_.install_update_from_settings(window_, *pending)) {
            return;
        }
        draft = result->preferences;
        if (window_ && !IsWindowVisible(window_)) {
            application_.tabs().activate(window_);
        }
    }
}

void MainWindow::show_about() {
    const auto version = installed_version_label();
    const auto repository = std::wstring(L"<a href=\"") + repository_url + L"\">" + tr(L"项目仓库") + L"</a>";
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hwndParent = window_;
    dialog.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_USE_HICON_MAIN | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.dwCommonButtons = TDCBF_OK_BUTTON;
    dialog.pszWindowTitle = tr(L"关于 EasyMarkdown");
    dialog.hMainIcon = reinterpret_cast<HICON>(GetClassLongPtrW(window_, GCLP_HICON));
    dialog.pszMainInstruction = L"EasyMarkdown";
    dialog.pszContent = version.c_str();
    dialog.pszFooter = repository.c_str();
    dialog.pfCallback = about_callback;
    if (FAILED(platform::show_task_dialog(dialog))) {
        platform::show_message_box(window_, version.c_str(), dialog.pszWindowTitle, MB_OK | MB_ICONINFORMATION);
    }
}

void MainWindow::show_default_editor_settings() {
    const auto executable = executable_path();
    if (executable.empty() || !show_file_associations_dialog(window_, executable, application_.language(), {},
            application_.preferences().appearance)) {
        platform::show_error(window_, tr(L"默认编辑器"), tr(L"无法显示默认编辑器设置。"));
    }
}

void MainWindow::sync_status() {
    if (!session_) {
        status_.clear();
        return;
    }
    if (!GetDlgItem(window_, document_status_id) && !status_.create(window_, instance_)) {
        return;
    }
    status_.set_language(application_.language());
    status_.set_font(font_);
    status_.set_appearance(dark_);
    if (editor_) {
        status_.bind_editor(editor_->handle());
    } else {
        status_.bind_snapshot(session_->source);
    }
}

void MainWindow::sync_tab() {
    if (!session_) {
        return;
    }
    bool activate = false;
    if (!tab_attached_) {
        tab_attached_ = application_.tabs().attach_window(window_, session_->path, session_->modified, tab_origin_);
        tab_origin_ = nullptr;
        activate = true;
    } else {
        application_.tabs().update_window(window_, session_->path, session_->modified);
    }
    if (activate && !tab_attached_) {
        ShowWindow(window_, SW_SHOWNORMAL);
    }
}

} // namespace easymarkdown::app
