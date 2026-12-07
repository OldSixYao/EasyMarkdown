#pragma once

#include "document/document_file.h"
#include "document/document_formatting.h"

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace easymarkdown::app {

struct FormattingTarget {
    std::uint64_t binding{};
    std::uint64_t revision{};
    std::uint64_t composition{};
    bool composing{};

    bool operator==(const FormattingTarget&) const = default;
};

[[nodiscard]] constexpr bool formatting_still_current(FormattingTarget requested,
                                                       std::optional<FormattingTarget> current) noexcept {
    return !requested.composing && current && *current == requested;
}

struct FormattingInput {
    std::string source;
    document::FormatKind kind;
    std::optional<document::LineEnding> line_ending;
};

struct FormattedText {
    std::string before;
    std::string after;
    std::string before_compact;
    std::string after_compact;
};

using FormattingResult = std::expected<FormattedText, document::FormatError>;

struct FormattingJob {
    FormattingJob(std::future<FormattingResult> result, std::stop_source cancellation) noexcept;
    ~FormattingJob();
    FormattingJob(FormattingJob&&) noexcept = default;
    FormattingJob& operator=(FormattingJob&&) = delete;

    std::future<FormattingResult> result;

private:
    std::stop_source cancellation_;
};

class FormattingService {
public:
    using Formatter = std::function<FormattingResult(FormattingInput)>;

    FormattingService();
    explicit FormattingService(Formatter formatter);
    [[nodiscard]] std::optional<FormattingJob> submit(FormattingInput input);

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace easymarkdown::app
