#pragma once

#include "document/markdown.h"
#include "reader/document_link.h"

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <vector>

namespace easymarkdown::reader {

class ImageCacheBudget;
[[nodiscard]] ImageCacheBudget& process_image_cache();

inline constexpr UINT active_block_changed = WM_APP + 40;
inline constexpr UINT edit_requested = WM_APP + 41;
inline constexpr UINT reader_scrolled = WM_APP + 42;
inline constexpr UINT selection_changed_message = WM_APP + 44;
inline constexpr UINT document_link_requested = WM_APP + 47;
inline constexpr UINT reader_structure_changed = WM_APP + 48;
inline constexpr std::size_t no_current_match = std::numeric_limits<std::size_t>::max();

struct ViewPosition {
    document::TextPosition anchor{};
    document::TextPosition caret{};
    std::size_t top_block{};
    float top_offset{};
    std::size_t top_text_offset{};
};

class MarkdownReader {
public:
    MarkdownReader(HWND parent, HINSTANCE instance, UINT_PTR id, document::MarkdownDocument model,
        document::MarkdownMode mode = document::MarkdownMode::lightweight, std::filesystem::path source_path = {},
        ImageCacheBudget& image_cache = process_image_cache(), std::chrono::milliseconds idle_delay = std::chrono::seconds(30));
    ~MarkdownReader();
    MarkdownReader(const MarkdownReader&) = delete;
    MarkdownReader& operator=(const MarkdownReader&) = delete;

    [[nodiscard]] HWND handle() const noexcept;
    [[nodiscard]] const document::MarkdownDocument& model() const noexcept;
    [[nodiscard]] document::MarkdownMode mode() const noexcept;
    [[nodiscard]] ViewPosition position() const noexcept;
    [[nodiscard]] std::wstring selected_text() const;
    void copy_selection();
    void select_all();
    void restore_position(ViewPosition position);
    void jump_to_block(std::size_t block);
    void jump_to_fragment(std::wstring_view fragment);
    [[nodiscard]] std::optional<DocumentLink> take_document_link();
    void scroll_to(document::TextPosition top);
    void show_matches(std::vector<document::TextRange> matches, std::size_t current = no_current_match);
    void select_match(std::size_t current);
    [[nodiscard]] bool tab_action(bool backwards);
    [[nodiscard]] std::size_t active_block() const noexcept;
    void refresh_appearance() noexcept;
    void switch_presentation(document::MarkdownMode mode);
    void set_document_path(std::filesystem::path source_path);
    void set_formatting(float font_size, float width, bool dark, const std::wstring& font_family = {});
    void set_remote_images_allowed(bool allowed);
    void set_images_suspended(bool suspended) noexcept;
    void set_window_active(bool active);
    void refresh_visibility() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace easymarkdown::reader
