#include "reader/svg_image_xml.h"
#include "reader/svg_image_css.h"
#include "reader/svg_image_text.h"

#include <shlwapi.h>
#include <xmllite.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <utility>
#include <vector>

namespace easymarkdown::reader::svg {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t maximum_depth = 64;
constexpr std::size_t maximum_elements = 8192;
constexpr std::size_t maximum_attributes = 64;
constexpr std::size_t maximum_render_cost = 65'536;
constexpr std::size_t maximum_outline_document_units = 2 * 1024 * 1024;
constexpr std::wstring_view xml_namespace = L"http://www.w3.org/XML/1998/namespace";
constexpr std::wstring_view xmlns_namespace = L"http://www.w3.org/2000/xmlns/";

struct QualifiedName {
    std::wstring_view local;
    std::wstring_view space;
};

std::optional<QualifiedName> qualified_name(IXmlReader& reader) noexcept {
    const wchar_t* local{};
    const wchar_t* space{};
    UINT local_length{};
    UINT space_length{};
    if (FAILED(reader.GetLocalName(&local, &local_length)) || !local ||
        FAILED(reader.GetNamespaceUri(&space, &space_length))) return std::nullopt;
    return QualifiedName{std::wstring_view(local, local_length), space ? std::wstring_view(space, space_length) : std::wstring_view{}};
}

std::optional<std::wstring_view> value(IXmlReader& reader) noexcept {
    const wchar_t* text{};
    UINT length{};
    if (FAILED(reader.GetValue(&text, &length))) return std::nullopt;
    return text ? std::wstring_view(text, length) : std::wstring_view{};
}

bool safe_style_attributes(IXmlReader& reader) {
    UINT count{};
    if (FAILED(reader.GetAttributeCount(&count)) || count > maximum_attributes) return false;
    if (count == 0) return true;
    auto status = reader.MoveToFirstAttribute();
    while (status == S_OK) {
        const auto name = qualified_name(reader);
        const auto text = value(reader);
        if (!name || !text) return false;
        if (name->space != xmlns_namespace && !(name->space.empty() &&
                ((name->local == L"type" && trim(*text) == L"text/css") ||
                 (name->local == L"id" && normalized_attribute(L"id", *text))))) return false;
        status = reader.MoveToNextAttribute();
    }
    return status == S_FALSE && reader.MoveToElement() == S_OK;
}

std::optional<Stylesheet> collect_stylesheet(IXmlReader& reader, std::stop_token stop) {
    Stylesheet stylesheet;
    XmlNodeType type{};
    HRESULT status{};
    bool reading_style = false;
    std::wstring source;
    while (!stop.stop_requested() && (status = reader.Read(&type)) == S_OK) {
        if (type == XmlNodeType_ProcessingInstruction || type == XmlNodeType_DocumentType) return std::nullopt;
        if (reading_style) {
            if (type == XmlNodeType_EndElement) {
                if (!stylesheet.append(source)) return std::nullopt;
                source.clear();
                reading_style = false;
            } else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace) {
                const auto text = value(reader);
                if (!text || text->size() > maximum_style_units - source.size()) return std::nullopt;
                source.append(*text);
            } else if (type == XmlNodeType_Element) {
                return std::nullopt;
            }
        } else if (type == XmlNodeType_Element) {
            const auto name = qualified_name(reader);
            if (!name) return std::nullopt;
            if (name->local != L"style" || (!name->space.empty() && name->space != svg_namespace)) continue;
            if (!safe_style_attributes(reader)) return std::nullopt;
            UINT depth{};
            if (FAILED(reader.GetDepth(&depth)) || depth == 0) return std::nullopt;
            reading_style = !reader.IsEmptyElement();
        }
    }
    return !stop.stop_requested() && status == S_FALSE && !reading_style ? std::optional(std::move(stylesheet)) : std::nullopt;
}

struct ElementStyling {
    Attributes attributes;
    StyleElement identity;
};

class ElementAttributes {
public:
    [[nodiscard]] bool insert(const ElementRule& rule, QualifiedName name, std::wstring_view text) {
        if (name.space == xmlns_namespace) return true;
        if (name.local.starts_with(L"on") || (name.space == xml_namespace && name.local == L"base")) return false;
        if (name.local == L"href") {
            return (name.space.empty() || name.space == xlink_namespace) && regular_attribute(rule, name.local) &&
                !attributes_.contains(name.local) && read_value(name.local, text);
        }
        if (!name.space.empty()) return true;
        if (extended_property(name.local) && trim(text) != L"none") return false;
        if (name.local == L"style") {
            constexpr std::size_t maximum_inline_style_units = 4096;
            if (text.size() > maximum_inline_style_units) return false;
            style_ = text;
            return true;
        }
        if (name.local == L"class") {
            if (text.size() > 512) return false;
            classes_ = read_class_names(text);
            return true;
        }
        if (rule.kind == ElementKind::tspan && text_position_attribute(name.local)) return false;
        if (!regular_attribute(rule, name.local) && !presentation_attribute(name.local) && !text_attribute(name.local)) return true;
        return read_value(name.local, text);
    }

    [[nodiscard]] std::optional<ElementStyling> finish(const Stylesheet& stylesheet, std::wstring_view element,
        std::span<const StyleElement> ancestors) {
        const auto id = attributes_.find(L"id");
        StyleElement identity{element, id == attributes_.end() ? std::wstring{} : id->second, std::move(classes_)};
        if (!stylesheet.apply(identity, ancestors, style_, attributes_)) return std::nullopt;
        return ElementStyling{std::move(attributes_), std::move(identity)};
    }

private:
    bool read_value(std::wstring_view attribute, std::wstring_view text) {
        auto normalized = normalized_attribute(attribute, text);
        if (!normalized) return false;
        attributes_.emplace(attribute, std::move(*normalized));
        return true;
    }

    Attributes attributes_;
    Classes classes_;
    std::wstring style_;
};

std::optional<ElementStyling> read_attributes(IXmlReader& reader, const ElementRule& rule, const Stylesheet& stylesheet,
    std::span<const StyleElement> ancestors) {
    UINT count{};
    if (FAILED(reader.GetAttributeCount(&count)) || count > maximum_attributes) return std::nullopt;
    ElementAttributes attributes;
    if (count == 0) return attributes.finish(stylesheet, rule.name, ancestors);
    auto status = reader.MoveToFirstAttribute();
    while (status == S_OK) {
        const auto name = qualified_name(reader);
        const auto text = value(reader);
        if (!name || !text || !attributes.insert(rule, *name, *text)) return std::nullopt;
        status = reader.MoveToNextAttribute();
    }
    if (status != S_FALSE || reader.MoveToElement() != S_OK) return std::nullopt;
    return attributes.finish(stylesheet, rule.name, ancestors);
}

enum class ReferenceKind { geometry, paint, clipping };

struct Reference {
    std::wstring target;
    ReferenceKind kind;
};

struct ElementLinks {
    ElementKind kind;
    std::vector<std::size_t> edges;
    std::vector<Reference> references;
    std::size_t cost{1};
    std::size_t depth{};
    bool visiting{};
};

bool target_matches(ElementKind target, ReferenceKind kind) noexcept {
    switch (kind) {
    case ReferenceKind::geometry: return target == ElementKind::container || target == ElementKind::geometry ||
        target == ElementKind::reuse || target == ElementKind::text || target == ElementKind::tspan;
    case ReferenceKind::paint: return target == ElementKind::gradient;
    case ReferenceKind::clipping: return target == ElementKind::clip;
    }
    return false;
}

class DrawingLinks {
public:
    [[nodiscard]] std::optional<std::size_t> add(const ElementRule& rule, const Attributes& attributes,
        std::optional<std::size_t> parent) {
        const auto index = elements_.size();
        if (const auto id = attributes.find(L"id"); id != attributes.end() && !ids_.emplace(id->second, index).second) {
            return std::nullopt;
        }
        if (parent) elements_[*parent].edges.push_back(index);
        auto& node = elements_.emplace_back(ElementLinks{.kind = rule.kind});
        for (const auto& [name, text] : attributes) {
            if (name == L"d" || name == L"points") node.cost += text.size() / 8;
            if (name == L"href") {
                node.references.push_back({text.substr(1), rule.kind == ElementKind::reuse ? ReferenceKind::geometry : ReferenceKind::paint});
            } else if (text.starts_with(L"url(#")) {
                node.references.push_back({text.substr(5, text.size() - 6),
                    name == L"clip-path" ? ReferenceKind::clipping : ReferenceKind::paint});
            }
        }
        return index;
    }

    [[nodiscard]] bool validate(std::stop_token stop) {
        if (elements_.empty()) return false;
        for (auto& item : elements_) {
            if (stop.stop_requested()) return false;
            for (const auto& reference : item.references) {
                const auto target = ids_.find(reference.target);
                if (target == ids_.end() || !target_matches(elements_[target->second].kind, reference.kind)) return false;
                item.edges.push_back(target->second);
            }
        }
        return accumulate(0, 1, stop);
    }

    void charge(std::size_t index, std::size_t cost) noexcept { elements_[index].cost += cost; }

private:
    bool accumulate(std::size_t index, std::size_t level, std::stop_token stop) noexcept {
        auto& node = elements_[index];
        if (node.visiting || level > maximum_depth || stop.stop_requested()) return false;
        if (node.depth != 0) return level + node.depth - 1 <= maximum_depth;

        node.visiting = true;
        std::size_t depth = 1;
        auto cost = node.cost;
        if (cost > maximum_render_cost) return false;
        for (const auto target : node.edges) {
            if (!accumulate(target, level + 1, stop)) return false;
            const auto& dependency = elements_[target];
            if (dependency.cost > maximum_render_cost - cost) return false;
            cost += dependency.cost;
            depth = std::max(depth, dependency.depth + 1);
        }
        node.depth = depth;
        node.cost = cost;
        node.visiting = false;
        return true;
    }

    std::map<std::wstring, std::size_t, std::less<>> ids_;
    std::vector<ElementLinks> elements_;
};

std::wstring length_text(float value) {
    std::array<char, 32> data{};
    const auto written = std::to_chars(data.data(), data.data() + data.size(), value);
    return std::wstring(data.data(), written.ptr);
}

bool write_element(IXmlWriter& writer, const ElementRule& rule, const Attributes& attributes) noexcept {
    if (FAILED(writer.WriteStartElement(nullptr, rule.name.data(), svg_namespace))) return false;
    for (const auto& [name, text] : attributes) {
        if (text_attribute(name) || ((rule.kind == ElementKind::text || rule.kind == ElementKind::tspan) &&
                text_position_attribute(name))) continue;
        const bool reference = name == L"href";
        if (FAILED(writer.WriteAttributeString(reference ? L"xlink" : nullptr, name.c_str(),
                reference ? xlink_namespace : nullptr, text.c_str()))) return false;
    }
    return true;
}

bool write_text_path(IXmlWriter& writer, const Attributes& attributes, const TextOutline& outline,
    float x, float y) {
    if (FAILED(writer.WriteStartElement(nullptr, L"path", svg_namespace))) return false;
    for (const auto& [key, value] : attributes) {
        if (presentation_attribute(key) && FAILED(writer.WriteAttributeString(nullptr, key.c_str(), nullptr, value.c_str()))) {
            return false;
        }
    }
    const auto translate = L"translate(" + length_text(x) + L" " + length_text(y) + L")";
    return SUCCEEDED(writer.WriteAttributeString(nullptr, L"transform", nullptr, translate.c_str())) &&
        SUCCEEDED(writer.WriteAttributeString(nullptr, L"d", nullptr, outline.path.c_str())) &&
        SUCCEEDED(writer.WriteEndElement());
}

struct TextPosition { float x{}, y{}; };

std::optional<TextPosition> text_position(const Attributes& attributes, Dimensions viewport_size) noexcept {
    const auto read = [&](std::wstring_view name, float relative_to) {
        const auto at = attributes.find(name);
        return at == attributes.end() ? std::optional(0.0f) : text_length(at->second, relative_to);
    };
    const auto x = read(L"x", viewport_size.width);
    const auto y = read(L"y", viewport_size.height);
    const auto dx = read(L"dx", viewport_size.width);
    const auto dy = read(L"dy", viewport_size.height);
    if (!x || !y || !dx || !dy) return std::nullopt;
    return TextPosition{*x + *dx, *y + *dy};
}

std::optional<std::size_t> write_text_outline(IXmlWriter& writer, SvgText& text, Dimensions viewport_size,
    std::size_t remaining_outline_units, std::stop_token stop) {
    text.finish();
    if (text.runs.empty()) return 0;
    const auto& root = text.spans.front();
    const auto position = text_position(root.attributes, viewport_size);
    if (!position) return std::nullopt;
    std::vector<TextOutline> outlines;
    outlines.reserve(text.runs.size());
    const auto path_limit = std::min(maximum_text_path_units, remaining_outline_units);
    std::size_t path_units = 0;
    float width = 0;
    for (const auto& run : text.runs) {
        if (stop.stop_requested()) return std::nullopt;
        auto outline = outline_text(run.content, text.spans[run.span].style);
        if (!outline || outline->path.size() > path_limit - path_units) return std::nullopt;
        width += outline->advance;
        path_units += outline->path.size();
        outlines.push_back(std::move(*outline));
    }
    auto x = position->x;
    if (root.style.anchor == TextStyle::Anchor::middle) x -= width / 2;
    else if ((root.style.anchor == TextStyle::Anchor::end) != root.style.right_to_left) x -= width;
    const Attributes root_paint;
    for (std::size_t index = 0; index < outlines.size(); ++index) {
        const auto& outline = outlines[index];
        const auto span = text.runs[index].span;
        if (!outline.path.empty() && !write_text_path(writer, span == 0 ? root_paint : text.spans[span].attributes,
                outline, x, position->y)) return std::nullopt;
        x += outline.advance;
    }
    return path_units;
}

class DrawingReader {
public:
    DrawingReader(IXmlReader& reader, IXmlWriter& writer, const Stylesheet& stylesheet)
        : reader_(reader), writer_(writer), stylesheet_(stylesheet) {}

    [[nodiscard]] std::optional<Dimensions> read(std::stop_token stop) {
        stop_ = stop;
        XmlNodeType type{};
        HRESULT status{};
        while (!stop.stop_requested() && (status = reader_.Read(&type)) == S_OK) {
            if (!consume(type)) return std::nullopt;
        }
        if (stop.stop_requested() || status != S_FALSE || !stack_.empty() || !dimensions_ ||
            !drawable_ || !links_.validate(stop)) return std::nullopt;
        return dimensions_;
    }

private:
    struct Parent {
        std::size_t index;
        bool definition;
        TextStyle text_style;
        Dimensions viewport_size;
    };

    [[nodiscard]] bool consume(XmlNodeType type) {
        if (type == XmlNodeType_ProcessingInstruction || type == XmlNodeType_DocumentType) return false;
        if (type == XmlNodeType_Element && ++elements_ > maximum_elements) return false;
        if (skipped_depth_) {
            UINT depth{};
            if (FAILED(reader_.GetDepth(&depth))) return false;
            if (type == XmlNodeType_EndElement && depth == *skipped_depth_) skipped_depth_.reset();
            return true;
        }
        if (type == XmlNodeType_Element) return open_element();
        if (type == XmlNodeType_EndElement) return close_element();
        if (text_ && type == XmlNodeType_Whitespace) return append_text();
        if (type == XmlNodeType_Text || type == XmlNodeType_CDATA) {
            if (text_) return append_text();
            const auto text = value(reader_);
            return text && trim(*text).empty();
        }
        return true;
    }

    [[nodiscard]] bool open_element() {
        const auto name = qualified_name(reader_);
        if (!name || (!name->space.empty() && name->space != svg_namespace)) return false;
        const auto* rule = element(name->local);
        const bool top = stack_.empty();
        if (!rule || (top && (dimensions_ || name->local != L"svg"))) return false;
        if (text_ && rule->kind != ElementKind::tspan && rule->kind != ElementKind::annotation) return false;
        if (rule->kind == ElementKind::tspan && (!text_ || active_span_)) return false;
        const bool empty = reader_.IsEmptyElement() != FALSE;
        if (rule->kind == ElementKind::annotation) {
            UINT depth{};
            if (FAILED(reader_.GetDepth(&depth))) return false;
            // XmlLite reports the closing node before popping the element depth.
            if (!empty) skipped_depth_ = depth + 1;
            return true;
        }
        auto computed = read_attributes(reader_, *rule, stylesheet_, ancestry_);
        if (!computed) return false;
        auto& attributes = computed->attributes;
        if (top && !set_viewport(attributes)) return false;
        auto style = inherit_text_style(top ? TextStyle{} : stack_.back().text_style, attributes);
        if (!style) return false;

        const auto current = links_.add(*rule, attributes, top ? std::nullopt : std::optional(stack_.back().index));
        if (!current) return false;
        if (rule->kind == ElementKind::tspan) {
            if (empty) return !attributes.contains(L"id");
            if (attributes.contains(L"id") || text_->spans.size() >= maximum_text_spans) return false;
            active_span_ = text_->spans.size();
            text_->spans.push_back({std::move(attributes), std::move(*style)});
            return true;
        }
        const auto* written = rule->kind == ElementKind::text ? element(L"g") : rule;
        if (rule->kind == ElementKind::text) {
            auto group = attributes;
            for (const std::wstring_view position : {L"x", L"y", L"dx", L"dy"}) group.erase(position);
            if (!write_element(writer_, *written, group)) return false;
        } else if (!write_element(writer_, *written, attributes)) return false;
        const bool definition = (!top && stack_.back().definition) || rule->kind == ElementKind::definition ||
            rule->kind == ElementKind::clip || rule->kind == ElementKind::gradient;
        if (!definition && (rule->kind == ElementKind::geometry || rule->kind == ElementKind::reuse)) drawable_ = true;
        if (empty) return SUCCEEDED(writer_.WriteEndElement());
        const auto local_viewport = element_viewport(*rule, attributes, top);
        if (rule->kind == ElementKind::text) {
            text_.emplace();
            text_->spans.push_back({std::move(attributes), *style});
        }
        ancestry_.push_back(std::move(computed->identity));
        stack_.push_back({*current, definition, std::move(*style), local_viewport});
        return true;
    }

    bool close_element() {
        if (stack_.empty()) return false;
        if (text_ && active_span_) {
            active_span_ = 0;
            return true;
        }
        if (text_) {
            if (!stack_.back().definition && !text_->runs.empty()) drawable_ = true;
            const auto path_units = write_text_outline(writer_, *text_, stack_.back().viewport_size,
                maximum_outline_document_units - outline_units_, stop_);
            if (!path_units) return false;
            outline_units_ += *path_units;
            links_.charge(stack_.back().index, *path_units / 32);
            text_.reset();
        }
        stack_.pop_back();
        ancestry_.pop_back();
        return SUCCEEDED(writer_.WriteEndElement());
    }

    bool append_text() {
        const auto text = value(reader_);
        if (!text || text->size() > maximum_text_units - text_units_) return false;
        text_units_ += text->size();
        links_.charge(stack_.back().index, 12 * text->size());
        return text_->append(*text, active_span_);
    }

    bool set_viewport(Attributes& attributes) {
        dimensions_ = viewport(attributes);
        if (!dimensions_) return false;
        attributes.insert_or_assign(L"width", length_text(dimensions_->width));
        attributes.insert_or_assign(L"height", length_text(dimensions_->height));
        attributes.erase(L"x");
        attributes.erase(L"y");
        return true;
    }

    Dimensions element_viewport(const ElementRule& rule, const Attributes& attributes, bool top) const noexcept {
        if (top) return user_viewport(attributes, *dimensions_);
        const auto parent = stack_.back().viewport_size;
        if (rule.name != L"svg") return parent;
        const auto length = [&](std::wstring_view key, float inherited) {
            const auto found = attributes.find(key);
            return found == attributes.end() ? inherited : text_length(found->second, inherited).value_or(inherited);
        };
        return user_viewport(attributes, {length(L"width", parent.width), length(L"height", parent.height)});
    }

    IXmlReader& reader_;
    IXmlWriter& writer_;
    const Stylesheet& stylesheet_;
    std::optional<Dimensions> dimensions_;
    std::stop_token stop_;
    std::optional<SvgText> text_;
    std::size_t active_span_{};
    std::size_t text_units_{};
    std::size_t outline_units_{};
    std::optional<UINT> skipped_depth_;
    std::size_t elements_{};
    bool drawable_{};
    std::vector<Parent> stack_;
    std::vector<StyleElement> ancestry_;
    DrawingLinks links_;
};

ComPtr<IXmlReader> create_reader(IStream& input) noexcept {
    ComPtr<IXmlReader> reader;
    if (FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_ConformanceLevel, XmlConformanceLevel_Document)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_XmlResolver, 0)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, maximum_depth)) ||
        FAILED(reader->SetInput(&input))) return {};
    return reader;
}

} // namespace

std::optional<Drawing> read_drawing(std::span<const std::uint8_t> bytes, std::stop_token stop) {
    ComPtr<IStream> input;
    input.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    if (!input) return std::nullopt;
    auto reader = create_reader(*input.Get());
    if (!reader) return std::nullopt;
    const auto stylesheet = collect_stylesheet(*reader.Get(), stop);
    reader.Reset();
    if (!stylesheet || FAILED(input->Seek({}, STREAM_SEEK_SET, nullptr))) return std::nullopt;

    ComPtr<IStream> output;
    output.Attach(SHCreateMemStream(nullptr, 0));
    reader = create_reader(*input.Get());
    ComPtr<IXmlWriter> writer;
    if (!reader || !output || FAILED(CreateXmlWriter(IID_PPV_ARGS(&writer), nullptr)) ||
        FAILED(writer->SetProperty(XmlWriterProperty_OmitXmlDeclaration, TRUE)) ||
        FAILED(writer->SetOutput(output.Get()))) return std::nullopt;

    // The renderer receives only the reconstructed, self-contained drawing.
    DrawingReader drawing(*reader.Get(), *writer.Get(), *stylesheet);
    const auto dimensions = drawing.read(stop);
    if (!dimensions || FAILED(writer->Flush()) || FAILED(output->Seek({}, STREAM_SEEK_SET, nullptr))) return std::nullopt;
    return Drawing{std::move(output), *dimensions};
}

} // namespace easymarkdown::reader::svg
