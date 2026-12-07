#pragma once

#include "app/document_tabs.h"
#include "platform/open_instance.h"
#include "platform/preferences.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace easymarkdown::app {

class MainWindow;
class SoftwareUpdates;
struct ReadyUpdate;
enum class InstallChoice;

class Application {
public:
    explicit Application(HINSTANCE instance);
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    [[nodiscard]] bool start(int show_command, int count, wchar_t** arguments);
    [[nodiscard]] int run();
    [[nodiscard]] bool route_open(MainWindow& origin, const std::filesystem::path& path, std::wstring_view fragment = {});
    void show_welcome();
    [[nodiscard]] bool path_available(const MainWindow& origin, const std::filesystem::path& path) const;
    [[nodiscard]] bool register_editor() noexcept;
    void close_window(MainWindow& window) noexcept;
    [[nodiscard]] bool exit(const std::function<bool()>& after_confirmation = {});
    void window_destroyed(HWND handle) noexcept;
    void check_updates(HWND owner);
    [[nodiscard]] bool updates_configured() const noexcept;
    [[nodiscard]] std::wstring updates_unavailable_notice() const;
    [[nodiscard]] std::optional<std::chrono::sys_seconds> last_update_check() const noexcept;
    [[nodiscard]] std::unique_ptr<ReadyUpdate> check_updates_from_settings(HWND dialog);
    [[nodiscard]] bool install_update_from_settings(HWND owner, ReadyUpdate& update);
    void set_updates_owner(HWND owner) noexcept;

    [[nodiscard]] DocumentTabCoordinator& tabs() noexcept { return tabs_; }
    [[nodiscard]] const platform::Preferences& preferences() const noexcept { return preferences_; }
    [[nodiscard]] platform::AppLanguage language() const noexcept { return language_; }
    [[nodiscard]] const std::filesystem::path& data_directory() const noexcept { return data_directory_; }
    [[nodiscard]] bool choosing_exit() const noexcept { return exiting_; }
    void update_preferences(platform::Preferences preferences);

private:
    [[nodiscard]] MainWindow* create_window();
    [[nodiscard]] MainWindow* window_for(HWND control) noexcept;
    void prune_windows();
    void drain_open_requests();
    void initialize_updates(HWND owner);
    [[nodiscard]] InstallChoice install_update(ReadyUpdate& update);

    struct SettingsUpdateRequest;

    HINSTANCE instance_;
    std::filesystem::path data_directory_;
    std::filesystem::path preferences_path_;
    platform::Preferences preferences_;
    platform::AppLanguage language_;
    DocumentTabCoordinator tabs_;
    platform::OpenInstance instance_files_;
    std::unique_ptr<SoftwareUpdates> updates_;
    SettingsUpdateRequest* settings_update_request_{};
    std::vector<std::unique_ptr<MainWindow>> windows_;
    bool editor_registered_{};
    bool exiting_{};
    bool forwarded_{};
    bool quitting_{};
};

} // namespace easymarkdown::app
