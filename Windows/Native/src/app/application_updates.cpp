#include "app/application.h"
#include "app/software_updates.h"
#include "app/update_configuration.h"
#include "platform/dialogs.h"
#include "platform/localization.h"
#include "platform/update_handoff.h"

#include <utility>

namespace easymarkdown::app {
namespace {

std::optional<platform::updates::P256PublicKey> configured_update_key() noexcept {
    const bool isolated = GetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DATA", nullptr, 0) != 0;
    return isolated ? std::nullopt : trusted_update_key();
}

} // namespace

struct Application::SettingsUpdateRequest {
    HWND dialog;
    std::unique_ptr<ReadyUpdate> pending;
};

void Application::initialize_updates(HWND owner) {
    updates_ = std::make_unique<SoftwareUpdates>(instance_, data_directory_, configured_update_key(),
        installed_update_target(), [this](HWND dialog, ReadyUpdate& update) {
            if (settings_update_request_ && settings_update_request_->dialog == dialog) {
                // Keep the verified package alive until the settings modal has enabled its owner again.
                settings_update_request_->pending = std::make_unique<ReadyUpdate>(std::move(update));
                return InstallChoice::started;
            }
            return install_update(update);
        });
    updates_->set_owner(owner);
    updates_->set_automatic(preferences_.automatic_updates);
}

InstallChoice Application::install_update(ReadyUpdate& update) {
    bool contacted_helper = false;
    const auto start = [&] {
        contacted_helper = true;
        return platform::updates::start_update_handoff(data_directory_ / update_staging_folder,
            update.package.path(), update.signed_feed).has_value();
    };
    if (exit(start)) {
        return InstallChoice::started;
    }
    return contacted_helper ? InstallChoice::failed : InstallChoice::canceled;
}

void Application::check_updates(HWND owner) {
    if (updates_) {
        updates_->check(owner);
    } else {
        platform::show_error(owner, platform::tr(L"软件更新"), platform::tr(L"无法启动软件更新。"));
    }
}

bool Application::updates_configured() const noexcept {
    return updates_ && updates_->configured();
}

std::wstring Application::updates_unavailable_notice() const {
    if (updates_configured()) {
        return {};
    }
    return configured_update_key() ? platform::tr(L"无法启动软件更新。")
        : platform::tr(L"此版本尚未配置 Windows 更新签名公钥。");
}

std::optional<std::chrono::sys_seconds> Application::last_update_check() const noexcept {
    return updates_ ? updates_->last_check() : std::nullopt;
}

std::unique_ptr<ReadyUpdate> Application::check_updates_from_settings(HWND dialog) {
    const HWND owner = GetWindow(dialog, GW_OWNER);
    if (!window_for(owner) || settings_update_request_ || exiting_ || quitting_) {
        return {};
    }

    SettingsUpdateRequest request{.dialog = dialog};
    struct RestoreOwner {
        Application& application;
        HWND owner;
        ~RestoreOwner() {
            application.settings_update_request_ = nullptr;
            application.set_updates_owner(owner);
        }
    } restore{*this, owner};
    settings_update_request_ = &request;
    check_updates(dialog);
    return std::move(request.pending);
}

bool Application::install_update_from_settings(HWND owner, ReadyUpdate& update) {
    const auto result = install_update(update);
    if (result == InstallChoice::failed) {
        const HWND active = GetActiveWindow();
        platform::show_error(window_for(active) ? active : owner, platform::tr(L"软件更新"),
            platform::tr(L"无法开始安装。"));
    }
    return result == InstallChoice::started;
}

void Application::set_updates_owner(HWND owner) noexcept {
    if (updates_) {
        const auto* window = window_for(owner);
        updates_->set_owner(window ? owner : nullptr);
    }
}

} // namespace easymarkdown::app
