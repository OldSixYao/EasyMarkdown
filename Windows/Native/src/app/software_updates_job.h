#pragma once

#include "app/software_updates.h"

#include <cstdint>
#include <thread>
#include <variant>

namespace easymarkdown::app::software_update_detail {

enum class UpdatePhase { idle, checking, available, downloading, ready, up_to_date, canceled, failed };
enum class UpdateFailure { network, signature, package, storage };
enum class CheckKind { explicit_request, daily };

struct DownloadProgress {
    std::uint64_t received{};
    std::uint64_t total{};
};

struct UpdateOffer {
    platform::updates::Version version;
    std::uint64_t package_bytes;
    std::wstring_view release_notes;
};

class UpdateJob {
public:
    UpdateJob(std::filesystem::path app_data, std::optional<platform::updates::P256PublicKey> key,
        platform::updates::UpdateTarget target, std::shared_ptr<platform::updates::UpdateTransport> transport = {});
    ~UpdateJob();
    UpdateJob(const UpdateJob&) = delete;
    UpdateJob& operator=(const UpdateJob&) = delete;

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] UpdatePhase phase() const noexcept { return phase_; }
    [[nodiscard]] UpdateFailure failure() const noexcept { return failure_; }
    [[nodiscard]] std::optional<std::chrono::sys_seconds> last_check() const noexcept { return last_check_; }
    [[nodiscard]] bool daily_check_due(std::chrono::sys_seconds now) const noexcept;
    // The notes view remains valid until the candidate changes.
    [[nodiscard]] std::optional<UpdateOffer> offer() const noexcept;
    [[nodiscard]] DownloadProgress progress() const noexcept;

    [[nodiscard]] bool begin_check(CheckKind kind, std::chrono::sys_seconds now);
    [[nodiscard]] bool begin_download();
    void poll() noexcept;
    void cancel() noexcept;
    [[nodiscard]] std::optional<ReadyUpdate> take_ready() noexcept;

private:
    struct Candidate {
        platform::updates::VerifiedUpdate release;
        std::string signed_feed;
        std::wstring release_notes;
    };
    using Result = std::variant<UpdatePhase, UpdateFailure, Candidate, ReadyUpdate>;
    struct Work;

    [[nodiscard]] Result check_worker(Work& work, CheckKind kind, std::chrono::sys_seconds now, std::stop_token stop) const;
    [[nodiscard]] Result download_worker(Work& work, Candidate candidate, std::stop_token stop) const;

    std::filesystem::path app_data_;
    const std::optional<platform::updates::P256PublicKey> key_;
    const platform::updates::UpdateTarget target_;
    const std::shared_ptr<platform::updates::UpdateTransport> transport_;
    std::optional<std::chrono::sys_seconds> last_check_;
    std::optional<Candidate> candidate_;
    std::optional<ReadyUpdate> ready_;
    std::unique_ptr<Work> work_;
    UpdatePhase phase_{UpdatePhase::idle};
    UpdateFailure failure_{UpdateFailure::network};
    bool canceled_{};
    std::jthread worker_;
};

} // namespace easymarkdown::app::software_update_detail
