#pragma once

#include "platform/update_feed.h"

#include <utility>

namespace easymarkdown::platform::updates {

enum class PackageError { invalid_zip, unsafe_entry, missing_entry, wrong_executable, checksum_mismatch, filesystem };
enum class InstallErrorKind { invalid_location, busy, invalid_package, install_failed, recovery_required };

struct InstallError {
    InstallErrorKind kind;
    std::filesystem::path backup;
    std::filesystem::path displaced;
    std::optional<PackageError> package_error;
};

class StagedUpdate {
public:
    ~StagedUpdate();
    StagedUpdate(StagedUpdate&& other) noexcept;
    StagedUpdate& operator=(StagedUpdate&&) = delete;
    StagedUpdate(const StagedUpdate&) = delete;
    StagedUpdate& operator=(const StagedUpdate&) = delete;

    [[nodiscard]] const std::filesystem::path& directory() const noexcept { return directory_; }

private:
    explicit StagedUpdate(std::filesystem::path directory) : directory_(std::move(directory)) {}

    std::filesystem::path directory_;

    friend std::expected<StagedUpdate, PackageError> stage_update_package(VerifiedPackage& package,
        const std::filesystem::path& same_volume_parent);
    friend std::expected<std::filesystem::path, InstallError> install_verified_update(VerifiedPackage& package,
        const std::filesystem::path& installation_directory);
};

// Stage the complete release in a fresh, disposable sibling directory. The app passes
// its own trusted parent. ZIP members have flat release filenames and use stored or DEFLATE data.
[[nodiscard]] std::expected<StagedUpdate, PackageError> stage_update_package(VerifiedPackage& package,
    const std::filesystem::path& same_volume_parent);

// These operations are for a dedicated, stopped application installation. Both use
// sibling renames, retain backups on disk, and refuse to overwrite an occupied path.
[[nodiscard]] std::optional<std::filesystem::path> previous_installation_path(
    const std::filesystem::path& installation_directory);

[[nodiscard]] std::expected<std::filesystem::path, InstallError> install_verified_update(VerifiedPackage& package,
    const std::filesystem::path& installation_directory);

[[nodiscard]] std::expected<std::filesystem::path, InstallError> restore_previous_installation(
    const std::filesystem::path& installation_directory, const std::filesystem::path& backup_directory);

// After the restarted application confirms readiness, archive the recovery directory
// so the next update can proceed. The previous files remain available at the result path.
[[nodiscard]] std::expected<std::filesystem::path, InstallError> finalize_installation(
    const std::filesystem::path& installation_directory);

}
