#include "app/application.h"
#include "app/main_window.h"
#include "app/software_updates.h"
#include "platform/dialogs.h"
#include "platform/draft_store.h"
#include "platform/localization.h"

#include <algorithm>

namespace easymarkdown::app {
namespace {

constexpr UINT collect_closed_windows = WM_APP + 53;

std::filesystem::path test_data_directory() {
    constexpr wchar_t key[] = L"EASYMARKDOWN_TEST_DATA";
    const auto length = GetEnvironmentVariableW(key, nullptr, 0);
    if (length <= 1 || length > 32767) {
        return {};
    }
    std::wstring value(length, L'\0');
    const auto copied = GetEnvironmentVariableW(key, value.data(), length);
    if (!copied || copied >= length) {
        return {};
    }
    value.resize(copied);
    return std::filesystem::path(value);
}

std::filesystem::path data_directory() {
    auto test = test_data_directory();
    if (!test.empty()) {
        return test;
    }
    return platform::workspace_data_directory().value_or(std::filesystem::path{});
}

} // namespace

Application::Application(HINSTANCE instance)
    : instance_(instance), data_directory_(app::data_directory()),
      preferences_path_(data_directory_.empty() ? platform::preferences_file() : data_directory_ / L"preferences.ini"),
      preferences_(platform::load_preferences(preferences_path_)),
      language_(platform::resolve_app_language(preferences_.language)),
      tabs_(instance, static_cast<UINT>(WindowCommand::new_tab), static_cast<UINT>(WindowCommand::close_document),
          preferences_.document_tabs_enabled), instance_files_(test_data_directory()) {
    platform::set_ui_language(language_);
}

Application::~Application() {
    updates_.reset();
    windows_.clear();
    if (editor_registered_) {
        editor::release_control();
    }
}

bool Application::start(int show_command, int count, wchar_t** arguments) {
    std::vector<std::filesystem::path> paths;
    for (int index = 1; index < count; ++index) {
        paths.emplace_back(arguments[index]);
    }
    if (instance_files_.forward(paths) || (!instance_files_.listen() && instance_files_.forward(paths))) {
        forwarded_ = true;
        return true;
    }
    auto* initial = create_window();
    if (!initial) {
        return false;
    }
    initial->show(show_command);
    initialize_updates(initial->window_);
    for (const auto& path : paths) {
        if (!route_open(*initial, path)) {
            initial->open_initial(path);
        }
    }
    return true;
}

int Application::run() {
    if (forwarded_) {
        return 0;
    }
    drain_open_requests();
    MSG message{};
    BOOL result = 0;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!message.hwnd && (message.message == collect_closed_windows || message.message == platform::open_instance_message)) {
            if (message.message == collect_closed_windows) {
                prune_windows();
            }
            drain_open_requests();
            continue;
        }
        auto* window = window_for(message.hwnd);
        if (!window || (!TranslateAcceleratorW(window->window_, window->accelerators_, &message) &&
            !window->handle_key(message))) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        drain_open_requests();
    }
    return result == -1 ? 1 : static_cast<int>(message.wParam);
}

void Application::drain_open_requests() {
    if (exiting_ || quitting_) {
        return;
    }
    auto* target = window_for(GetActiveWindow());
    if (!target) {
        const auto visible = std::ranges::find_if(windows_, [](const auto& window) {
            return window->window_ && IsWindowVisible(window->window_);
        });
        if (visible != windows_.end()) {
            target = visible->get();
        }
    }
    if (!target || target->operation_in_progress_) {
        return;
    }
    for (const auto& path : instance_files_.take_pending()) {
        if (!route_open(*target, path)) {
            target->open_initial(path);
        }
    }
}

MainWindow* Application::create_window() {
    auto window = std::make_unique<MainWindow>(instance_, *this);
    if (!window->create()) {
        return nullptr;
    }
    auto* next = window.get();
    windows_.push_back(std::move(window));
    return next;
}

MainWindow* Application::window_for(HWND control) noexcept {
    if (!control) {
        return nullptr;
    }
    const auto root = GetAncestor(control, GA_ROOT);
    const auto match = std::ranges::find_if(windows_, [root](const auto& candidate) { return candidate->window_ == root; });
    return match == windows_.end() ? nullptr : match->get();
}

bool Application::route_open(MainWindow& origin, const std::filesystem::path& path, std::wstring_view fragment) {
    if (exiting_ || quitting_) {
        return true;
    }
    if (const HWND already_open = tabs_.find_document(path)) {
        tabs_.activate(already_open);
        if (auto* opened = window_for(already_open); opened && opened->reader_) {
            opened->reader_->jump_to_fragment(fragment);
        }
        return true;
    }
    if (!origin.session_) {
        return false;
    }
    auto* opened = create_window();
    if (!opened) {
        platform::show_error(origin.window_, platform::tr(L"打开失败"), platform::tr(L"无法创建应用窗口。"));
        return true;
    }
    opened->tab_origin_ = origin.window_;
    opened->open_initial(path);
    if (!opened->session_) {
        close_window(*opened);
    } else if (opened->reader_) {
        opened->reader_->jump_to_fragment(fragment);
    }
    return true;
}

void Application::show_welcome() {
    if (exiting_ || quitting_) return;
    const auto empty = std::ranges::find_if(windows_, [](const auto& window) {
        return window->window_ && !window->session_;
    });
    auto* welcome = empty == windows_.end() ? create_window() : empty->get();
    if (!welcome) return;
    welcome->refresh_recent();
    welcome->show(SW_RESTORE);
    SetActiveWindow(welcome->window_);
    SetFocus(welcome->open_button_);
}

bool Application::path_available(const MainWindow& origin, const std::filesystem::path& path) const {
    const HWND existing = tabs_.find_document(path);
    return !existing || existing == origin.window_;
}

bool Application::register_editor() noexcept {
    if (!editor_registered_) {
        editor_registered_ = editor::register_control(instance_);
    }
    return editor_registered_;
}

void Application::close_window(MainWindow& window) noexcept {
    if (!window.window_) {
        return;
    }
    const bool last = std::ranges::count_if(windows_, [](const auto& candidate) { return candidate->window_ != nullptr; }) == 1;
    if (!quitting_ && last && !instance_files_.pause_if_idle()) {
        return;
    }
    window.record_workspace_position();
    window.discard_closed_draft();
    if (!DestroyWindow(window.window_) && last && !quitting_) {
        instance_files_.resume();
    }
}

bool Application::exit(const std::function<bool()>& after_confirmation) {
    if (exiting_) {
        return false;
    }
    struct ExitRequest {
        bool& active;
        std::vector<MainWindow*> frozen;

        ~ExitRequest() {
            for (const auto* window : frozen) {
                if (window->window_ && window->editor_) {
                    window->editor_->set_read_only(false);
                }
            }
            active = false;
        }
    } request{exiting_};
    exiting_ = true;
    request.frozen.reserve(windows_.size());
    // Save prompts have nested event loops. Freeze all editors before displaying the first prompt.
    for (const auto& window : windows_) {
        if (window->window_ && window->editor_ && !window->editor_->read_only()) {
            request.frozen.push_back(window.get());
            window->editor_->set_read_only(true);
        }
    }
    for (const auto& window : windows_) {
        if (window->window_ && window->session_ && window->session_->modified) {
            tabs_.activate(window->window_);
            if (!window->confirm_leave()) {
                return false;
            }
        }
    }
    if (!instance_files_.pause_if_idle()) {
        return false;
    }
    struct ResumeRequestsOnFailure {
        Application& application;
        ~ResumeRequestsOnFailure() {
            if (!application.quitting_) {
                application.instance_files_.resume();
            }
        }
    } requests{*this};
    if (after_confirmation && !after_confirmation()) {
        return false;
    }
    quitting_ = true;
    for (const auto& window : windows_) {
        close_window(*window);
    }
    return true;
}

void Application::window_destroyed(HWND handle) noexcept {
    tabs_.remove_window(handle);
    set_updates_owner(GetActiveWindow() == handle ? nullptr : GetActiveWindow());
    PostThreadMessageW(GetCurrentThreadId(), collect_closed_windows, 0, 0);
}

void Application::prune_windows() {
    std::erase_if(windows_, [](const auto& window) { return window->window_ == nullptr; });
    if (windows_.empty()) {
        PostQuitMessage(0);
    }
}

void Application::update_preferences(platform::Preferences preferences) {
    if (const auto saved = platform::save_preferences(preferences_path_, preferences); !saved) {
        platform::show_error(GetActiveWindow(), platform::tr(L"设置"), platform::tr(L"无法保存设置。"));
        return;
    }
    preferences_ = std::move(preferences);
    if (updates_) {
        updates_->set_automatic(preferences_.automatic_updates);
    }
    tabs_.set_enabled(preferences_.document_tabs_enabled);
    for (const auto& window : windows_) {
        if (window->window_) {
            window->apply_preferences(preferences_);
            window->update_menu();
        }
    }
}

} // namespace easymarkdown::app
