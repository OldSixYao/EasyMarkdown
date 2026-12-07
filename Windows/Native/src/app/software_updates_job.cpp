#include "app/software_updates_job.h"
#include "platform/draft_store_io.h"

#include <array>
#include <atomic>
#include <charconv>
#include <utility>

namespace easymarkdown::app::software_update_detail {
namespace {

namespace updates = platform::updates;
namespace storage = platform::workspace_storage;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using std::chrono::sys_seconds;

constexpr wchar_t check_time_file[] = L"last-update-check.txt";
constexpr std::string_view time_header = "EasyMarkdownUpdateTime1\n";
constexpr std::chrono::seconds::rep largest_unix_time = 253402300799;

std::optional<sys_seconds> read_check_time(const fs::path& directory) {
    if (!directory.is_absolute()) {
        return std::nullopt;
    }
    const auto text = storage::read_file(directory / check_time_file, 64);
    if (!text || !*text || !(**text).starts_with(time_header)) {
        return std::nullopt;
    }
    const auto value = std::string_view(**text).substr(time_header.size());
    std::chrono::seconds::rep seconds{};
    const auto end = value.data() + value.size();
    const auto [next, error] = std::from_chars(value.data(), end, seconds);
    if (error != std::errc{} || next != end || seconds <= 0 || seconds > largest_unix_time) {
        return std::nullopt;
    }
    return sys_seconds{std::chrono::seconds(seconds)};
}

bool eligible(std::optional<sys_seconds> previous, sys_seconds now) noexcept {
    if (!previous) {
        return true;
    }
    // Tolerate a substantial clock adjustment without repeatedly checking after small changes.
    return now - *previous >= 24h || *previous - now >= 24h;
}

bool save_check_time(const fs::path& directory, sys_seconds now) {
    const auto encoded = std::to_string(now.time_since_epoch().count());
    const std::array<std::string_view, 2> parts{time_header, encoded};
    return storage::write_atomic(directory / check_time_file, L"last-update-check.tmp", parts).has_value();
}

UpdateFailure package_transport_failure(updates::TransportError error) noexcept {
    switch (error.kind) {
    case updates::TransportErrorKind::filesystem: return UpdateFailure::storage;
    case updates::TransportErrorKind::too_large:
    case updates::TransportErrorKind::length_mismatch:
    case updates::TransportErrorKind::invalid_response: return UpdateFailure::package;
    default: return UpdateFailure::network;
    }
}

} // namespace

struct UpdateJob::Work {
    explicit Work(std::uint64_t total_bytes = 0) : total(total_bytes) {}

    std::optional<Result> result;
    std::optional<sys_seconds> last_check;
    std::atomic<std::uint64_t> received{};
    const std::uint64_t total;
    std::atomic<bool> complete{};
};

UpdateJob::UpdateJob(fs::path app_data, std::optional<updates::P256PublicKey> key, updates::UpdateTarget target,
    std::shared_ptr<updates::UpdateTransport> transport)
    : app_data_(std::move(app_data)), key_(key), target_(target), transport_(std::move(transport)),
      last_check_(key_ ? read_check_time(app_data_) : std::nullopt) {}

UpdateJob::~UpdateJob() {
    cancel();
    // The worker member is joined before the state accessed by its task is destroyed.
}

bool UpdateJob::configured() const noexcept {
    return key_.has_value() && app_data_.is_absolute();
}

bool UpdateJob::running() const noexcept {
    return work_ != nullptr;
}

bool UpdateJob::daily_check_due(sys_seconds now) const noexcept {
    return configured() && eligible(last_check_, now);
}

std::optional<UpdateOffer> UpdateJob::offer() const noexcept {
    if (!candidate_) {
        return std::nullopt;
    }
    return UpdateOffer{candidate_->release.version(), candidate_->release.package_bytes(), candidate_->release_notes};
}

DownloadProgress UpdateJob::progress() const noexcept {
    return work_ ? DownloadProgress{work_->received.load(std::memory_order_relaxed), work_->total} : DownloadProgress{};
}

bool UpdateJob::begin_check(CheckKind kind, sys_seconds now) {
    if (!configured() || running() || (kind == CheckKind::daily && !daily_check_due(now))) {
        return false;
    }
    candidate_.reset();
    ready_.reset();
    canceled_ = false;
    try {
        work_ = std::make_unique<Work>();
        worker_ = std::jthread([this, &work = *work_, kind, now](std::stop_token stop) {
            try {
                work.result.emplace(check_worker(work, kind, now, stop));
            } catch (...) {
                work.result.emplace(UpdateFailure::network);
            }
            work.complete.store(true, std::memory_order_release);
        });
        phase_ = UpdatePhase::checking;
        return true;
    } catch (...) {
        work_.reset();
        phase_ = UpdatePhase::failed;
        failure_ = UpdateFailure::storage;
        return false;
    }
}

bool UpdateJob::begin_download() {
    if (running() || phase_ != UpdatePhase::available || !candidate_) {
        return false;
    }
    canceled_ = false;
    try {
        work_ = std::make_unique<Work>(candidate_->release.package_bytes());
        worker_ = std::jthread([this, &work = *work_, candidate = std::move(*candidate_)](std::stop_token stop) mutable {
            try {
                work.result.emplace(download_worker(work, std::move(candidate), stop));
            } catch (...) {
                work.result.emplace(UpdateFailure::storage);
            }
            work.complete.store(true, std::memory_order_release);
        });
        candidate_.reset();
        phase_ = UpdatePhase::downloading;
        return true;
    } catch (...) {
        candidate_.reset();
        work_.reset();
        phase_ = UpdatePhase::failed;
        failure_ = UpdateFailure::storage;
        return false;
    }
}

void UpdateJob::poll() noexcept {
    if (!work_ || !work_->complete.load(std::memory_order_acquire)) {
        return;
    }
    worker_.join();
    const auto completed = std::move(work_);
    if (completed->last_check) {
        last_check_ = completed->last_check;
    }
    if (canceled_) {
        phase_ = UpdatePhase::canceled;
        return;
    }
    auto& result = *completed->result;
    if (const auto state = std::get_if<UpdatePhase>(&result)) {
        phase_ = *state;
    } else if (const auto error = std::get_if<UpdateFailure>(&result)) {
        phase_ = UpdatePhase::failed;
        failure_ = *error;
    } else if (auto candidate = std::get_if<Candidate>(&result)) {
        candidate_.emplace(std::move(*candidate));
        phase_ = UpdatePhase::available;
    } else if (auto ready = std::get_if<ReadyUpdate>(&result)) {
        ready_.emplace(std::move(*ready));
        phase_ = UpdatePhase::ready;
    }
}

void UpdateJob::cancel() noexcept {
    if (running() || candidate_ || ready_) {
        canceled_ = true;
        phase_ = UpdatePhase::canceled;
        candidate_.reset();
        ready_.reset();
        worker_.request_stop();
    }
}

std::optional<ReadyUpdate> UpdateJob::take_ready() noexcept {
    if (!ready_) {
        return std::nullopt;
    }
    auto value = std::move(ready_);
    ready_.reset();
    phase_ = UpdatePhase::idle;
    return value;
}

UpdateJob::Result UpdateJob::check_worker(Work& work, CheckKind kind, sys_seconds now, std::stop_token stop) const {
    if (stop.stop_requested()) {
        return UpdatePhase::canceled;
    }
    {
        const auto lock = storage::lock(app_data_, L"last-update-check.lock");
        if (lock) {
            if (kind == CheckKind::daily) {
                work.last_check = read_check_time(app_data_);
                if (!eligible(work.last_check, now)) {
                    return UpdatePhase::idle;
                }
            }
            if (stop.stop_requested()) {
                return UpdatePhase::canceled;
            }
            if (!save_check_time(app_data_, now) && kind == CheckKind::daily) {
                return UpdateFailure::storage;
            }
        } else if (kind == CheckKind::daily) {
            return UpdateFailure::storage;
        }
    }
    if (stop.stop_requested()) {
        return UpdatePhase::canceled;
    }
    work.last_check = now;
    auto downloaded = transport_ ? updates::fetch_update_feed(*transport_, stop) : updates::fetch_update_feed(stop);
    if (!downloaded) {
        return downloaded.error().kind == updates::TransportErrorKind::canceled
            ? Result(UpdatePhase::canceled) : Result(UpdateFailure::network);
    }
    auto release = updates::check_update(downloaded->final_url, downloaded->envelope, *key_, target_);
    if (!release) {
        return UpdateFailure::signature;
    }
    if (!*release) {
        return UpdatePhase::up_to_date;
    }
    Candidate candidate{std::move(**release), std::move(downloaded->envelope), {}};
    const auto notes = transport_ ? updates::fetch_release_notes(*transport_, candidate.release, stop)
        : updates::fetch_release_notes(candidate.release, stop);
    if (stop.stop_requested() || (!notes && notes.error().kind == updates::TransportErrorKind::canceled)) {
        return UpdatePhase::canceled;
    }
    if (notes) {
        if (auto text = updates::verify_release_notes(candidate.release, *notes, *key_); text) {
            candidate.release_notes = std::move(*text);
        }
    }
    return candidate;
}

UpdateJob::Result UpdateJob::download_worker(Work& work, Candidate candidate, std::stop_token stop) const {
    if (stop.stop_requested()) {
        return UpdatePhase::canceled;
    }
    const auto directory = app_data_ / update_staging_folder;
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) {
        return UpdateFailure::storage;
    }
    const auto progress = [&work](std::uint64_t received, std::uint64_t) {
        work.received.store(received, std::memory_order_relaxed);
    };
    auto package = transport_ ? updates::download_update_package(*transport_, candidate.release, directory, stop, progress)
        : updates::download_update_package(candidate.release, directory, stop, progress);
    if (stop.stop_requested() || (!package && package.error().kind == updates::TransportErrorKind::canceled)) {
        return UpdatePhase::canceled;
    }
    if (!package) {
        return package_transport_failure(package.error());
    }
    if (!updates::verify_package(candidate.release, package->path())) {
        return UpdateFailure::package;
    }
    return ReadyUpdate{std::move(candidate.release), std::move(candidate.signed_feed), std::move(*package)};
}

} // namespace easymarkdown::app::software_update_detail
