use crate::css_animation::{Sheet, Stylesheets};
use crate::css_media::MediaPreferences;
use crate::raster::Rasters;
use crate::svg_viewport::Viewport;
use crate::timeline;
use roxmltree::{Document, Node, ParsingOptions};
use std::borrow::Cow;
use std::collections::HashMap;
use std::ops::Range;

const SVG: &str = "http://www.w3.org/2000/svg";
const XLINK: &str = "http://www.w3.org/1999/xlink";
const XML: &str = "http://www.w3.org/XML/1998/namespace";
const MAX_DEPTH: usize = 64;
const MAX_NODES: usize = 8_192;
const MAX_ATTRIBUTES: usize = 64;
const MAX_EXPANDED_NODES: usize = 65_536;
const MAX_CSS_BYTES: usize = 64 * 1024;
const MAX_SELECTORS: usize = 128;
const MAX_TEXT_UNITS: usize = 4_096;

pub(crate) const MAX_SOURCE_BYTES: usize = 2 * 1024 * 1024;

pub(crate) fn xml_source(bytes: &[u8]) -> Option<Cow<'_, str>> {
    let utf16 = match bytes {
        [0xff, 0xfe, rest @ ..] => Some((rest, u16::from_le_bytes as fn([u8; 2]) -> u16)),
        [0xfe, 0xff, rest @ ..] => Some((rest, u16::from_be_bytes as fn([u8; 2]) -> u16)),
        [0, _, ..] => Some((bytes, u16::from_be_bytes as fn([u8; 2]) -> u16)),
        [_, 0, ..] => Some((bytes, u16::from_le_bytes as fn([u8; 2]) -> u16)),
        _ => None,
    };
    if let Some((rest, read_word)) = utf16 {
        let (words, tail) = rest.as_chunks::<2>();
        if !tail.is_empty() {
            return None;
        }
        return char::decode_utf16(words.iter().copied().map(read_word))
            .collect::<Result<String, _>>()
            .ok()
            .map(Cow::Owned);
    }
    str::from_utf8(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes))
        .ok()
        .map(Cow::Borrowed)
}

pub(crate) fn parse_xml(source: &str) -> Option<Document<'_>> {
    // roxmltree ignores an empty DTD even with DTD processing disabled.
    if source.len() > MAX_SOURCE_BYTES || source.contains("<!DOCTYPE") {
        return None;
    }
    Document::parse_with_options(
        source,
        ParsingOptions {
            allow_dtd: false,
            nodes_limit: 3 * MAX_NODES as u32,
            entity_resolver: None,
        },
    )
    .ok()
}

#[derive(Default)]
pub(crate) struct DocumentFeatures<'a> {
    needs_extended_renderer: bool,
    pub(crate) contains_text: bool,
    pub(crate) contains_east_asian_text: bool,
    pub(crate) rasters: Rasters<'a>,
    pub(crate) styles: Stylesheets,
    pub(crate) viewport_dependent: bool,
    pub(crate) intrinsic_viewport: Option<Viewport>,
    pub(crate) rendered_viewport: Option<Viewport>,
    conditioned_styles: Vec<(Range<usize>, String)>,
}

enum Replacement<'a> {
    Raster(usize),
    Css(&'a str),
}

struct CheckedStylesheet {
    source: String,
    media: Option<String>,
    contents: Option<Range<usize>>,
}

impl DocumentFeatures<'_> {
    pub(crate) fn has_conditioned_styles(&self) -> bool {
        !self.conditioned_styles.is_empty()
    }

    pub(crate) fn rewrite<'s>(&self, source: &'s str) -> Option<Cow<'s, str>> {
        if !self.has_conditioned_styles() && self.rasters.locations().is_empty() {
            return Some(Cow::Borrowed(source));
        }
        let rasters = self
            .rasters
            .locations()
            .iter()
            .map(|(range, index)| (range, Replacement::Raster(*index)));
        let styles = self
            .conditioned_styles
            .iter()
            .map(|(range, css)| (range, Replacement::Css(css)));
        let mut edits: Vec<_> = rasters.chain(styles).collect();
        edits.sort_unstable_by_key(|(range, _)| range.start);

        let mut markup = String::new();
        let mut cursor = 0;
        for (range, replacement) in edits {
            markup.push_str(source.get(cursor..range.start)?);
            match replacement {
                Replacement::Raster(index) => Rasters::write_location(&mut markup, index).ok()?,
                Replacement::Css(css) => write_xml_text(&mut markup, css),
            }
            cursor = range.end;
        }
        markup.push_str(source.get(cursor..)?);
        Some(Cow::Owned(markup))
    }

    fn add_stylesheet(&mut self, sheet: Sheet<'_>, contents: Option<Range<usize>>) -> Option<()> {
        if sheet.media_queries != 0 && let Some(contents) = contents {
            let mut css = String::new();
            sheet.write_qualified(&mut css).ok()?;
            self.conditioned_styles.push((contents, css));
        }
        self.styles.add(sheet)
    }

    fn set_viewport(
        &mut self,
        root: Node<'_, '_>,
        stylesheets: Vec<CheckedStylesheet>,
        preferences: MediaPreferences,
        keep_going: &impl Fn() -> bool,
    ) -> Option<()> {
        // Intrinsic size comes from the cascade before geometry-dependent queries.
        // Activated declarations cannot change the layout's input on the next decode.
        let natural = self.styles.intrinsic_viewport(root)?;
        let viewport = preferences.viewport.unwrap_or(natural);
        self.intrinsic_viewport = Some(natural);
        self.rendered_viewport = Some(viewport);
        if self.viewport_dependent {
            let preferences = preferences.with_viewport(Some(viewport));
            self.styles = Stylesheets::default();
            self.conditioned_styles.clear();
            for style in stylesheets {
                if !keep_going() {
                    return None;
                }
                let sheet = Sheet::read(&style.source, style.media.as_deref(), preferences)?;
                self.add_stylesheet(sheet, style.contents)?;
            }
        }
        Some(())
    }
}

pub(crate) fn inspect<'a>(
    doc: &'a Document<'_>,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
) -> Option<DocumentFeatures<'a>> {
    let (mut features, stylesheets) = inspect_document(doc, keep_going, preferences)?;
    features.set_viewport(doc.root_element(), stylesheets, preferences, keep_going)?;
    Some(features)
}

pub(crate) fn responsive_viewport(
    doc: &Document<'_>,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
) -> Option<Viewport> {
    let (features, _) = inspect_document(doc, keep_going, preferences)?;
    if !features.viewport_dependent || !keep_going() {
        return None;
    }
    features.styles.intrinsic_viewport(doc.root_element())
}

fn inspect_document<'a>(
    doc: &'a Document<'_>,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
) -> Option<(DocumentFeatures<'a>, Vec<CheckedStylesheet>)> {
    let root = doc.root_element();
    if !root.has_tag_name((SVG, "svg")) && !root.has_tag_name("svg") {
        return None;
    }
    let mut inspection = Inspector {
        features: DocumentFeatures::default(),
        preferences: preferences.with_viewport(None),
        stylesheets: Vec::new(),
        css_bytes: 0,
        css_selectors: 0,
        text_units: 0,
        references: Vec::new(),
        animation_targets: Vec::new(),
        ids: HashMap::new(),
        graph: (0..doc.descendants().count())
            .map(|_| Links::default())
            .collect(),
    };
    let mut elements = 0;
    for (index, node) in doc.descendants().enumerate() {
        if node.is_pi()
            || ((index % 64 == 0 || matches!(node.tag_name().name(), "image" | "feImage"))
                && !keep_going())
        {
            return None;
        }
        if node.is_element() {
            elements += 1;
            if elements > MAX_NODES || node.ancestors().take(MAX_DEPTH + 2).count() > MAX_DEPTH + 1
            {
                return None;
            }
            inspection.element(node)?;
        } else if node.is_text() {
            inspection.text(node)?;
        }
    }
    let stylesheets = std::mem::take(&mut inspection.stylesheets);
    let features = inspection.complete(root.id().get_usize())?;
    Some((features, stylesheets))
}

#[derive(Default)]
struct Links {
    children: Vec<usize>,
    own_cost: usize,
    visit: Visit,
}

#[derive(Clone, Copy, Default)]
enum Visit {
    #[default]
    New,
    Active,
    Done {
        depth: usize,
        cost: usize,
    },
}

struct Inspector<'input> {
    features: DocumentFeatures<'input>,
    preferences: MediaPreferences,
    stylesheets: Vec<CheckedStylesheet>,
    css_bytes: usize,
    css_selectors: usize,
    text_units: usize,
    references: Vec<(usize, String)>,
    animation_targets: Vec<String>,
    ids: HashMap<&'input str, usize>,
    graph: Vec<Links>,
}

impl<'input> Inspector<'input> {
    fn element(&mut self, node: Node<'input, '_>) -> Option<()> {
        let tag = node.tag_name();
        let name = tag.name();
        if tag.namespace().is_some_and(|namespace| namespace != SVG)
            || matches!(
                name,
                "script" | "foreignObject" | "iframe" | "audio" | "video"
            )
            || node.attributes().len() > MAX_ATTRIBUTES
        {
            return None;
        }
        self.features.contains_text |= name == "text";
        self.features.needs_extended_renderer |= matches!(
            name,
            "filter" | "mask" | "marker" | "pattern" | "textPath" | "symbol" | "switch" | "image"
        ) || timeline::is_animation(name);
        let index = node.id().get_usize();
        self.graph[index].own_cost = 1;
        if let Some(parent) = node.parent_element() {
            if parent.has_tag_name("style") {
                return None;
            }
            self.graph[parent.id().get_usize()].children.push(index);
        }
        if name == "style" {
            self.stylesheet(node)?;
        } else if name == "feConvolveMatrix" {
            valid_number_list(node.attribute("order").unwrap_or("3"), 2, 1.0, 9.0)?;
        } else if name == "feTurbulence" {
            let octaves = node
                .attribute("numOctaves")
                .unwrap_or("1")
                .parse::<u8>()
                .ok()?;
            if !(1..=6).contains(&octaves) {
                return None;
            }
        }
        for attribute in node.attributes() {
            self.attribute(index, name, attribute)?;
        }
        Some(())
    }

    fn attribute(
        &mut self,
        index: usize,
        element: &str,
        attribute: roxmltree::Attribute<'input, '_>,
    ) -> Option<()> {
        let name = attribute.name();
        let value = attribute.value().trim();
        let namespace = attribute.namespace();
        if name == "href"
            && matches!(element, "image" | "feImage")
            && matches!(namespace, None | Some(XLINK))
            && !value.starts_with('#')
        {
            return self.features.rasters.add(value, attribute.range_value());
        }
        let is_geometry = matches!(name, "d" | "points");
        let max_len = if is_geometry { 64 * 1024 } else { 4096 };
        if value.len() > max_len
            || name.to_ascii_lowercase().starts_with("on")
            || (namespace == Some(XML) && name == "base")
            || matches!(name, "src" | "srcset")
        {
            return None;
        }
        if is_geometry {
            self.graph[index].own_cost += value.len() / 8;
        }
        if namespace.is_none() && name == "id" {
            if !valid_id(value) || self.ids.insert(value, index).is_some() {
                return None;
            }
        } else if name.eq_ignore_ascii_case("href") {
            if namespace.is_some_and(|domain| domain != XLINK) {
                return None;
            }
            let id = value.strip_prefix('#').filter(|id| valid_id(id))?;
            if timeline::is_animation(element) {
                self.animation_targets.push(id.to_owned());
            } else {
                self.references.push((index, id.to_owned()));
            }
        } else if name == "style" {
            if value.contains('@') {
                return None;
            }
            let style = clean_css(value)?;
            self.features.needs_extended_renderer |= extended_declarations(&style);
            collect_local_urls(&style, |id| self.references.push((index, id.to_owned())))?;
        } else if namespace.is_none() {
            self.features.needs_extended_renderer |= extended_property(name) && value != "none";
            collect_local_urls(value, |id| self.references.push((index, id.to_owned())))?;
        }
        Some(())
    }

    fn stylesheet(&mut self, node: Node<'_, '_>) -> Option<()> {
        let mut source = String::new();
        for text in node
            .children()
            .filter(Node::is_text)
            .filter_map(|child| child.text())
        {
            self.css_bytes += text.len();
            if self.css_bytes > MAX_CSS_BYTES {
                return None;
            }
            source.push_str(text);
        }
        let source = clean_css(&source)?;
        let media = match node.attribute("media") {
            Some(media) => Some(clean_css(media)?),
            None => None,
        };
        let sheet = Sheet::read(&source, media.as_deref(), self.preferences)?;
        self.css_selectors += sheet.media_queries;
        if self.css_selectors > MAX_SELECTORS {
            return None;
        }
        self.features.needs_extended_renderer |=
            sheet.media_queries != 0 || !sheet.animations.is_empty();
        // Check every branch, including those this document will not display.
        for rule in &sheet.rules {
            let (selector, declarations) = rule.value;
            self.style_block(selector, declarations)?;
        }
        for animation in &sheet.animations {
            let (_, keys) = &animation.value;
            for &(selector, declarations) in keys {
                self.style_block(selector, declarations)?;
            }
        }
        if node.attribute("type").is_none_or(|kind| {
            kind.is_empty() || kind.eq_ignore_ascii_case("text/css")
        }) {
            let contents = stylesheet_contents(node);
            self.features.viewport_dependent |= sheet.viewport_dependent;
            self.features.add_stylesheet(sheet, contents.clone())?;
            self.stylesheets.push(CheckedStylesheet { source, media, contents });
        }
        Some(())
    }

    fn style_block(&mut self, selector: &str, declarations: &str) -> Option<()> {
        self.css_selectors += selector.split(',').count();
        if selector.len() > 512 || self.css_selectors > MAX_SELECTORS {
            return None;
        }
        self.features.needs_extended_renderer |= extended_declarations(declarations);
        collect_local_urls(declarations, |_| {})
    }

    fn text(&mut self, node: Node<'input, '_>) -> Option<()> {
        if !node
            .ancestors()
            .any(|ancestor| ancestor.has_tag_name("text"))
        {
            return Some(());
        }
        let text = node.text().unwrap_or_default();
        self.features.contains_east_asian_text |= text.chars().any(|ch| ch >= '\u{2e80}');
        self.text_units += text.encode_utf16().count();
        (self.text_units <= MAX_TEXT_UNITS).then_some(())
    }

    fn complete(mut self, root: usize) -> Option<DocumentFeatures<'input>> {
        if !self.features.needs_extended_renderer
            || !self
                .animation_targets
                .iter()
                .all(|id| self.ids.contains_key(id.as_str()))
        {
            return None;
        }
        for (node, target) in &self.references {
            self.graph[*node]
                .children
                .push(*self.ids.get(target.as_str())?);
        }
        total_cost(&mut self.graph, root, MAX_DEPTH)?;
        Some(self.features)
    }
}

fn stylesheet_contents(node: Node<'_, '_>) -> Option<Range<usize>> {
    let range = node.range();
    let source = node.document().input_text().get(range.clone())?;
    let mut quote = None;
    let start = source.char_indices().find_map(|(index, ch)| {
        if let Some(delimiter) = quote {
            if ch == delimiter {
                quote = None;
            }
        } else if matches!(ch, '\'' | '"') {
            quote = Some(ch);
        } else if ch == '>' {
            return Some(index + 1);
        }
        None
    })?;
    let end = start + source[start..].rfind("</")?;
    Some(range.start + start..range.start + end)
}

fn write_xml_text(markup: &mut String, text: &str) {
    for ch in text.chars() {
        match ch {
            '&' => markup.push_str("&amp;"),
            '<' => markup.push_str("&lt;"),
            '>' => markup.push_str("&gt;"),
            _ => markup.push(ch),
        }
    }
}

fn total_cost(graph: &mut [Links], index: usize, levels_left: usize) -> Option<(usize, usize)> {
    if levels_left == 0 {
        return None;
    }
    match graph[index].visit {
        Visit::New => graph[index].visit = Visit::Active,
        Visit::Active => return None,
        Visit::Done { depth, cost } => return (depth <= levels_left).then_some((depth, cost)),
    }
    let mut depth = 1;
    let mut cost = graph[index].own_cost;
    for child in 0..graph[index].children.len() {
        let target = graph[index].children[child];
        let (child_depth, child_cost) = total_cost(graph, target, levels_left - 1)?;
        depth = depth.max(child_depth + 1);
        cost += child_cost;
        if cost > MAX_EXPANDED_NODES {
            return None;
        }
    }
    graph[index].visit = Visit::Done { depth, cost };
    Some((depth, cost))
}

fn extended_property(name: &str) -> bool {
    matches!(
        name,
        "filter"
            | "mask"
            | "marker"
            | "marker-start"
            | "marker-mid"
            | "marker-end"
            | "paint-order"
            | "mix-blend-mode"
    )
}

fn extended_declarations(style: &str) -> bool {
    style
        .split(';')
        .filter_map(|rule| rule.split_once(':'))
        .any(|(name, value)| {
            extended_property(&name.trim().to_ascii_lowercase()) && value.trim() != "none"
        })
}

fn valid_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= 128
        && id
            .chars()
            .all(|ch| ch.is_alphanumeric() || "_-.".contains(ch))
}

pub(crate) fn clean_css(mut css: &str) -> Option<String> {
    if css.contains('\\') {
        return None;
    }
    let mut result = String::with_capacity(css.len());
    while let Some((text, comment)) = css.split_once("/*") {
        result.push_str(text);
        css = comment.split_once("*/")?.1;
    }
    result.push_str(css);
    Some(result)
}

fn collect_local_urls(value: &str, mut reference: impl FnMut(&str)) -> Option<()> {
    let lowercase = value.to_ascii_lowercase();
    let mut remaining = lowercase.as_str();
    while let Some((_, after_name)) = remaining.split_once("url") {
        remaining = after_name;
        if let Some(contents) = remaining.trim_start().strip_prefix('(') {
            let (fragment, rest) = contents.split_once(')')?;
            let original_start = value.len() - contents.len();
            let url = value[original_start..original_start + fragment.len()].trim();
            let url = url
                .strip_prefix('\'')
                .and_then(|s| s.strip_suffix('\''))
                .or_else(|| url.strip_prefix('"').and_then(|s| s.strip_suffix('"')))
                .unwrap_or(url);
            reference(url.strip_prefix('#').filter(|id| valid_id(id))?);
            remaining = rest;
        }
    }
    Some(())
}

fn valid_number_list(value: &str, max: usize, minimum: f32, maximum: f32) -> Option<()> {
    let mut count = 0;
    for part in value
        .split(|ch: char| ch == ',' || ch.is_ascii_whitespace())
        .filter(|part| !part.is_empty())
    {
        count += 1;
        if count > max || !(minimum..=maximum).contains(&part.parse::<f32>().ok()?) {
            return None;
        }
    }
    (count > 0).then_some(())
}
