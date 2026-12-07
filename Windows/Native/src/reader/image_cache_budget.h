#pragma once

#include <windows.h>

#include <cstddef>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>

namespace easymarkdown::reader {

inline constexpr UINT image_cache_available = WM_APP + 105;

struct ImageCacheLimits {
    std::size_t document_count{32};
    std::size_t process_count{64};
    std::size_t document_bytes{128 * 1024 * 1024};
    std::size_t process_bytes{256 * 1024 * 1024};
};

// Reservations travel with decoded results from the worker to the view and
// cover the displayed bitmap, animation patches, and any retained loop poster.
class ImageCacheBudget {
public:
    class SourceLease {
    public:
        ~SourceLease();
        SourceLease(SourceLease&& other) noexcept;
        SourceLease(const SourceLease&) = delete;
        SourceLease& operator=(const SourceLease&) = delete;

    private:
        friend class ImageCacheBudget;
        SourceLease(ImageCacheBudget& budget, HWND document) noexcept : budget_(&budget), document_(document) {}

        ImageCacheBudget* budget_;
        HWND document_;
    };

    class Lease {
    public:
        Lease() noexcept = default;
        ~Lease();
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        void shrink_to(std::size_t bytes) noexcept;

    private:
        friend class ImageCacheBudget;
        Lease(ImageCacheBudget& budget, HWND document, std::size_t bytes) noexcept;
        void release() noexcept;

        ImageCacheBudget* budget_{};
        HWND document_{};
        std::size_t bytes_{};
    };

    explicit ImageCacheBudget(ImageCacheLimits limits = {}) : limits_(limits) {}

    [[nodiscard]] std::optional<SourceLease> acquire_source(HWND document, std::stop_token stop);
    [[nodiscard]] std::optional<Lease> reserve(HWND document, std::size_t bytes);
    [[nodiscard]] bool can_reserve(HWND document, std::size_t bytes) const noexcept;
    void watch(HWND view, HWND document, std::size_t bytes);
    void unwatch(HWND view) noexcept;

private:
    struct Usage { std::size_t count{}, bytes{}; };
    struct Waiter { HWND document; std::size_t bytes; };

    [[nodiscard]] bool fits(HWND document, std::size_t bytes) const noexcept;
    void release_source(HWND document) noexcept;
    void release(HWND document, std::size_t bytes, bool remove_image) noexcept;

    const ImageCacheLimits limits_;
    mutable std::mutex mutex_;
    Usage process_;
    std::map<HWND, Usage> documents_;
    std::map<HWND, Waiter> waiters_;
    std::set<HWND> active_sources_;
    std::condition_variable_any source_changed_;
};

[[nodiscard]] ImageCacheBudget& process_image_cache();

} // namespace easymarkdown::reader
