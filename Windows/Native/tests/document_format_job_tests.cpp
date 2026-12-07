#include "app/document_format_job.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace app = easymarkdown::app;
namespace doc = easymarkdown::document;
using namespace std::chrono_literals;

void require(bool predicate, const std::source_location& where = std::source_location::current()) {
    if (!predicate) {
        throw std::runtime_error(std::string(where.file_name()) + ':' + std::to_string(where.line()));
    }
}

struct Gate {
    void mark_started(const std::string& source) {
        std::unique_lock lock(mutex);
        prior.push_back(source);
        if (source == "first") {
            first_started.set_value();
            changed.wait_for(lock, 6s, [this] { return release_first; });
        }
    }

    void release() {
        std::scoped_lock lock(mutex);
        release_first = true;
        changed.notify_all();
    }

    std::vector<std::string> started() {
        std::scoped_lock lock(mutex);
        return prior;
    }

    std::promise<void> first_started;
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> prior;
    bool release_first{};
};

constexpr app::FormattingTarget base_target{.binding = 1, .revision = 2, .composition = 3};

void changed_target_rejects_completed_output() {
    app::FormattingService service;
    auto job = service.submit({"[1,2]", doc::FormatKind::json, std::nullopt});
    require(job.has_value());
    require(job->result.wait_for(2s) == std::future_status::ready);
    const auto formatted = job->result.get();
    require(formatted.has_value() && formatted->before != formatted->after);
    require(app::formatting_still_current(base_target, base_target));
    require(!app::formatting_still_current(base_target, std::nullopt));
    require(!app::formatting_still_current(base_target, app::FormattingTarget{2, 2, 3}));
    require(!app::formatting_still_current(base_target, app::FormattingTarget{1, 3, 3}));
    require(!app::formatting_still_current(base_target, app::FormattingTarget{1, 2, 4}));
    require(!app::formatting_still_current(base_target, app::FormattingTarget{1, 2, 3, true}));
}

void queued_work_runs_in_order_and_can_be_canceled() {
    const auto gate = std::make_shared<Gate>();
    auto started = gate->first_started.get_future();
    app::FormattingService service([gate](app::FormattingInput input) -> app::FormattingResult {
        gate->mark_started(input.source);
        return app::FormattedText{std::move(input.source), "formatted", {}, {}};
    });
    auto first = service.submit({"first", doc::FormatKind::json, std::nullopt});
    require(first.has_value());
    require(started.wait_for(2s) == std::future_status::ready);
    auto skipped = service.submit({"skipped", doc::FormatKind::json, std::nullopt});
    require(skipped.has_value());
    skipped.reset();
    auto last = service.submit({"last", doc::FormatKind::json, std::nullopt});
    require(last.has_value());
    require(gate->started() == std::vector<std::string>{"first"});
    gate->release();
    require(first->result.wait_for(2s) == std::future_status::ready);
    require(last->result.wait_for(2s) == std::future_status::ready);
    require(first->result.get()->before == "first");
    require(last->result.get()->before == "last");
    require(gate->started() == std::vector<std::string>{"first", "last"});
}

void parser_snapshots_and_normalizes_after_background_processing() {
    auto source = std::string(R"({"word":"中文 📝","values":[1,2]})");
    app::FormattingService service;
    auto job = service.submit({source, doc::FormatKind::json, doc::LineEnding::crlf});
    require(job.has_value());
    source = "changed after submitting the value snapshot";
    require(job->result.wait_for(2s) == std::future_status::ready);
    const auto formatted = job->result.get();
    require(formatted.has_value());
    require(formatted->before.contains("中文 📝"));
    require(formatted->after.contains("\r\n  \"word\""));
    require(std::ranges::count(formatted->after, '\r') == std::ranges::count(formatted->after, '\n'));
    require(formatted->before_compact.empty() && formatted->after_compact.empty());
    auto rewritten = service.submit({R"({"url":"https:\/\/example.invalid"})", doc::FormatKind::json, std::nullopt});
    require(rewritten.has_value());
    require(rewritten->result.wait_for(2s) == std::future_status::ready);
    const auto mapped = rewritten->result.get();
    require(mapped.has_value());
    require(mapped->before_compact.contains(R"(https:\/\/)"));
    require(mapped->after_compact.contains("https://"));
    auto fault = service.submit({"{invalid", doc::FormatKind::json, std::nullopt});
    require(fault.has_value());
    require(fault->result.wait_for(2s) == std::future_status::ready);
    require(!fault->result.get().has_value());
}

} // namespace

int main() {
    try {
        changed_target_rejects_completed_output();
        queued_work_runs_in_order_and_can_be_canceled();
        parser_snapshots_and_normalizes_after_background_processing();
        std::cout << "PASS formatting revision, serialized background work and exact-EOL snapshot\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
