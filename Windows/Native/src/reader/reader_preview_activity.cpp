#include "reader/markdown_reader_impl.h"

namespace easymarkdown::reader {

bool MarkdownReader::Impl::preview_window_visible() const noexcept {
    return window && IsWindowVisible(window) && !IsIconic(GetAncestor(window, GA_ROOT));
}

void MarkdownReader::Impl::set_window_active(bool active) {
    if (window_active_ != active) {
        capture_retried_ = false;
        paint_retries_ = 0;
    }
    window_active_ = active;
    if (active) {
        cancel_preview_sleep();
        wake_preview();
    } else {
        schedule_preview_sleep(idle_delay_);
    }
}

void MarkdownReader::Impl::schedule_preview_sleep(std::chrono::milliseconds delay) noexcept {
    if (window_active_ || dormant_position_ || preview_sleep_due_ || !window) return;
    const auto due = std::chrono::steady_clock::now() + delay;
    if (SetTimer(window, preview_sleep_timer_, static_cast<UINT>(delay.count()), nullptr) != 0) preview_sleep_due_ = due;
}

void MarkdownReader::Impl::cancel_preview_sleep() noexcept {
    if (!preview_sleep_due_) return;
    preview_sleep_due_.reset();
    if (window) KillTimer(window, preview_sleep_timer_);
}

void MarkdownReader::Impl::sleep_preview() {
    if (!preview_sleep_due_) return;
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(*preview_sleep_due_ - std::chrono::steady_clock::now());
    if (remaining.count() > 0) {
        if (!SetTimer(window, preview_sleep_timer_, static_cast<UINT>(remaining.count()), nullptr)) cancel_preview_sleep();
        return;
    }
    cancel_preview_sleep();
    if (window_active_ || dormant_position_) return;
    if (preview_window_visible()) {
        if (!preview_snapshot_) preview_snapshot_ = capture_viewport();
        if (!preview_snapshot_) {
            if (!capture_retried_) {
                capture_retried_ = true;
                schedule_preview_sleep(std::chrono::milliseconds{200});
            }
            return;
        }
    } else {
        preview_snapshot_.reset();
    }
    snapshot_handoff_due_.reset();
    KillTimer(window, preview_redraw_timer_);
    dormant_position_ = position();
    layout_.discard_viewport();
    discard_target();
    InvalidateRect(window, nullptr, FALSE);
}

void MarkdownReader::Impl::wake_preview() {
    if (!dormant_position_) return;
    if (preview_snapshot_) snapshot_handoff_due_ = std::chrono::steady_clock::now() + std::chrono::seconds{1};
    capture_retried_ = false;
    restore_position(*dormant_position_, false);
}

void MarkdownReader::Impl::interact_with_preview() {
    wake_preview();
    if (preview_snapshot_) invalidate_snapshot();
}

void MarkdownReader::Impl::invalidate_snapshot() noexcept {
    preview_snapshot_.reset();
    snapshot_handoff_due_.reset();
    if (window) InvalidateRect(window, nullptr, FALSE);
}

} // namespace easymarkdown::reader
