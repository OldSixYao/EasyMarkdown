#include "app/software_updates.h"
#include "app/software_updates_job.h"
#include "platform/localization.h"
#include "platform/task_dialog_theme.h"

#include <commctrl.h>

#include <algorithm>
#include <format>
#include <utility>

namespace easymarkdown::app {
namespace {

namespace updates = platform::updates;
using software_update_detail::CheckKind;
using software_update_detail::UpdateFailure;
using software_update_detail::UpdateJob;
using software_update_detail::UpdatePhase;
using platform::tr;
using platform::tr_format;
using namespace std::chrono_literals;

constexpr wchar_t message_class[] = L"EasyMarkdown.SoftwareUpdates";
constexpr UINT_PTR schedule_timer = 1;
constexpr UINT pulse_message = WM_APP + 58;
constexpr auto startup_delay = 12s;
constexpr auto schedule_interval = 60s;
constexpr auto progress_interval = 125ms;
constexpr std::uint64_t bytes_per_mebibyte = 1024 * 1024;

bool current_process_window(HWND window) noexcept {
    DWORD owner{};
    return window && GetWindowThreadProcessId(window, &owner) && owner == GetCurrentProcessId();
}

bool can_offer(HWND owner, bool explicit_request = false) noexcept {
    if (!current_process_window(owner) || !IsWindowVisible(owner) || !IsWindowEnabled(owner) || IsIconic(owner)) {
        return false;
    }
    const auto foreground = GetForegroundWindow();
    return foreground == owner || (explicit_request && !foreground && GetActiveWindow() == owner);
}

bool isolated_test_process() noexcept {
    return GetEnvironmentVariableW(L"EASYMARKDOWN_TEST_DATA", nullptr, 0) != 0;
}

std::chrono::sys_seconds check_time() noexcept {
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
}

std::wstring version_label(updates::Version version) {
    return std::format(L"{}.{}.{}", version.major, version.minor, version.patch);
}

void show_notice(HWND owner, HINSTANCE instance, PCWSTR message, bool error = false) noexcept {
    if (current_process_window(owner)) {
        const TASKDIALOGCONFIG config{.cbSize = sizeof(TASKDIALOGCONFIG), .hwndParent = owner, .hInstance = instance,
            .dwCommonButtons = TDCBF_OK_BUTTON, .pszWindowTitle = tr(L"软件更新"),
            .pszMainIcon = error ? TD_WARNING_ICON : TD_INFORMATION_ICON, .pszMainInstruction = message};
        static_cast<void>(platform::show_task_dialog(config));
    }
}

bool confirm_action(HWND owner, HINSTANCE instance, PCWSTR heading, PCWSTR detail, PCWSTR accept) noexcept {
    const TASKDIALOG_BUTTON buttons[]{{IDOK, accept}, {IDCANCEL, tr(L"稍后")}};
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.hInstance = instance;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = tr(L"软件更新");
    config.pszMainInstruction = heading;
    config.pszContent = detail;
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = IDCANCEL;
    int selected{};
    return SUCCEEDED(platform::show_task_dialog(config, &selected)) && selected == IDOK;
}

PCWSTR failure_label(UpdateFailure failure) noexcept {
    switch (failure) {
    case UpdateFailure::network: return tr(L"无法连接更新服务。");
    case UpdateFailure::signature: return tr(L"无法验证更新清单。");
    case UpdateFailure::package: return tr(L"无法验证下载的更新。");
    case UpdateFailure::storage: return tr(L"无法保存下载的更新。");
    }
    return tr(L"无法启动软件更新。");
}

struct ProgressDialog {
    UpdateJob& job;
    UpdatePhase phase;
    bool completed{};
    bool verifying{};
};

void update_progress(HWND dialog, ProgressDialog& state) noexcept {
    state.job.poll();
    if (!state.job.running()) {
        state.completed = true;
        SendMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
        return;
    }
    if (state.phase != UpdatePhase::downloading || state.verifying) {
        return;
    }
    const auto [received, total] = state.job.progress();
    if (!total) {
        return;
    }
    const auto percent = static_cast<unsigned>(100 * std::min(received, total) / total);
    SendMessageW(dialog, TDM_SET_PROGRESS_BAR_POS, percent, 0);
    if (received >= total) {
        state.verifying = true;
        SendMessageW(dialog, TDM_SET_ELEMENT_TEXT, TDE_MAIN_INSTRUCTION,
            reinterpret_cast<LPARAM>(tr(L"正在验证下载的更新…")));
        SendMessageW(dialog, TDM_SET_MARQUEE_PROGRESS_BAR, TRUE, 0);
        SendMessageW(dialog, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
    }
}

HRESULT CALLBACK progress_proc(HWND dialog, UINT notification, WPARAM button, LPARAM, LONG_PTR data) noexcept {
    auto& state = *reinterpret_cast<ProgressDialog*>(data);
    switch (notification) {
    case TDN_CREATED:
        if (state.phase == UpdatePhase::checking) {
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
        } else {
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
        }
        break;
    case TDN_TIMER:
        update_progress(dialog, state);
        break;
    case TDN_BUTTON_CLICKED:
        if (button == IDCANCEL && !state.completed) {
            state.job.cancel();
        }
        break;
    case TDN_DESTROYED:
        if (!state.completed) {
            state.job.cancel();
        }
        break;
    default:
        break;
    }
    return S_OK;
}

bool show_progress(HWND owner, HINSTANCE instance, UpdateJob& job, UpdatePhase phase) noexcept {
    const bool checking = phase == UpdatePhase::checking;
    const TASKDIALOG_BUTTON cancel{IDCANCEL, tr(L"取消")};
    ProgressDialog state{job, phase};
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.hInstance = instance;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_CALLBACK_TIMER |
        (checking ? TDF_SHOW_MARQUEE_PROGRESS_BAR : TDF_SHOW_PROGRESS_BAR);
    config.pszWindowTitle = tr(L"软件更新");
    config.pszMainInstruction = checking ? tr(L"正在检查更新…") : tr(L"正在下载更新…");
    config.cButtons = 1;
    config.pButtons = &cancel;
    config.nDefaultButton = IDCANCEL;
    config.pfCallback = &progress_proc;
    config.lpCallbackData = reinterpret_cast<LONG_PTR>(&state);
    if (FAILED(TaskDialogIndirect(&config, nullptr, nullptr, nullptr))) {
        job.cancel();
        return false;
    }
    return true;
}

} // namespace

class SoftwareUpdates::Impl {
public:
    Impl(HINSTANCE instance, std::filesystem::path data, std::optional<updates::P256PublicKey> key,
        updates::UpdateTarget target, InstallUpdate install, const std::shared_ptr<updates::UpdateTransport>& transport)
        : instance_(instance), has_key_(key.has_value()), install_(std::move(install)),
          job_(std::move(data), isolated_test_process() && !transport ? std::nullopt : key, target, transport) {
        if (job_.configured() && install_) {
            message_window_ = create_message_window();
        }
    }

    ~Impl() {
        job_.cancel();
        if (message_window_) {
            DestroyWindow(message_window_);
        }
    }

    [[nodiscard]] bool configured() const noexcept { return message_window_ != nullptr; }
    [[nodiscard]] auto last_check() const noexcept { return job_.last_check(); }

    void set_owner(HWND owner) noexcept {
        owner_ = owner;
        if (message_window_) {
            PostMessageW(message_window_, pulse_message, 0, 0);
        }
    }

    void set_automatic(bool enabled) noexcept {
        automatic_ = configured() && enabled;
        if (!automatic_ && check_was_automatic_ && !presenting_) {
            job_.cancel();
        }
        schedule();
    }

    void cancel() noexcept {
        job_.cancel();
        schedule();
    }

    void check(HWND owner);

private:
    class Presentation {
    public:
        explicit Presentation(Impl& updater) noexcept : updater_(updater) {
            updater_.presenting_ = true;
            updater_.schedule();
        }
        ~Presentation() { updater_.presenting_ = false; updater_.schedule(); }
        Presentation(const Presentation&) = delete;
        Presentation& operator=(const Presentation&) = delete;
    private:
        Impl& updater_;
    };

    [[nodiscard]] HWND create_message_window() noexcept;
    static LRESULT CALLBACK wnd_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    void pulse();
    void schedule() noexcept;
    void offer_download(HWND owner);
    void offer_install(HWND owner);
    void show_failure(HWND owner) const noexcept;

    HINSTANCE instance_;
    HWND message_window_{};
    HWND owner_{};
    bool has_key_{};
    bool automatic_{};
    bool check_was_automatic_{};
    bool presenting_{};
    std::chrono::steady_clock::time_point next_automatic_{std::chrono::steady_clock::now() + startup_delay};
    InstallUpdate install_;
    UpdateJob job_;
};

HWND SoftwareUpdates::Impl::create_message_window() noexcept {
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &Impl::wnd_proc;
    window_class.hInstance = instance_;
    window_class.lpszClassName = message_class;
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return nullptr;
    }
    return CreateWindowExW(0, message_class, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance_, this);
}

LRESULT CALLBACK SoftwareUpdates::Impl::wnd_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    } else if (self && (message == pulse_message || (message == WM_TIMER && wparam == schedule_timer))) {
        try {
            self->pulse();
        } catch (...) {
            self->job_.cancel();
            OutputDebugStringW(L"EasyMarkdown: software update event failed.\n");
            self->schedule();
        }
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void SoftwareUpdates::Impl::pulse() {
    if (presenting_) {
        return;
    }
    job_.poll();
    if (can_offer(owner_)) {
        if (job_.phase() == UpdatePhase::available || job_.phase() == UpdatePhase::ready) {
            const Presentation presenting(*this);
            if (job_.phase() == UpdatePhase::ready) {
                offer_install(owner_);
            } else {
                offer_download(owner_);
            }
            return;
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (automatic_ && current_process_window(owner_) && now >= next_automatic_ && !job_.running()) {
        next_automatic_ = now + schedule_interval;
        if (job_.phase() != UpdatePhase::available && job_.phase() != UpdatePhase::ready &&
            job_.begin_check(CheckKind::daily, check_time())) {
            check_was_automatic_ = true;
        }
    }
    schedule();
}

void SoftwareUpdates::Impl::schedule() noexcept {
    if (!message_window_) {
        return;
    }
    KillTimer(message_window_, schedule_timer);
    if (presenting_) {
        return;
    }
    if (job_.running()) {
        SetTimer(message_window_, schedule_timer, static_cast<UINT>(progress_interval.count()), nullptr);
    } else if (automatic_ && current_process_window(owner_)) {
        const auto wait = std::chrono::ceil<std::chrono::milliseconds>(next_automatic_ - std::chrono::steady_clock::now());
        const auto interval = std::clamp(wait, progress_interval, std::chrono::milliseconds(schedule_interval));
        SetTimer(message_window_, schedule_timer, static_cast<UINT>(interval.count()), nullptr);
    }
}

void SoftwareUpdates::Impl::check(HWND owner) {
    if (presenting_ || !current_process_window(owner)) {
        return;
    }
    if (!configured()) {
        show_notice(owner, instance_, has_key_ ? tr(L"无法启动软件更新。") : tr(L"此版本尚未配置 Windows 更新签名公钥。"));
        return;
    }
    set_owner(owner);
    const Presentation presenting(*this);
    job_.poll();
    if (job_.phase() == UpdatePhase::available) {
        offer_download(owner);
        return;
    }
    if (job_.phase() == UpdatePhase::ready) {
        offer_install(owner);
        return;
    }
    if (!job_.running() && !job_.begin_check(CheckKind::explicit_request, check_time())) {
        show_notice(owner, instance_, tr(L"无法启动软件更新。"), true);
        return;
    }
    check_was_automatic_ = false;
    if (!show_progress(owner, instance_, job_, UpdatePhase::checking)) {
        show_notice(owner, instance_, tr(L"无法启动软件更新。"), true);
        return;
    }
    if (!can_offer(owner, true)) {
        return;
    }
    if (job_.phase() == UpdatePhase::available) {
        offer_download(owner);
    } else if (job_.phase() == UpdatePhase::up_to_date) {
        show_notice(owner, instance_, tr(L"当前已是最新版本。"));
    } else {
        show_failure(owner);
    }
}

void SoftwareUpdates::Impl::offer_download(HWND owner) {
    const auto offer = job_.offer();
    if (!offer || !current_process_window(owner)) {
        return;
    }
    const auto title = tr_format(L"发现新版本 {0}。", {version_label(offer->version)});
    const auto size = std::format(L"{:.1f}", static_cast<double>(offer->package_bytes) / bytes_per_mebibyte);
    auto description = tr_format(L"下载安装包，共 {0} MiB。", {size});
    if (!offer->release_notes.empty()) {
        description.append(L"\r\n\r\n");
        for (const wchar_t unit : offer->release_notes) {
            if (unit == L'\n') {
                description.push_back(L'\r');
            }
            description.push_back(unit);
        }
    }
    if (!confirm_action(owner, instance_, title.c_str(), description.c_str(), tr(L"下载"))) {
        job_.cancel();
        return;
    }
    if (!job_.begin_download()) {
        show_failure(owner);
        return;
    }
    if (!show_progress(owner, instance_, job_, UpdatePhase::downloading)) {
        show_notice(owner, instance_, tr(L"无法启动软件更新。"), true);
        return;
    }
    if (can_offer(owner, true)) {
        if (job_.phase() == UpdatePhase::ready) {
            offer_install(owner);
        } else {
            show_failure(owner);
        }
    }
}

void SoftwareUpdates::Impl::offer_install(HWND owner) {
    auto update = job_.take_ready();
    if (!update || !current_process_window(owner)) {
        return;
    }
    const auto heading = tr_format(L"版本 {0} 已下载并通过验证。", {version_label(update->release.version())});
    if (confirm_action(owner, instance_, heading.c_str(), tr(L"现在安装并重新启动？"), tr(L"安装并重新启动"))) {
        if (install_(owner, *update) == InstallChoice::failed) {
            show_notice(owner, instance_, tr(L"无法开始安装。"), true);
        }
    }
}

void SoftwareUpdates::Impl::show_failure(HWND owner) const noexcept {
    if (job_.phase() == UpdatePhase::failed) {
        show_notice(owner, instance_, failure_label(job_.failure()), true);
    }
}

SoftwareUpdates::SoftwareUpdates(HINSTANCE instance, std::filesystem::path data,
    std::optional<updates::P256PublicKey> key, updates::UpdateTarget target, InstallUpdate install,
    std::shared_ptr<updates::UpdateTransport> transport)
    : impl_(std::make_unique<Impl>(instance, std::move(data), key, target, std::move(install), transport)) {}

SoftwareUpdates::~SoftwareUpdates() = default;
bool SoftwareUpdates::configured() const noexcept { return impl_->configured(); }
std::optional<std::chrono::sys_seconds> SoftwareUpdates::last_check() const noexcept { return impl_->last_check(); }
void SoftwareUpdates::set_owner(HWND owner) noexcept { impl_->set_owner(owner); }
void SoftwareUpdates::set_automatic(bool enabled) noexcept { impl_->set_automatic(enabled); }
void SoftwareUpdates::check(HWND owner) { impl_->check(owner); }
void SoftwareUpdates::cancel() noexcept { impl_->cancel(); }

} // namespace easymarkdown::app
