#include "platform/update_package_internal.h"

#include <algorithm>

namespace easymarkdown::platform::updates {
namespace {

namespace fs = std::filesystem;

constexpr std::wstring_view backup_suffix = L".easymarkdown-previous";
constexpr std::wstring_view lock_suffix = L".easymarkdown-update.lock";
constexpr std::wstring_view displaced_suffix = L".easymarkdown-replaced-";
constexpr std::wstring_view archived_suffix = L".easymarkdown-kept-";

struct InstallLocation {
    detail::FileHandle parent;
    fs::path target;
};

struct CloseFind {
    void operator()(HANDLE handle) const noexcept { FindClose(handle); }
};

[[nodiscard]] fs::path sibling(const fs::path& target, std::wstring_view suffix) {
    return target.parent_path() / (L"." + target.filename().native() + std::wstring(suffix));
}

[[nodiscard]] std::optional<InstallLocation> locate(const fs::path& installation, std::size_t maximum_leaf = 160) {
    std::error_code error;
    const auto path = fs::absolute(installation, error).lexically_normal();
    const auto leaf = path.filename();
    const auto& name = leaf.native();
    if (installation.empty() || error || name.empty() || name.size() > maximum_leaf ||
        name.back() == L'.' || name.back() == L' ' || name.find_first_of(L"<>:\"|?*") != std::wstring::npos) {
        return std::nullopt;
    }
    auto parent = detail::open_directory(path.parent_path());
    const auto directory = parent ? detail::final_directory(parent.get()) : std::nullopt;
    if (!directory) {
        return std::nullopt;
    }
    return InstallLocation{std::move(parent), *directory / leaf};
}

[[nodiscard]] detail::FileHandle lock_update(const fs::path& target) {
    const auto lock_path = sibling(target, lock_suffix);
    const auto raw = CreateFileW(lock_path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    return raw == INVALID_HANDLE_VALUE ? detail::FileHandle{} : detail::FileHandle(raw);
}

[[nodiscard]] bool missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

[[nodiscard]] bool allowed_file(const WIN32_FIND_DATAW& file) {
    constexpr DWORD forbidden = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE;
    if ((file.dwFileAttributes & forbidden) != 0) {
        return false;
    }
    const std::wstring_view name(file.cFileName);
    return std::ranges::any_of(detail::release_files, [name](std::string_view allowed) {
        return std::ranges::equal(allowed, name);
    });
}

[[nodiscard]] bool dedicated_installation(const fs::path& path) {
    const auto directory = detail::open_directory(path);
    if (!directory) {
        return false;
    }
    WIN32_FIND_DATAW data{};
    const auto found = FindFirstFileW((path / L"*").c_str(), &data);
    if (found == INVALID_HANDLE_VALUE) {
        return false;
    }
    const std::unique_ptr<void, CloseFind> files(found);
    bool executable = false;
    do {
        const std::wstring_view name(data.cFileName);
        if (name == L"." || name == L"..") {
            continue;
        }
        if (!allowed_file(data)) {
            return false;
        }
        executable |= name == L"EasyMarkdown.exe";
    } while (FindNextFileW(files.get(), &data));
    return executable && GetLastError() == ERROR_NO_MORE_FILES;
}

[[nodiscard]] bool paths_match(const fs::path& first, const fs::path& second) {
    return CompareStringOrdinal(first.c_str(), -1, second.c_str(), -1, TRUE) == CSTR_EQUAL;
}

[[nodiscard]] bool current_installation(const fs::path& directory) {
    std::wstring file(32'768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, file.data(), static_cast<DWORD>(file.size()));
    if (length == 0 || length >= file.size()) {
        return true;
    }
    file.resize(length);
    const auto parent = detail::open_directory(fs::path(file).parent_path());
    const auto resolved = parent ? detail::final_directory(parent.get()) : std::nullopt;
    return !resolved || paths_match(*resolved, directory);
}

[[nodiscard]] bool rename_no_replace(const fs::path& from, const fs::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
}

[[nodiscard]] std::unexpected<InstallError> fail(InstallErrorKind kind, fs::path backup = {},
    fs::path displaced = {}, std::optional<PackageError> package = std::nullopt) {
    return std::unexpected(InstallError{kind, std::move(backup), std::move(displaced), package});
}

}

std::optional<fs::path> previous_installation_path(const fs::path& installation_directory) {
    const auto location = locate(installation_directory);
    return location ? std::optional{sibling(location->target, backup_suffix)} : std::nullopt;
}

std::expected<fs::path, InstallError> install_verified_update(VerifiedPackage& package,
    const fs::path& installation_directory) {
    const auto location = locate(installation_directory);
    if (!location || current_installation(location->target)) {
        return fail(InstallErrorKind::invalid_location);
    }
    const auto& target = location->target;
    const auto lock = lock_update(target);
    if (!lock) {
        return fail(InstallErrorKind::busy);
    }
    const auto backup = sibling(target, backup_suffix);
    if (!missing(backup)) {
        return fail(InstallErrorKind::busy, backup);
    }
    if (!dedicated_installation(target)) {
        return fail(InstallErrorKind::invalid_location);
    }
    auto stage = stage_update_package(package, target.parent_path());
    if (!stage) {
        return fail(InstallErrorKind::invalid_package, {}, {}, stage.error());
    }
    if (!rename_no_replace(target, backup)) {
        return fail(InstallErrorKind::install_failed);
    }
    if (dedicated_installation(backup) && rename_no_replace(stage->directory(), target)) {
        stage->directory_.clear();
        return backup;
    }
    if (rename_no_replace(backup, target)) {
        return fail(InstallErrorKind::install_failed);
    }
    return fail(InstallErrorKind::recovery_required, backup);
}

std::expected<fs::path, InstallError> restore_previous_installation(const fs::path& installation_directory,
    const fs::path& backup_directory) {
    const auto location = locate(installation_directory);
    const auto supplied_backup = locate(backup_directory, 255);
    if (!location || !supplied_backup || current_installation(location->target)) {
        return fail(InstallErrorKind::invalid_location);
    }
    const auto& target = location->target;
    const auto backup = sibling(target, backup_suffix);
    if (!paths_match(backup, supplied_backup->target)) {
        return fail(InstallErrorKind::invalid_location);
    }
    const auto lock = lock_update(target);
    if (!lock) {
        return fail(InstallErrorKind::busy, backup);
    }
    if (!dedicated_installation(backup)) {
        return fail(InstallErrorKind::invalid_location, backup);
    }
    if (missing(target)) {
        if (rename_no_replace(backup, target)) {
            return fs::path{};
        }
        return fail(InstallErrorKind::recovery_required, backup);
    }
    const auto id = detail::unique_id();
    if (!dedicated_installation(target) || !id) {
        return fail(InstallErrorKind::invalid_location, backup);
    }
    const auto displaced = sibling(target, std::wstring(displaced_suffix) + *id);
    if (!rename_no_replace(target, displaced)) {
        return fail(InstallErrorKind::install_failed, backup);
    }
    if (dedicated_installation(displaced) && rename_no_replace(backup, target)) {
        return displaced;
    }
    if (rename_no_replace(displaced, target)) {
        return fail(InstallErrorKind::install_failed, backup);
    }
    return fail(InstallErrorKind::recovery_required, backup, displaced);
}

std::expected<fs::path, InstallError> finalize_installation(const fs::path& installation_directory) {
    const auto location = locate(installation_directory);
    if (!location) {
        return fail(InstallErrorKind::invalid_location);
    }
    const auto& target = location->target;
    const auto backup = sibling(target, backup_suffix);
    const auto lock = lock_update(target);
    if (!lock) {
        return fail(InstallErrorKind::busy, backup);
    }
    if (!dedicated_installation(target)) {
        return fail(InstallErrorKind::invalid_location, backup);
    }
    if (missing(backup)) {
        return fs::path{};
    }
    if (!dedicated_installation(backup)) {
        return fail(InstallErrorKind::invalid_location, backup);
    }
    const auto id = detail::unique_id();
    if (!id) {
        return fail(InstallErrorKind::install_failed, backup);
    }
    const auto archived = sibling(target, std::wstring(archived_suffix) + *id);
    if (!rename_no_replace(backup, archived)) {
        return fail(InstallErrorKind::install_failed, backup);
    }
    return archived;
}

}
