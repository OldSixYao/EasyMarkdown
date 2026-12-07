#pragma once

#include "document/markdown_editing.h"

#include <windows.h>
#include <commctrl.h>

#include <optional>

namespace easymarkdown::app {

inline constexpr UINT editing_toolbar_id = 212;
inline constexpr UINT format_document_id = 1121;

struct MarkdownAction {
    document::MarkdownCommand command;
    int heading_level{1};
};

[[nodiscard]] std::optional<MarkdownAction> markdown_action(UINT command) noexcept;
[[nodiscard]] HWND create_editing_toolbar(HWND parent, HINSTANCE instance) noexcept;
void set_editing_toolbar_appearance(HWND toolbar) noexcept;
void show_editing_toolbar(HWND toolbar, bool markdown, bool can_format) noexcept;
[[nodiscard]] int layout_editing_toolbar(HWND toolbar, RECT client, int top, UINT dpi) noexcept;
[[nodiscard]] std::optional<LRESULT> handle_editing_toolbar_draw(const NMHDR& notification) noexcept;
[[nodiscard]] bool handle_editing_toolbar_menu(HWND parent, const NMHDR& notification) noexcept;

} // namespace easymarkdown::app
