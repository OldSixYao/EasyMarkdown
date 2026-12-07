#include "app/main_window.h"
#include "app/application.h"
#include "app/editing_toolbar.h"
#include "editor/workspace_edit.h"
#include "platform/dialogs.h"
#include "platform/localization.h"

#include <chrono>
#include <utility>

namespace easymarkdown::app {
namespace {

constexpr UINT poll_interval_ms = 30;

FormattingService& formatting_service() {
    static FormattingService service;
    return service;
}

} // namespace

std::optional<FormattingTarget> MainWindow::formatting_target() const noexcept {
    if (!session_ || !editor_ || !is_editable(session_->mode) || editor_->read_only()) {
        return std::nullopt;
    }
    return FormattingTarget{reload_binding_, edit_revision_, editor_->composition_generation(), editor_->composing()};
}

void MainWindow::start_formatting(document::FormatKind kind) {
    const auto target = formatting_target();
    if (!target || target->composing || pending_formatting_ || pending_reload_) {
        return;
    }
    constexpr auto maximum_editor_bytes = static_cast<std::intptr_t>(document::maximum_file_bytes * 2);
    if (editor_->length() > maximum_editor_bytes) {
        platform::show_error(window_, platform::tr(L"格式化失败"), platform::tr(L"文件过大，无法格式化。"));
        return;
    }
    auto work = formatting_service().submit({editor_->text(), kind, session_->format.line_ending});
    if (!work || !SetTimer(window_, formatting_timer, poll_interval_ms, nullptr)) {
        work.reset();
        platform::show_error(window_, platform::tr(L"格式化失败"), platform::tr(L"应用无法完成本次操作。"));
        return;
    }
    pending_formatting_.emplace(PendingFormatting{*target, std::move(*work)});
    if (editing_toolbar_) {
        SendMessageW(editing_toolbar_, TB_ENABLEBUTTON, format_document_id, MAKELPARAM(FALSE, 0));
    }
}

void MainWindow::finish_formatting() {
    if (!pending_formatting_) {
        return;
    }
    if (!formatting_still_current(pending_formatting_->target, formatting_target())) {
        cancel_formatting();
        return;
    }
    auto& completion = pending_formatting_->work.result;
    if (operation_in_progress_ || application_.choosing_exit() || !IsWindowEnabled(window_) ||
        completion.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    auto result = std::move(completion);
    cancel_formatting();
    auto formatted = result.get();
    if (!formatted) {
        platform::show_error(window_, platform::tr(L"格式化失败"), formatted.error().message.c_str());
        return;
    }
    const auto applied = editor::apply_formatted_text(editor_->handle(), formatted->before, formatted->after,
        formatted->before_compact, formatted->after_compact);
    if (!applied) {
        platform::show_error(window_, platform::tr(L"格式化失败"), applied.error().message.c_str());
    }
}

void MainWindow::cancel_formatting() noexcept {
    if (!pending_formatting_) {
        return;
    }
    KillTimer(window_, formatting_timer);
    pending_formatting_.reset();
    if (editing_toolbar_) {
        SendMessageW(editing_toolbar_, TB_ENABLEBUTTON, format_document_id, MAKELPARAM(TRUE, 0));
    }
}

} // namespace easymarkdown::app
