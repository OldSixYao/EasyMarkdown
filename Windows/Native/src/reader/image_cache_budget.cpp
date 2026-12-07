#include "reader/image_cache_budget.h"

#include <utility>

namespace easymarkdown::reader {

ImageCacheBudget::SourceLease::~SourceLease() {
    if (budget_) budget_->release_source(document_);
}

ImageCacheBudget::SourceLease::SourceLease(SourceLease&& other) noexcept
    : budget_(std::exchange(other.budget_, nullptr)), document_(other.document_) {}

std::optional<ImageCacheBudget::SourceLease> ImageCacheBudget::acquire_source(HWND document, std::stop_token stop) {
    std::unique_lock guard(mutex_);
    source_changed_.wait(guard, stop, [&] { return !active_sources_.contains(document); });
    if (stop.stop_requested()) return std::nullopt;
    active_sources_.insert(document);
    return SourceLease(*this, document);
}

void ImageCacheBudget::release_source(HWND document) noexcept {
    {
        const std::scoped_lock guard(mutex_);
        active_sources_.erase(document);
    }
    source_changed_.notify_all();
}

ImageCacheBudget::Lease::Lease(ImageCacheBudget& budget, HWND document, std::size_t bytes) noexcept
    : budget_(&budget), document_(document), bytes_(bytes) {}

ImageCacheBudget::Lease::~Lease() { release(); }

ImageCacheBudget::Lease::Lease(Lease&& other) noexcept
    : budget_(std::exchange(other.budget_, nullptr)), document_(other.document_), bytes_(other.bytes_) {}

ImageCacheBudget::Lease& ImageCacheBudget::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        release();
        budget_ = std::exchange(other.budget_, nullptr);
        document_ = other.document_;
        bytes_ = other.bytes_;
    }
    return *this;
}

void ImageCacheBudget::Lease::release() noexcept {
    if (auto* budget = std::exchange(budget_, nullptr)) budget->release(document_, bytes_, true);
}

void ImageCacheBudget::Lease::shrink_to(std::size_t bytes) noexcept {
    if (budget_ && bytes < bytes_) budget_->release(document_, std::exchange(bytes_, bytes) - bytes, false);
}

bool ImageCacheBudget::fits(HWND document, std::size_t bytes) const noexcept {
    const auto item = documents_.find(document);
    const auto used = item == documents_.end() ? Usage{} : item->second;
    return bytes != 0 && used.count < limits_.document_count && process_.count < limits_.process_count &&
        bytes <= limits_.document_bytes - used.bytes && bytes <= limits_.process_bytes - process_.bytes;
}

std::optional<ImageCacheBudget::Lease> ImageCacheBudget::reserve(HWND document, std::size_t bytes) {
    const std::scoped_lock guard(mutex_);
    if (!fits(document, bytes)) return std::nullopt;
    auto& usage = documents_[document];
    ++usage.count;
    usage.bytes += bytes;
    ++process_.count;
    process_.bytes += bytes;
    return Lease(*this, document, bytes);
}

bool ImageCacheBudget::can_reserve(HWND document, std::size_t bytes) const noexcept {
    const std::scoped_lock guard(mutex_);
    return fits(document, bytes);
}

void ImageCacheBudget::watch(HWND view, HWND document, std::size_t bytes) {
    const std::scoped_lock guard(mutex_);
    if (bytes == 0 || bytes > limits_.document_bytes || bytes > limits_.process_bytes ||
        limits_.document_count == 0 || limits_.process_count == 0 ||
        (fits(document, bytes) && PostMessageW(view, image_cache_available, 0, 0))) {
        waiters_.erase(view);
        return;
    }
    waiters_.insert_or_assign(view, Waiter{document, bytes});
}

void ImageCacheBudget::unwatch(HWND view) noexcept {
    const std::scoped_lock guard(mutex_);
    waiters_.erase(view);
}

void ImageCacheBudget::release(HWND document, std::size_t bytes, bool remove_image) noexcept {
    const std::scoped_lock guard(mutex_);
    const auto found = documents_.find(document);
    auto& usage = found->second;
    usage.bytes -= bytes;
    process_.bytes -= bytes;
    if (remove_image) {
        --process_.count;
        if (--usage.count == 0) documents_.erase(found);
    }
    // Registration and release share the lock, so a view cannot miss space
    // freed between a rejected decode and delivery of that rejection.
    std::erase_if(waiters_, [this](const auto& item) {
        const auto [view, waiter] = item;
        return fits(waiter.document, waiter.bytes) && PostMessageW(view, image_cache_available, 0, 0);
    });
}

ImageCacheBudget& process_image_cache() {
    static ImageCacheBudget budget;
    return budget;
}

} // namespace easymarkdown::reader
