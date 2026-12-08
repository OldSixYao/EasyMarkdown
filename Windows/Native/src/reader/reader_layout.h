#pragma once

#include "document/markdown.h"
#include "document/code_highlight.h"
#include "reader/svg_media.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstddef>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace easymarkdown::reader {

inline constexpr std::size_t no_scroll_group = std::numeric_limits<std::size_t>::max();

struct LayoutAnchor {
    std::size_t unit{};
    float offset{};
};

struct FlowUnit {
    std::size_t block{}, start{}, end{};
    unsigned newlines{};
    bool first{}, last{};
    std::size_t scroll_group{no_scroll_group};
};

struct TextRunLayout {
    struct ColoredRange { DWRITE_TEXT_RANGE range; std::size_t color; };
    Microsoft::WRL::ComPtr<IDWriteTextLayout> text;
    std::size_t start{}, end{};
    float x{}, y{}, width{}, height{};
    std::vector<ColoredRange> colors;
    mutable std::uint64_t brush_generation{};
    std::vector<DWRITE_TEXT_RANGE> highlights;
    std::uint32_t table{document::no_table};
};

struct ImagePlacement {
    std::wstring_view reference;
    D2D1_RECT_F bounds{};
    std::size_t span{};
    D2D1_SIZE_F bitmap_size{};
    std::uint32_t table{document::no_table};
    SvgViewport viewport;
};

struct TableCellLayout {
    float left{}, right{};
    std::size_t source_block{}, text_start{};
    bool header{}, continued{}, continues{};
    float top{}, bottom{};
    bool nested{};
    std::uint32_t table{document::no_table};
};

struct DisclosurePlacement {
    D2D1_RECT_F bounds;
    std::uint32_t id;
    std::size_t summary;
    std::uint32_t table;
};

struct NestedTableViewport {
    D2D1_RECT_F bounds{};
    float range{};
    std::uint32_t parent{document::no_table};
};

struct HorizontalGeometry {
    float left{}, right{}, offset{};
};

struct HorizontalTarget {
    std::size_t unit{no_scroll_group};
    std::uint32_t table{document::no_table};
};

struct UnitLayout {
    std::vector<TextRunLayout> runs;
    std::vector<ImagePlacement> images;
    float x{}, width{}, height{}, body_height{};
    D2D1_RECT_F copy_button{};
    std::vector<TableCellLayout> table_cells;
    std::vector<DisclosurePlacement> disclosures;
    std::vector<NestedTableViewport> nested_viewports;
};

class HeightIndex {
public:
    void reset(std::vector<float> heights);
    void update(std::size_t index, float height) noexcept;
    [[nodiscard]] double top(std::size_t index) const noexcept;
    [[nodiscard]] std::size_t at(double offset) const noexcept;
    [[nodiscard]] float height(std::size_t index) const noexcept { return heights_[index]; }

private:
    std::vector<float> heights_;
    std::vector<double> partial_sums_;
};

class ReaderLayout {
public:
    explicit ReaderLayout(const document::MarkdownDocument& model);

    [[nodiscard]] bool ready() const noexcept { return factory_ && ui_text_; }
    [[nodiscard]] IDWriteTextFormat* ui_text() const noexcept { return ui_text_.Get(); }
    [[nodiscard]] const FlowUnit& flow(std::size_t unit) const noexcept { return flow_[unit]; }
    [[nodiscard]] std::size_t size() const noexcept { return flow_.size(); }
    [[nodiscard]] double top(std::size_t unit) const noexcept;
    [[nodiscard]] double total_height() const noexcept;
    [[nodiscard]] float height(std::size_t unit) const noexcept { return heights_.height(unit); }
    [[nodiscard]] std::size_t unit_at(double offset) const noexcept;
    [[nodiscard]] std::size_t unit_for(document::TextPosition position) const noexcept;
    [[nodiscard]] std::size_t first_unit(std::size_t block) const noexcept;
    [[nodiscard]] LayoutAnchor anchor_at(double offset) const noexcept;
    [[nodiscard]] double offset_of(LayoutAnchor anchor) const noexcept;
    [[nodiscard]] std::size_t cache_size() const noexcept { return cache_.size(); }
    [[nodiscard]] const UnitLayout* cached(std::size_t unit) const noexcept;
    [[nodiscard]] float horizontal_range(std::size_t unit, std::uint32_t table = document::no_table) const noexcept;
    [[nodiscard]] float horizontal_offset(std::size_t unit, std::uint32_t table = document::no_table) const noexcept;
    [[nodiscard]] bool set_horizontal_offset(std::size_t unit, float offset, std::uint32_t table = document::no_table);
    [[nodiscard]] HorizontalGeometry horizontal_geometry(std::size_t unit, const UnitLayout& area, std::uint32_t table) const noexcept;

    void resize(float width);
    bool set_formatting(float font_size, float maximum_width, const std::wstring& font_family = {});
    void set_full(bool enabled);
    void clear_images();
    void discard_effects() noexcept;
    void discard_viewport() noexcept;
    void set_image_size(std::wstring_view reference, D2D1_SIZE_F size, bool viewport_dependent = false);
    void set_image_feedback(bool enabled);
    [[nodiscard]] bool replace_document(document::MarkdownDocument& current, document::MarkdownDocument replacement);
    [[nodiscard]] double prepare(double scroll, float viewport_height);
    [[nodiscard]] const UnitLayout& measure(std::size_t unit);

private:
    void collect_units();
    void reset_heights();
    [[nodiscard]] float estimate_height(const FlowUnit& unit) const;
    [[nodiscard]] UnitLayout make_layout(std::size_t unit);
    [[nodiscard]] TextRunLayout make_run(const document::MarkdownBlock& block, std::size_t start, std::size_t end,
        DWRITE_TEXT_ALIGNMENT alignment, D2D1_POINT_2F origin, float width, std::vector<ImagePlacement>& images, bool header = false,
        std::uint32_t table = document::no_table) const;
    void layout_table(UnitLayout& result, const FlowUnit& flow, float top, float padding) const;
    [[nodiscard]] float layout_cell(UnitLayout& result, const document::MarkdownBlock& block, const document::TableCell& cell,
        D2D1_POINT_2F origin, float width, std::size_t block_index, std::uint32_t table = document::no_table) const;
    [[nodiscard]] float layout_nested_table(UnitLayout& result, const document::MarkdownBlock& block, std::uint32_t table,
        D2D1_POINT_2F origin, float width, std::size_t block_index) const;
    [[nodiscard]] float layout_cell_text(UnitLayout& result, const document::MarkdownBlock& block, const document::TableCell& style,
        std::size_t start, std::size_t end, D2D1_POINT_2F origin, float width, std::uint32_t table) const;
    [[nodiscard]] float layout_cell_runs(UnitLayout& result, const document::MarkdownBlock& block, const document::TableCell& style,
        std::size_t start, std::size_t end, D2D1_POINT_2F origin, float width, std::uint32_t table) const;
    void layout_code(UnitLayout& result, const FlowUnit& flow, float top, float padding) const;
    void place_images(TextRunLayout& run, const document::MarkdownBlock& block, std::vector<ImagePlacement>& images) const;
    void color_code(UnitLayout& result, const FlowUnit& flow);
    [[nodiscard]] const std::vector<document::CodeToken>& code_tokens(std::size_t block);
    [[nodiscard]] float font_size(const document::MarkdownBlock& block) const noexcept;
    [[nodiscard]] float line_height(const document::MarkdownBlock& block) const noexcept;
    [[nodiscard]] float table_column_width(const document::MarkdownBlock& block, float width, std::size_t columns) const noexcept;
    [[nodiscard]] static std::size_t next_fragment(std::wstring_view text, std::size_t start) noexcept;

    explicit ReaderLayout(const document::MarkdownDocument& model, const ReaderLayout& settings);

    const document::MarkdownDocument* model_;
    Microsoft::WRL::ComPtr<IDWriteFactory> factory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui_text_;
    std::vector<FlowUnit> flow_;
    std::vector<std::size_t> block_start_;
    std::multimap<std::wstring_view, std::size_t, std::less<>> image_units_;
    struct ImageSize {
        D2D1_SIZE_F intrinsic;
        bool viewport_dependent{};
    };
    std::map<std::wstring_view, ImageSize, std::less<>> image_sizes_;
    HeightIndex heights_;
    std::map<std::size_t, UnitLayout> cache_;
    std::map<std::size_t, std::vector<document::CodeToken>> code_tokens_;
    struct ScrollGroup { float range{}, offset{}; };
    std::vector<ScrollGroup> scroll_groups_;
    std::map<std::pair<std::size_t, std::uint32_t>, float> nested_offsets_;
    float canvas_width_{760.0F};
    float content_left_{30.0F}, content_width_{700.0F};
    float maximum_width_{760.0F};
    float font_size_{16.0F};
    std::wstring font_family_;
    bool full_{};
    bool image_feedback_{};
};

} // namespace easymarkdown::reader
