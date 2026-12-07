#include "app/document_format_job.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <iterator>
#include <mutex>
#include <string_view>
#include <utility>

namespace easymarkdown::app {
namespace {

std::string with_line_ending(std::string text, document::LineEnding ending) {
    const std::string_view newline = ending == document::LineEnding::crlf ? "\r\n" :
        ending == document::LineEnding::cr ? "\r" : "\n";
    std::string result;
    result.reserve(text.size());
    std::size_t start = 0;
    for (auto next = text.find_first_of("\r\n"); next != text.npos; next = text.find_first_of("\r\n", start)) {
        result.append(text, start, next - start);
        result.append(newline);
        start = next + (std::string_view(text).substr(next, 2) == "\r\n" ? 2 : 1);
    }
    result.append(text, start);
    return result;
}

std::string compact_for_mapping(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    std::ranges::copy_if(text, std::back_inserter(result), [](char character) {
        return !std::string_view(" \t\r\n").contains(character);
    });
    return result;
}

bool same_mapping_bytes(std::string_view before, std::string_view after) noexcept {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto discard_whitespace = [whitespace](std::string_view& text) {
        text.remove_prefix(std::min(text.size(), text.find_first_not_of(whitespace)));
    };
    while (true) {
        discard_whitespace(before);
        discard_whitespace(after);
        if (before.empty() || after.empty()) {
            return before.empty() && after.empty();
        }
        const auto run = std::min({before.size(), after.size(), before.find_first_of(whitespace),
            after.find_first_of(whitespace)});
        if (std::memcmp(before.data(), after.data(), run) != 0) {
            return false;
        }
        before.remove_prefix(run);
        after.remove_prefix(run);
    }
}

FormattingResult format_text(FormattingInput input) {
    auto result = document::format_document(input.source, input.kind);
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    auto formatted = input.line_ending ? with_line_ending(std::move(*result), *input.line_ending) : std::move(*result);
    if (formatted == input.source || same_mapping_bytes(input.source, formatted)) {
        return FormattedText{std::move(input.source), std::move(formatted), {}, {}};
    }
    auto before_compact = compact_for_mapping(input.source);
    auto after_compact = compact_for_mapping(formatted);
    return FormattedText{std::move(input.source), std::move(formatted), std::move(before_compact), std::move(after_compact)};
}

} // namespace

FormattingJob::FormattingJob(std::future<FormattingResult> completion, std::stop_source cancellation) noexcept
    : result(std::move(completion)), cancellation_(std::move(cancellation)) {}

FormattingJob::~FormattingJob() {
    cancellation_.request_stop();
}

struct FormattingService::State {
    using Task = std::packaged_task<FormattingResult()>;

    struct Entry {
        Task task;
        std::stop_token cancellation;
    };

    explicit State(Formatter run) : formatter(std::move(run)) {}

    static void CALLBACK process_callback(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        const std::unique_ptr<std::shared_ptr<State>> instance(static_cast<std::shared_ptr<State>*>(context));
        (*instance)->run();
    }

    void run() noexcept {
        while (auto entry = take_next()) {
            if (!entry->cancellation.stop_requested()) {
                entry->task();
            }
        }
    }

    [[nodiscard]] std::optional<Entry> take_next() noexcept {
        std::scoped_lock lock(mutex);
        if (queue.empty()) {
            active = false;
            return std::nullopt;
        }
        std::optional<Entry> next(std::move(queue.front()));
        queue.pop_front();
        return next;
    }

    std::mutex mutex;
    std::deque<Entry> queue;
    const Formatter formatter;
    bool active{};
};

FormattingService::FormattingService() : FormattingService(format_text) {}

FormattingService::FormattingService(Formatter formatter) : state_(std::make_shared<State>(std::move(formatter))) {}

std::optional<FormattingJob> FormattingService::submit(FormattingInput input) {
    std::stop_source cancellation;
    const auto token = cancellation.get_token();
    State::Task task([formatter = &state_->formatter, input = std::move(input)]() mutable {
        return (*formatter)(std::move(input));
    });
    auto result = task.get_future();
    std::scoped_lock lock(state_->mutex);
    while (!state_->queue.empty() && state_->queue.front().cancellation.stop_requested()) {
        state_->queue.pop_front();
    }
    if (!state_->active) {
        // The thread pool owns a reference until all queued tasks have drained.
        auto owner = std::make_unique<std::shared_ptr<State>>(state_);
        if (!TrySubmitThreadpoolCallback(State::process_callback, owner.get(), nullptr)) {
            return std::nullopt;
        }
        // The worker starts by acquiring this same mutex, so it cannot drain
        // the queue or destroy the shared reference before ownership transfers.
        static_cast<void>(owner.release());
        state_->active = true;
    }
    state_->queue.push_back({std::move(task), token});
    return FormattingJob(std::move(result), std::move(cancellation));
}

} // namespace easymarkdown::app
