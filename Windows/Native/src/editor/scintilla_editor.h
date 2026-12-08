#pragma once

#include "document/code_highlight.h"
#include "document/document_file.h"
#include "platform/document_fonts.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace easymarkdown::editor {

struct ViewPosition {
    std::intptr_t anchor{};
    std::intptr_t caret{};
    std::intptr_t first_line{};
    std::intptr_t horizontal_offset{};
};

struct TextMatch {
    std::intptr_t start, end;
};

enum class EditorEvent { none, save_point, content_changed, trim_undo, edit_requested, scrolled, selection_changed };

inline constexpr UINT composition_ended = WM_APP + 49;

[[nodiscard]] bool register_control(HINSTANCE instance) noexcept;
void release_control() noexcept;

class ScintillaEditor {
public:
    ScintillaEditor(HWND parent, HINSTANCE instance, UINT_PTR id, std::string_view text,
        std::optional<document::LineEnding> line_ending, UINT read_only_edit_request = 0) noexcept;
    ~ScintillaEditor();
    ScintillaEditor(const ScintillaEditor&) = delete;
    ScintillaEditor& operator=(const ScintillaEditor&) = delete;

    [[nodiscard]] HWND handle() const noexcept { return handle_; }
    [[nodiscard]] std::string text(std::size_t maximum_bytes = std::numeric_limits<std::size_t>::max()) const;
    [[nodiscard]] bool read_only() const noexcept;
    [[nodiscard]] bool composing() const noexcept { return active_composition_ || ignored_composition_; }
    [[nodiscard]] std::uint64_t composition_generation() const noexcept { return composition_generation_; }
    void request_composition_completion() noexcept;
    [[nodiscard]] bool modified() const noexcept;
    [[nodiscard]] std::intptr_t length() const noexcept;
    [[nodiscard]] ViewPosition position() const noexcept;
    [[nodiscard]] std::intptr_t first_visible_offset() const noexcept;
    [[nodiscard]] std::intptr_t visible_line_at(std::intptr_t offset) const noexcept;
    [[nodiscard]] std::optional<TextMatch> find(const std::string& query, std::intptr_t from,
        std::intptr_t to) const noexcept;
    void restore_position(ViewPosition position) noexcept;
    void reveal_match(TextMatch match) noexcept;
    void scroll_to_offset(std::intptr_t offset) noexcept;
    void set_read_only(bool read_only) noexcept;
    void mark_saved() noexcept;
    void mark_unsaved() noexcept;
    void disable_undo() noexcept;
    [[nodiscard]] bool mirror_change(const NMHDR& notice) noexcept;
    void set_source_language(document::CodeLanguage language) noexcept;
    void set_appearance(float font_size, bool show_line_numbers, bool dark, const std::wstring& font_family = {}) noexcept;
    void set_line_numbers(bool shown) noexcept;
    void apply_system_colors() noexcept;
    void update_margin() noexcept;
    [[nodiscard]] EditorEvent on_notification(const NMHDR& notice) noexcept;
    void trim_undo() noexcept;

private:
    static LRESULT CALLBACK composition_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR subclass, DWORD_PTR data) noexcept;
    LRESULT send(UINT message, WPARAM wparam = 0, LPARAM lparam = 0) const noexcept;
    [[nodiscard]] std::intptr_t character_boundary(std::intptr_t position) const noexcept;
    void configure(std::optional<document::LineEnding> line_ending) noexcept;
    void refresh_highlighting() noexcept;
    void refresh_wrapping() noexcept;

    HWND handle_{};
    UINT read_only_edit_request_{};
    std::size_t undo_bytes_{};
    bool undo_trim_posted_{};
    std::uint64_t composition_generation_{};
    bool active_composition_{};
    bool ignored_composition_{};
    document::CodeLanguage language_{document::CodeLanguage::plain};
    document::CodeLanguage loaded_language_{document::CodeLanguage::plain};
    float font_size_{12.0F};
    std::array<char, 3 * platform::maximum_document_font_family + 1> font_family_{};
    bool show_line_numbers_{true};
    bool dark_{};
};

} // namespace easymarkdown::editor
