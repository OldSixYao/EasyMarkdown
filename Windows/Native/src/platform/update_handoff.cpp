#include "platform/update_handoff_internal.h"

#include <algorithm>

namespace easymarkdown::platform::updates {
namespace {

namespace fs = std::filesystem;
using handoff::FileHandle;

constexpr DWORD preparation_timeout = 15'000;
constexpr DWORD cleanup_wait = 3'000;

class LauncherStage {
public:
    explicit LauncherStage(fs::path directory) : directory_(std::move(directory)) {}
    ~LauncherStage() {
        if (!directory_.empty()) {
            handoff::remove_staging_files(directory_, true);
        }
    }
    LauncherStage(const LauncherStage&) = delete;
    LauncherStage& operator=(const LauncherStage&) = delete;

    [[nodiscard]] const fs::path& path() const noexcept { return directory_; }
    void release() noexcept { directory_.clear(); }

private:
    fs::path directory_;
};

[[nodiscard]] std::unexpected<HandoffError> fail(HandoffErrorKind kind, DWORD status = GetLastError()) noexcept {
    return std::unexpected(HandoffError{kind, status});
}

[[nodiscard]] bool inside_installation(const fs::path& staging_parent, const fs::path& installation) {
    for (auto current = staging_parent; !current.empty(); current = current.parent_path()) {
        if (handoff::same_path(current, installation)) {
            return true;
        }
        if (current == current.parent_path()) {
            break;
        }
    }
    return false;
}

[[nodiscard]] FileHandle create_request(std::string_view signed_feed) {
    constexpr auto size = static_cast<DWORD>(sizeof(handoff::Request));
    const FileHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, nullptr));
    if (!mapping) {
        return {};
    }
    const handoff::RequestView view(static_cast<handoff::Request*>(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, size)));
    if (!view) {
        return {};
    }
    std::construct_at(view.get());
    view->magic = handoff::request_magic;
    view->length = static_cast<DWORD>(signed_feed.size());
    std::ranges::copy(signed_feed, view->feed.begin());
    return handoff::share_handle(mapping.get(), FILE_MAP_READ);
}

[[nodiscard]] std::expected<void, HandoffError> launch_helper(const fs::path& executable, std::string_view signed_feed) {
    const FileHandle prepared(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!prepared) {
        return fail(HandoffErrorKind::launch);
    }
    const auto shared_event = handoff::share_handle(prepared.get(), EVENT_MODIFY_STATE);
    const auto parent = handoff::share_handle(GetCurrentProcess(), SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION);
    const auto request = create_request(signed_feed);
    if (!shared_event || !parent || !request) {
        return fail(HandoffErrorKind::launch);
    }
    std::array allowed{parent.get(), request.get(), shared_event.get()};
    const auto arguments = std::wstring(handoff::helper_option) + L" " + handoff::handle_argument(parent.get()) + L" " +
        handoff::handle_argument(request.get()) + L" " + handoff::handle_argument(shared_event.get());
    const auto child = handoff::launch_process(executable, arguments, allowed);
    if (!child) {
        return fail(HandoffErrorKind::launch);
    }

    const std::array events{prepared.get(), child.get()};
    const auto result = WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, preparation_timeout);
    const auto status = result == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT;
    if (result == WAIT_OBJECT_0 && WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT) {
        return {};
    }
    if (result == WAIT_OBJECT_0 + 1 || WaitForSingleObject(child.get(), 0) == WAIT_OBJECT_0) {
        DWORD exit_code{};
        GetExitCodeProcess(child.get(), &exit_code);
        return fail(HandoffErrorKind::helper_rejected, exit_code);
    }
    TerminateProcess(child.get(), status);
    WaitForSingleObject(child.get(), cleanup_wait);
    return fail(HandoffErrorKind::launch, status);
}

}

void UpdateStartup::CloseHandle::operator()(void* handle) const noexcept {
    ::CloseHandle(handle);
}

std::expected<void, HandoffError> start_update_handoff(const fs::path& staging_parent, const fs::path& package,
    std::string_view signed_feed) {
    if (!staging_parent.is_absolute() || !package.is_absolute() || signed_feed.empty() || signed_feed.size() > maximum_feed_bytes) {
        return fail(HandoffErrorKind::staging, ERROR_INVALID_PARAMETER);
    }
    const auto self = handoff::running_image();
    if (!self || !handoff::same_path(self->filename(), handoff::executable_name)) {
        return fail(HandoffErrorKind::staging, ERROR_INVALID_NAME);
    }
    const auto installation = detail::open_directory(self->parent_path());
    const auto installation_path = installation ? detail::final_directory(installation.get()) : std::nullopt;
    const auto parent = detail::open_directory(staging_parent);
    const auto staging_path = parent ? detail::final_directory(parent.get()) : std::nullopt;
    const auto id = detail::unique_id();
    if (!installation_path || !staging_path || !id || inside_installation(*staging_path, *installation_path)) {
        return fail(HandoffErrorKind::staging, ERROR_INVALID_PARAMETER);
    }
    auto path = *staging_path / (std::wstring(handoff::staging_prefix) + *id + std::wstring(handoff::staging_suffix));
    if (!CreateDirectoryW(path.c_str(), nullptr)) {
        return fail(HandoffErrorKind::staging);
    }
    LauncherStage stage(std::move(path));
    const auto held = detail::open_directory(stage.path());
    const auto helper = stage.path() / handoff::executable_name;
    if (!held || !handoff::copy_file(*self, helper) || !handoff::copy_file(package, stage.path() / handoff::package_name)) {
        return fail(HandoffErrorKind::staging);
    }
    const auto launched = launch_helper(helper, signed_feed);
    if (launched) {
        stage.release();
    }
    return launched;
}

UpdateStartup run_update_startup(std::span<const std::wstring_view> arguments, const P256PublicKey& trusted_key,
    UpdateTarget target) {
    UpdateStartup startup;
    if (arguments.empty()) {
        return startup;
    }
    if (arguments.front() == handoff::helper_option) {
        startup.consumed = true;
        try {
            startup.exit_code = handoff::run_helper(arguments, trusted_key, target);
        } catch (const std::exception&) {
            OutputDebugStringW(L"EasyMarkdown: the update helper failed.\n");
            startup.exit_code = handoff::failed_handoff_exit_code;
        }
        return startup;
    }
    if (arguments.front() != handoff::ready_option) {
        return startup;
    }
    startup.consumed = true;
    startup.exit_code = handoff::invalid_handoff_exit_code;
    if (arguments.size() != 4 || arguments[1] == arguments[2] || (arguments[3] != L"installed" && arguments[3] != L"previous")) {
        return startup;
    }
    auto acknowledgement = handoff::inherited_handle(arguments[1]);
    auto helper = handoff::inherited_handle(arguments[2]);
    if (!acknowledgement || !helper || !handoff::is_parent_process(helper.get())) {
        return startup;
    }
    const auto image = handoff::running_image(helper.get());
    if (!image || !handoff::same_path(image->filename(), handoff::executable_name) || !handoff::valid_stage(image->parent_path())) {
        return startup;
    }
    startup.ready_.reset(acknowledgement.release());
    startup.helper_.reset(helper.release());
    startup.staging_directory_ = image->parent_path();
    startup.restart = arguments[3] == L"installed" ? UpdateRestart::installed : UpdateRestart::previous_kept;
    startup.exit_code.reset();
    return startup;
}

void signal_update_ready(UpdateStartup& startup) noexcept {
    if (!startup.ready_ || !SetEvent(startup.ready_.get())) {
        return;
    }
    startup.ready_.reset();
    if (startup.helper_ && WaitForSingleObject(startup.helper_.get(), cleanup_wait) == WAIT_OBJECT_0) {
        handoff::remove_staging_files(startup.staging_directory_, true);
    }
    startup.helper_.reset();
}

}
