#pragma once

#include "document/markdown.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <vector>

namespace easymarkdown::reader {

inline constexpr LONG automation_root_object = -25; // UiaRootObjectId
inline constexpr UINT automation_dispatch_message = WM_APP + 43;

struct AutomationRectangle {
    double left{}, top{}, width{}, height{};
};

struct ReaderAutomationCallbacks {
    std::function<const document::MarkdownDocument&()> model;
    std::function<document::TextRange()> selection;
    std::function<std::vector<document::TextRange>()> visible_ranges;
    std::function<document::TextPosition(POINT)> hit_test;
    std::function<std::vector<AutomationRectangle>(document::TextRange)> bounds;
    std::function<void(document::TextRange)> select;
    std::function<void(document::TextPosition, bool align_top)> scroll_to;
    std::function<std::optional<bool>(std::uint32_t)> disclosure_expanded;
    std::function<bool(std::uint32_t, document::TextPosition, bool)> expand_disclosure;
    std::function<std::uint32_t(POINT)> disclosure_at;
    std::function<std::uint32_t()> focused_disclosure;
    std::function<void(std::uint32_t, document::TextPosition)> focus_disclosure;
};

class ReaderAutomation {
public:
    ReaderAutomation(HWND window, ReaderAutomationCallbacks callbacks);
    ~ReaderAutomation();
    ReaderAutomation(const ReaderAutomation&) = delete;
    ReaderAutomation& operator=(const ReaderAutomation&) = delete;

    [[nodiscard]] LRESULT get_object(WPARAM wparam, LPARAM lparam) noexcept;
    void dispatch_pending() noexcept;
    void selection_changed() noexcept;
    void text_changed() noexcept;
    void focus_changed() noexcept;
    void disclosure_changed(std::uint32_t id, bool expanded) noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace easymarkdown::reader
