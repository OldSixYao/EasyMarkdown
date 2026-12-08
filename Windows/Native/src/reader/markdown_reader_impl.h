#pragma once

#include "reader/gif_animation.h"
#include "reader/image_cache_budget.h"
#include "reader/image_actions.h"
#include "reader/local_image_queue.h"
#include "reader/markdown_reader.h"
#include "reader/reader_automation.h"
#include "reader/reader_layout.h"
#include "reader/reader_snapshot.h"

#include <array>
#include <compare>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace easymarkdown::reader {

class MarkdownReader::Impl {
    std::optional<document::MarkdownDocument> disclosure_model_;
    std::vector<bool> expanded_disclosures_;

public:
    Impl(HWND parent, HINSTANCE instance, UINT_PTR id, document::MarkdownDocument model,
        document::MarkdownMode mode, std::filesystem::path source_path, ImageCacheBudget& image_cache,
        std::chrono::milliseconds idle_delay);
    ~Impl();

    [[nodiscard]] ViewPosition position() const noexcept;
    [[nodiscard]] std::wstring selected_text() const;
    void copy_selection();
    void select_all();
    void restore_position(ViewPosition position, bool notify_scroll = true);
    void jump_to_block(std::size_t block);
    void jump_to_fragment(std::wstring_view fragment);
    [[nodiscard]] std::optional<DocumentLink> take_document_link();
    void scroll_to(document::TextPosition top);
    void show_matches(std::vector<document::TextRange> matches, std::size_t current);
    void select_match(std::size_t current);
    [[nodiscard]] bool traverse_actions(bool backwards);
    [[nodiscard]] std::size_t active_block() const noexcept;
    void refresh_appearance() noexcept;
    void switch_presentation(document::MarkdownMode mode);
    void set_document_path(std::filesystem::path source_path);
    void set_formatting(float font_size, float width, bool dark, const std::wstring& font_family);
    void set_remote_images_allowed(bool allowed);
    void set_images_suspended(bool suspended) noexcept;
    void set_window_active(bool active);
    void refresh_visibility() noexcept;

    HWND window{};
    document::MarkdownDocument model;
    document::MarkdownMode mode;

private:
    static constexpr wchar_t class_name[] = L"EasyMarkdown.MarkdownReader";
    static constexpr UINT image_ready = WM_APP + 103;
    static constexpr UINT original_image_ready = WM_APP + 104;

    struct Hit {
        document::TextPosition position;
        std::wstring_view target;
        std::size_t copy_block{no_current_match};
        std::size_t inline_code{no_current_match};
        std::size_t image{no_current_match};
        bool image_button{};
        std::uint32_t disclosure{document::no_disclosure};
    };

    enum class ActionKind { disclosure, code, inline_code, link, original_image };

    struct Action {
        document::TextPosition position;
        ActionKind kind{};
        std::size_t span{};
        auto operator<=>(const Action&) const = default;
    };

    struct ImageResource {
        struct Animation {
            GifSequence sequence;
            GifPlaybackClock clock;
            std::optional<LocalImage> loop_poster;
        };

        ImageCacheBudget::Lease reservation;
        ImageRequest request;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        std::optional<Animation> animation;
        bool visible{};
        std::size_t deferred_bytes{};
        bool svg_source{};
    };

    struct ImageOccurrence {
        std::size_t block{}, span{};
        auto operator<=>(const ImageOccurrence&) const = default;
    };

    struct ResponsiveImage {
        ImageOccurrence occurrence;
        std::wstring_view reference;
        SvgViewport requested, last_drawn, drawn;
        bool operator==(const ResponsiveImage&) const = default;
    };

    struct Palette {
        D2D1_COLOR_F paper{}, text{}, muted{}, stripe{}, border{}, surface{}, link{}, selection{}, match{}, current{};
        bool high_contrast{};
    };

    struct PreviewSnapshot {
        ReaderSnapshot bitmap;
        std::vector<ImageRequest> visible_images;
    };

    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    LRESULT handle_message(UINT message, WPARAM wparam, LPARAM lparam);
    void resize();
    void change_scroll(double requested, bool force_notification = false, bool notify_scroll = true);
    void update_scrollbar();
    void update_horizontal_scrollbar();
    void horizontal_scroll_command(UINT command);
    [[nodiscard]] bool horizontal_wheel(short delta, LPARAM screen_point);
    void change_horizontal_scroll(HorizontalTarget target, float requested);
    [[nodiscard]] HorizontalTarget horizontal_target_at(std::size_t unit, D2D1_POINT_2F point);
    void reveal_horizontal(document::TextPosition position);
    void scroll_command(UINT command);
    void scroll_wheel(short delta);
    void notify_position(bool old_scroll_changed);
    [[nodiscard]] double maximum_scroll() const noexcept;
    [[nodiscard]] D2D1_POINT_2F to_dip(LPARAM point) const noexcept;
    [[nodiscard]] document::TextPosition bounded(document::TextPosition position) const noexcept;
    void reveal(document::TextPosition position);
    void initialize_automation();
    [[nodiscard]] std::vector<document::TextRange> visible_text();
    [[nodiscard]] std::vector<AutomationRectangle> automation_bounds(document::TextRange range);
    void selection_changed() noexcept;

    void paint();
    void draw_viewport(bool show_caret);
    [[nodiscard]] std::optional<PreviewSnapshot> capture_viewport();
    [[nodiscard]] bool draw_snapshot(HDC destination) const noexcept;
    [[nodiscard]] bool wait_for_snapshot_images() noexcept;
    void retry_failed_paint() noexcept;
    [[nodiscard]] bool ensure_target();
    [[nodiscard]] Palette get_colors() const noexcept;
    void draw_unit(std::size_t unit, const UnitLayout& layout, float top);
    void draw_table_cells(std::size_t unit, const UnitLayout& layout, float top);
    void draw_flow_content(std::size_t unit, const UnitLayout& layout, float top);
    void draw_text(const TextRunLayout& run, float top, D2D1_COLOR_F color);
    void draw_matches(const TextRunLayout& run, std::size_t block, float top);
    void draw_highlight(const TextRunLayout& run, document::TextRange range, std::size_t block, float top, D2D1_COLOR_F color);
    void draw_label(std::wstring_view label, const D2D1_RECT_F& bounds, D2D1_COLOR_F color);
    void draw_inline_copy(const TextRunLayout& run, std::size_t block, float top);
    void draw_image_feedback(const ImagePlacement& image, std::size_t block, float top, bool displayed);
    void draw_disclosure(std::uint32_t id, D2D1_RECT_F bounds, float top);
    [[nodiscard]] static D2D1_RECT_F disclosure_button(const UnitLayout& layout) noexcept;
    [[nodiscard]] const ImageResource* image_resource(std::wstring_view reference, SvgViewport viewport) const noexcept;
    [[nodiscard]] ImageResource* drawable_image(const ImagePlacement& image, std::size_t block) noexcept;
    [[nodiscard]] bool has_image_action(std::wstring_view reference) const noexcept;
    [[nodiscard]] D2D1_RECT_F image_action_bounds(const ImagePlacement& image) const noexcept;
    [[nodiscard]] D2D1_RECT_F inline_copy_bounds(const TextRunLayout& run, const document::InlineSpan& span) const;
    void fill(D2D1_RECT_F bounds, D2D1_COLOR_F color) noexcept;
    void stroke(D2D1_RECT_F bounds, D2D1_COLOR_F color) noexcept;
    void discard_target() noexcept;
    [[nodiscard]] bool preview_window_visible() const noexcept;
    void schedule_preview_sleep(std::chrono::milliseconds delay) noexcept;
    void cancel_preview_sleep() noexcept;
    void sleep_preview();
    void wake_preview();
    void interact_with_preview();
    void invalidate_snapshot() noexcept;
    void update_visible_images();
    void prune_image_variants();
    void refresh_svg_media() noexcept;
    [[nodiscard]] std::vector<ImageRequest> visible_image_requests(std::vector<ResponsiveImage>& responsive) const;
    void queue_missing_images();
    void commit_images();
    void watch_image_budget();
    void retry_deferred_images();
    void release_hidden_images() noexcept;
    [[nodiscard]] bool image_window_visible() const noexcept;
    void invalidate_image_visibility() noexcept;
    void cancel_animation_timer() noexcept;
    void schedule_animation_timer() noexcept;
    void animate_images();
    [[nodiscard]] bool advance_image_animation(ImageResource& image, GifPlaybackClock::TimePoint now) noexcept;

    [[nodiscard]] Hit hit_test(D2D1_POINT_2F point);
    [[nodiscard]] document::TextPosition step_character(document::TextPosition position, bool forwards, bool word = false) const noexcept;
    [[nodiscard]] bool key_down(WPARAM key, bool repeated);
    [[nodiscard]] bool activate_focused_action();
    [[nodiscard]] std::optional<Action> action_near(document::TextPosition position, bool backwards) const;
    [[nodiscard]] bool read_only_input(WPARAM character) const noexcept;
    void set_caret(document::TextPosition position, bool extend);
    void pointer_down(D2D1_POINT_2F point);
    void pointer_move(D2D1_POINT_2F point);
    void clear_hover();
    void pointer_up(D2D1_POINT_2F point);
    void double_click(D2D1_POINT_2F point);
    void show_context_menu(LPARAM point);
    void autoscroll();
    void copy_code(std::size_t block);
    void copy_inline_code(std::size_t block, std::size_t span);
    void activate_link(std::wstring_view destination);
    void activate_caret_link();
    void open_original(std::size_t block, std::size_t span);
    void complete_original(WPARAM generation);
    [[nodiscard]] document::MarkdownDocument prepare_disclosures(document::MarkdownDocument source);
    [[nodiscard]] document::MarkdownDocument visible_disclosures(const std::vector<bool>& expanded) const;
    void toggle_disclosure(std::uint32_t id, document::TextPosition summary);
    [[nodiscard]] bool set_disclosure(std::uint32_t id, document::TextPosition summary, bool expanded);
    [[nodiscard]] std::optional<Action> disclosure_at(document::TextPosition position) const noexcept;
    void reveal_disclosure_anchor(std::wstring_view fragment);
    [[nodiscard]] bool apply_disclosures(std::vector<bool> expanded);
    [[nodiscard]] D2D1_POINT_2F caret_xy(document::TextPosition position, std::uint32_t* table = nullptr);
    [[nodiscard]] bool is_full() const noexcept { return mode == document::MarkdownMode::full; }

    HWND parent_{};
    ReaderLayout layout_;
    static constexpr UINT_PTR selection_timer_ = 3;
    static constexpr UINT_PTR animation_timer_ = 4;
    static constexpr UINT_PTR preview_sleep_timer_ = 5;
    static constexpr UINT_PTR preview_redraw_timer_ = 6;
    double scroll_{};
    float width_{}, height_{}, scale_{1.0F};
    bool awaiting_parent_dpi_{};
    int wheel_remainder_{};
    HorizontalTarget horizontal_target_;
    HorizontalTarget preferred_horizontal_target_;
    std::size_t horizontal_group_{no_scroll_group};
    bool updating_horizontal_scrollbar_{};
    std::size_t last_active_block_{no_current_match};
    document::TextPosition anchor_{}, caret_{};
    std::vector<document::TextRange> matches_;
    std::size_t current_match_{no_current_match};
    bool dragging_{}, moved_pointer_{};
    bool selection_notification_pending_{};
    bool suppress_space_character_{};
    bool read_only_composition_{};
    std::size_t copied_block_{no_current_match};
    std::size_t copied_inline_{no_current_match};
    std::optional<Action> focused_action_;
    std::optional<Action> hovered_action_;
    Hit press_{};
    D2D1_POINT_2F press_point_{}, last_pointer_{};
    Palette palette_{};
    bool dark_{};
    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
    ID2D1RenderTarget* drawing_target_{};
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::array<Microsoft::WRL::ComPtr<ID2D1SolidColorBrush>, 9> colored_brushes_;
    std::uint64_t brush_generation_{1};
    std::unique_ptr<ReaderAutomation> automation_;
    std::filesystem::path source_path_;
    std::optional<DocumentLink> document_link_;
    bool remote_images_allowed_{};
    SvgMedia svg_media_;
    ImageCacheBudget& image_cache_;
    HWND document_window_{};
    std::unique_ptr<ImageDecodeQueue> decode_queue_;
    OriginalImageRequest original_request_;
    std::vector<ImageResource> images_;
    std::vector<ImageRequest> wanted_images_;
    std::vector<ResponsiveImage> responsive_images_;
    bool images_suspended_{};
    bool image_requests_dirty_{};
    bool image_visibility_dirty_{true};
    std::optional<GifPlaybackClock::TimePoint> animation_timer_due_;
    const std::chrono::milliseconds idle_delay_;
    std::optional<std::chrono::steady_clock::time_point> preview_sleep_due_;
    std::optional<std::chrono::steady_clock::time_point> snapshot_handoff_due_;
    std::optional<ViewPosition> dormant_position_;
    std::optional<PreviewSnapshot> preview_snapshot_;
    unsigned paint_retries_{};
    bool capture_retried_{};
    bool window_active_{true};
};

} // namespace easymarkdown::reader
