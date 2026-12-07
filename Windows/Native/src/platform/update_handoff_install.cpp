#include "platform/update_handoff_internal.h"

namespace easymarkdown::platform::updates::handoff {
namespace {

constexpr DWORD parent_exit_timeout = 120'000;
constexpr DWORD startup_timeout = 15'000;
constexpr DWORD failed_process_timeout = 5'000;

struct ParentInstallation {
    FileHandle directory;
    FileHandle running_copy;
    fs::path executable;
    FILE_ID_INFO original;
};

class PackageCleanup {
public:
    explicit PackageCleanup(const fs::path& directory) : directory_(directory) {}
    ~PackageCleanup() { remove_staging_files(directory_, false); }

private:
    const fs::path& directory_;
};

struct RestartedProcess {
    FileHandle ready;
    FileHandle child;
};

[[nodiscard]] std::optional<ParentInstallation> identify_installation(HANDLE parent, const fs::path& helper) {
    const auto original = running_image(parent);
    if (!original || !same_path(original->filename(), executable_name)) {
        return std::nullopt;
    }
    auto directory = detail::open_directory(original->parent_path());
    const auto resolved = directory ? detail::final_directory(directory.get()) : std::nullopt;
    if (!resolved || same_path(*resolved, helper.parent_path())) {
        return std::nullopt;
    }
    const auto executable = *resolved / original->filename();
    const auto original_image = open_image(executable);
    auto helper_image = open_image(helper);
    const auto image_id = file_identity(original_image.get());
    if (!image_id || !helper_image || !same_image_bytes(original_image.get(), helper_image.get())) {
        return std::nullopt;
    }
    return ParentInstallation{std::move(directory), std::move(helper_image), executable, *image_id};
}

[[nodiscard]] FileHandle lock_handoff(const fs::path& installed_executable) {
    const auto directory = installed_executable.parent_path();
    const auto name = L"." + directory.filename().native() + L".easymarkdown-handoff.lock";
    const auto raw = CreateFileW((directory.parent_path() / name).c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    return raw == INVALID_HANDLE_VALUE ? FileHandle{} : FileHandle(raw);
}

[[nodiscard]] FileHandle verify_original(const ParentInstallation& installation) {
    auto file = open_image(installation.executable);
    const auto identity = file_identity(file.get());
    if (!identity || !same_file(*identity, installation.original) ||
        !same_image_bytes(file.get(), installation.running_copy.get())) {
        return {};
    }
    return file;
}

[[nodiscard]] std::optional<RestartedProcess> restart(const fs::path& image, bool recovered) {
    FileHandle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ready) {
        return std::nullopt;
    }
    const auto inherited_event = share_handle(ready.get(), EVENT_MODIFY_STATE);
    const auto helper = share_handle(GetCurrentProcess(), SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION);
    if (!inherited_event || !helper) {
        return std::nullopt;
    }
    std::array allowed{inherited_event.get(), helper.get()};
    const auto arguments = std::wstring(ready_option) + L" " + handle_argument(inherited_event.get()) + L" " +
        handle_argument(helper.get()) + (recovered ? L" previous" : L" installed");
    auto child = launch_process(image, arguments, allowed);
    if (!child) {
        return std::nullopt;
    }
    return RestartedProcess{std::move(ready), std::move(child)};
}

[[nodiscard]] bool wait_for_healthy_restart(const RestartedProcess& process) {
    if (!process.ready) {
        return false;
    }
    const std::array events{process.ready.get(), process.child.get()};
    if (WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, startup_timeout) != WAIT_OBJECT_0) {
        return false;
    }
    return WaitForSingleObject(process.child.get(), 0) == WAIT_TIMEOUT;
}

[[nodiscard]] bool stop_failed_restart(const RestartedProcess& process) noexcept {
    if (WaitForSingleObject(process.child.get(), 0) == WAIT_OBJECT_0) {
        return true;
    }
    return TerminateProcess(process.child.get(), ERROR_APP_INIT_FAILURE) &&
        WaitForSingleObject(process.child.get(), failed_process_timeout) == WAIT_OBJECT_0;
}

[[nodiscard]] bool restart_original(const ParentInstallation& installation) {
    const auto directory = detail::open_directory(installation.executable.parent_path());
    const auto image = verify_original(installation);
    if (!directory || !image) {
        return false;
    }
    const auto restarted = restart(installation.executable, true);
    return restarted && wait_for_healthy_restart(*restarted);
}

[[nodiscard]] bool install_and_restart(VerifiedPackage& package, const ParentInstallation& original,
    const StagedUpdate& authenticated) {
    const auto installation = original.executable.parent_path();
    const auto backup = install_verified_update(package, installation);
    if (!backup) {
        const auto& error = backup.error();
        if (error.kind == InstallErrorKind::recovery_required && !error.backup.empty()) {
            static_cast<void>(restore_previous_installation(installation, error.backup));
        }
        static_cast<void>(restart_original(original));
        return false;
    }

    std::optional<RestartedProcess> candidate;
    {
        const auto directory = detail::open_directory(installation);
        const auto expected = open_image(authenticated.directory() / executable_name);
        const auto installed = open_image(original.executable);
        if (directory && expected && installed && same_image_bytes(expected.get(), installed.get())) {
            // Keep the installed file pinned until CreateProcess has opened that same path.
            candidate = restart(original.executable, false);
        }
    }
    if (candidate && wait_for_healthy_restart(*candidate)) {
        if (!finalize_installation(installation)) {
            OutputDebugStringW(L"EasyMarkdown: the new version started, but its rollback backup could not be archived.\n");
        }
        return true;
    }
    if (candidate && !stop_failed_restart(*candidate)) {
        return false;
    }
    if (restore_previous_installation(installation, *backup)) {
        static_cast<void>(restart_original(original));
    }
    return false;
}

}

int run_helper(std::span<const std::wstring_view> arguments, const P256PublicKey& key, UpdateTarget target) {
    if (arguments.size() != 4 || arguments[1] == arguments[2] || arguments[1] == arguments[3] || arguments[2] == arguments[3]) {
        return invalid_handoff_exit_code;
    }
    const auto parent = inherited_handle(arguments[1]);
    const auto mapping = inherited_handle(arguments[2]);
    const auto prepared = inherited_handle(arguments[3]);
    if (!parent || !mapping || !prepared || !is_parent_process(parent.get())) {
        return invalid_handoff_exit_code;
    }
    const auto helper = running_image();
    if (!helper || !same_path(helper->filename(), executable_name) || !valid_stage(helper->parent_path())) {
        return invalid_handoff_exit_code;
    }
    const auto stage_directory = helper->parent_path();
    const PackageCleanup cleanup(stage_directory);
    auto original = identify_installation(parent.get(), *helper);
    const auto native_image = running_image(parent.get(), PROCESS_NAME_NATIVE);
    if (!original || !native_image) {
        return invalid_handoff_exit_code;
    }
    const auto exclusive = lock_handoff(original->executable);
    if (!exclusive) {
        return invalid_handoff_exit_code;
    }
    const RequestView request(static_cast<Request*>(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, sizeof(Request))));
    if (!request || request->magic != request_magic || request->length > maximum_feed_bytes || request->length == 0) {
        return invalid_handoff_exit_code;
    }
    const auto verified = check_update(feed_url, {request->feed.data(), request->length}, key, target);
    if (!verified || !*verified) {
        return invalid_handoff_exit_code;
    }
    auto package = open_verified_package(**verified, stage_directory / package_name);
    if (!package) {
        return invalid_handoff_exit_code;
    }
    const auto authenticated = stage_update_package(*package, stage_directory);
    if (!authenticated || !installation_available(*native_image, parent.get()) || !SetEvent(prepared.get())) {
        return invalid_handoff_exit_code;
    }
    // The retained process object cannot be substituted by reuse of its numeric ID.
    if (WaitForSingleObject(parent.get(), parent_exit_timeout) != WAIT_OBJECT_0 || !verify_original(*original)) {
        return failed_handoff_exit_code;
    }
    // The installation directory itself must not be held without delete sharing during the transaction.
    original->directory.reset();
    if (!installation_available(*native_image, parent.get())) {
        static_cast<void>(restart_original(*original));
        return failed_handoff_exit_code;
    }
    return install_and_restart(*package, *original, *authenticated) ? 0 : failed_handoff_exit_code;
}

}
