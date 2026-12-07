#pragma once

#include "document/document_statistics.h"
#include "platform/preferences.h"

#include <windows.h>

namespace easymarkdown::app {

inline constexpr UINT document_status_refresh = WM_APP + 45;
inline constexpr UINT document_status_id = 215;
inline constexpr UINT document_total_id = 216;
inline constexpr UINT document_selection_id = 217;

class DocumentStatus {
public:
    DocumentStatus() = default;
    ~DocumentStatus();
    DocumentStatus(const DocumentStatus&) = delete;
    DocumentStatus& operator=(const DocumentStatus&) = delete;

    [[nodiscard]] bool create(HWND parent, HINSTANCE instance) noexcept;
    void clear() noexcept;
    void bind_editor(HWND editor) noexcept;
    void bind_snapshot(std::string_view text) noexcept;
    void activate_editor() noexcept;
    void on_editor_notification(const NMHDR& notification) noexcept;
    void refresh_editor() noexcept;
    void show_rendered_selection(std::wstring_view text) noexcept;
    void set_font(HFONT font) noexcept;
    void set_appearance(bool dark) noexcept;
    void set_language(platform::AppLanguage language) noexcept;
    [[nodiscard]] int layout(RECT client, UINT dpi) const noexcept;

private:
    struct PendingEdit {
        std::size_t start{}, old_end{}, new_end{};
    };

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    void queue_refresh() noexcept;
    void record_edit(std::size_t start, std::size_t inserted, std::size_t removed) noexcept;
    void render(document::DocumentStatistics statistics) noexcept;

    HWND parent_{};
    HWND bar_{};
    HWND total_label_{};
    HWND selection_label_{};
    HWND tooltip_{};
    HWND editor_{};
    HBRUSH dark_background_{};
    platform::AppLanguage language_{platform::AppLanguage::simplified_chinese};
    std::optional<document::DocumentStatisticsIndex> index_;
    std::optional<document::DocumentStatistics> rendered_;
    std::optional<PendingEdit> pending_edit_;
    std::optional<document::TextStatistics> reader_selection_;
    bool editor_active_{};
    bool refresh_queued_{};
    bool rebuild_needed_{};
    bool dark_{};
};

} // namespace easymarkdown::app
