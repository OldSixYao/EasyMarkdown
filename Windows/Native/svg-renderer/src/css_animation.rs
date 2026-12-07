use crate::css_media::{self, MediaPreferences};
use crate::css_media_viewport;
use crate::css_timing::{Cascade, animation_name};
use crate::easing::Easing;
use crate::svg_viewport::Viewport;
use crate::timeline::{Keyframe, MAX_TRACKS, MAX_VALUES, Timeline, Track, is_animation};
use crate::values::Value;
use roxmltree::{Document, Node};
use simplecss::{
    AttributeOperator, Declaration, DeclarationTokenizer, Element, PseudoClass, StyleSheet,
};
use std::collections::{BTreeMap, HashMap};
use std::fmt::Write;

const MAX_DEFINITIONS: usize = 32;
const LAST_OFFSET: u32 = 1_000_000;
const PROPERTIES: &[&str] = &[
    "fill",
    "stroke",
    "color",
    "stop-color",
    "flood-color",
    "filter",
    "transform",
    "visibility",
    "display",
    "x",
    "y",
    "x1",
    "y1",
    "x2",
    "y2",
    "cx",
    "cy",
    "r",
    "rx",
    "ry",
    "width",
    "height",
    "opacity",
    "fill-opacity",
    "stroke-opacity",
    "stop-opacity",
    "flood-opacity",
    "stroke-width",
    "stroke-dasharray",
    "stroke-dashoffset",
];

pub(crate) struct Conditional<T> {
    pub(crate) active: bool,
    pub(crate) value: T,
}

type QualifiedRule<'a> = (&'a str, &'a str);
type Keyframes<'a> = (&'a str, Vec<QualifiedRule<'a>>);

#[derive(Default)]
pub(crate) struct Sheet<'a> {
    pub(crate) rules: Vec<Conditional<QualifiedRule<'a>>>,
    pub(crate) animations: Vec<Conditional<Keyframes<'a>>>,
    pub(crate) media_queries: usize,
    pub(crate) viewport_dependent: bool,
}

impl<'a> Sheet<'a> {
    pub(crate) fn read(
        css: &'a str,
        media: Option<&str>,
        preferences: MediaPreferences,
    ) -> Option<Self> {
        let mut sheet = Self {
            media_queries: usize::from(media.is_some()),
            viewport_dependent: media.is_some_and(css_media_viewport::depends_on_viewport),
            ..Self::default()
        };
        let active = media.is_none_or(|query| query.trim().is_empty() || preferences.matches(query));
        sheet.add_rules(css, preferences, active, 0)?;
        Some(sheet)
    }

    fn add_rules(
        &mut self,
        mut css: &'a str,
        preferences: MediaPreferences,
        active: bool,
        depth: usize,
    ) -> Option<()> {
        while !css.trim().is_empty() {
            let ((selector, body), rest) = rule(css)?;
            if selector.starts_with('@') {
                self.add_at_rule(selector, body, preferences, active, depth)?;
            } else {
                if selector.contains('@') || body.contains(['{', '}', '@']) {
                    return None;
                }
                self.rules.push(Conditional {
                    active,
                    value: (selector, body),
                });
            }
            css = rest;
        }
        Some(())
    }

    fn add_at_rule(
        &mut self,
        selector: &'a str,
        body: &'a str,
        preferences: MediaPreferences,
        active: bool,
        depth: usize,
    ) -> Option<()> {
        let end = selector
            .find(|ch: char| ch.is_ascii_whitespace() || ch == '(')
            .unwrap_or(selector.len());
        let (keyword, condition) = selector.split_at(end);
        if keyword.eq_ignore_ascii_case("@media") {
            if depth == css_media::MAX_DEPTH {
                return None;
            }
            self.media_queries += 1;
            self.viewport_dependent |= css_media_viewport::depends_on_viewport(condition);
            self.add_rules(
                body,
                preferences,
                active && preferences.matches(condition.trim()),
                depth + 1,
            )?;
        } else if keyword.eq_ignore_ascii_case("@keyframes")
            || keyword.eq_ignore_ascii_case("@-webkit-keyframes")
        {
            let name = animation_name(condition.trim())?;
            if self.animations.len() == MAX_DEFINITIONS {
                return None;
            }
            self.animations.push(Conditional {
                active,
                value: (name, key_rules(body)?),
            });
        } else {
            return None;
        }
        Some(())
    }

    pub(crate) fn write_qualified(&self, output: &mut String) -> std::fmt::Result {
        for rule in self.rules.iter().filter(|rule| rule.active) {
            let (selector, body) = rule.value;
            writeln!(output, "{selector}{{{body}}}")?;
        }
        Ok(())
    }
}

fn key_rules(mut body: &str) -> Option<Vec<(&str, &str)>> {
    let mut rules = Vec::new();
    while !body.trim().is_empty() {
        let ((stop, declarations), rest) = rule(body)?;
        if rules.len() == MAX_VALUES
            || declarations.contains(['{', '}', '@'])
            || stop.split(',').any(|key| position(key).is_none())
        {
            return None;
        }
        rules.push((stop, declarations));
        body = rest;
    }
    Some(rules)
}

fn rule(css: &str) -> Option<((&str, &str), &str)> {
    let (selector, block) = css.split_once('{')?;
    let mut depth = 1;
    let mut quote = None;
    for (index, byte) in block.bytes().enumerate() {
        if let Some(active) = quote {
            if active == byte {
                quote = None;
            }
            continue;
        }
        match byte {
            b'\'' | b'"' => quote = Some(byte),
            b'{' => {
                depth += 1;
                if depth > css_media::MAX_DEPTH + 2 {
                    return None;
                }
            }
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    return Some(((selector.trim(), &block[..index]), &block[index + 1..]));
                }
            }
            _ => {}
        }
    }
    None
}

fn position(raw: &str) -> Option<u32> {
    let raw = raw.trim();
    if raw.eq_ignore_ascii_case("from") {
        return Some(0);
    }
    if raw.eq_ignore_ascii_case("to") {
        return Some(LAST_OFFSET);
    }
    let fraction = raw.strip_suffix('%')?.trim().parse::<f64>().ok()? / 100.0;
    (0.0..=1.0)
        .contains(&fraction)
        .then_some((fraction * f64::from(LAST_OFFSET)).round() as u32)
}

#[derive(Default)]
pub(crate) struct Stylesheets {
    qualified: String,
    keyframes: HashMap<String, Vec<(String, String)>>,
}

impl Stylesheets {
    pub(crate) fn add(&mut self, sheet: Sheet<'_>) -> Option<()> {
        sheet.write_qualified(&mut self.qualified).ok()?;
        for animation in sheet.animations.into_iter().filter(|animation| animation.active) {
            let (name, rules) = animation.value;
            if self.keyframes.len() == MAX_DEFINITIONS && !self.keyframes.contains_key(name) {
                return None;
            }
            self.keyframes.insert(
                name.to_owned(),
                rules
                    .into_iter()
                    .map(|(stop, value)| (stop.to_owned(), value.to_owned()))
                    .collect(),
            );
        }
        Some(())
    }

    pub(crate) fn has_keyframes(&self) -> bool {
        !self.keyframes.is_empty()
    }

    pub(crate) fn intrinsic_viewport(&self, root: Node<'_, '_>) -> Option<Viewport> {
        let css = StyleSheet::parse(&self.qualified);
        let style = ElementStyle::read(&css, root);
        let root_size = |name| style.scoped.get(name).map(|rule| rule.value).or_else(|| root.attribute(name));
        Viewport::intrinsic(root_size("width"), root_size("height"), root.attribute("viewBox"), root_size("font-size"))
    }

    pub(crate) fn prepare<'a>(
        &'a self,
        doc: &'a Document<'_>,
        markup: &str,
        timeline: &mut Timeline<'a>,
    ) -> Option<()> {
        if self.keyframes.is_empty() {
            return Some(());
        }
        let css = StyleSheet::parse(&self.qualified);
        for target in doc
            .descendants()
            .filter(|node| node.is_element() && !is_animation(node.tag_name().name()))
        {
            let style = ElementStyle::read(&css, target);
            for animation in style.animation.animations() {
                let Some(definition) = self.keyframes.get(animation.name) else {
                    continue;
                };
                for (name, values) in
                    sampled_values(definition, &style, &css, target, animation.ease)?
                {
                    if let Some(track) =
                        Track::styled(target, markup, name, animation.timing, values)
                    {
                        if timeline.tracks.len() == MAX_TRACKS {
                            return None;
                        }
                        timeline.tracks.push(track);
                    }
                }
            }
        }
        Some(())
    }
}

#[derive(Default)]
struct ElementStyle<'a> {
    animation: Cascade<'a>,
    scoped: HashMap<&'static str, Declaration<'a>>,
}

impl<'a> ElementStyle<'a> {
    fn read(css: &StyleSheet<'a>, node: Node<'a, '_>) -> Self {
        let mut style = Self::default();
        for rule in css
            .rules
            .iter()
            .filter(|rule| rule.selector.matches(&SvgElement(node)))
        {
            for declaration in &rule.declarations {
                style.apply(declaration);
            }
        }
        if let Some(inline) = node.attribute("style") {
            for declaration in DeclarationTokenizer::from(inline) {
                style.apply(&declaration);
            }
        }
        style
    }

    fn apply(&mut self, declaration: &Declaration<'a>) {
        self.animation.apply(declaration);
        let Some(&name) = PROPERTIES.iter().chain([&"font-size"]).find(|&&name| name == declaration.name) else {
            return;
        };
        if !self
            .scoped
            .get(name)
            .is_some_and(|current| current.important && !declaration.important)
        {
            self.scoped.insert(name, declaration.clone());
        }
    }
}

type TrackValues = Vec<(&'static str, Vec<Keyframe>)>;

fn sampled_values(
    definition: &[(String, String)],
    style: &ElementStyle<'_>,
    css: &StyleSheet<'_>,
    target: Node<'_, '_>,
    ease: Easing,
) -> Option<TrackValues> {
    let (mut tracks, easings) = keyframe_properties(definition)?;
    let mut result = Vec::new();
    for (name, values) in &mut tracks {
        if style.scoped.get(name).is_some_and(|rule| rule.important) {
            continue;
        }
        if (!values.contains_key(&0) || !values.contains_key(&LAST_OFFSET))
            && let Some(base) = underlying(name, style, css, target)
        {
            values.entry(0).or_insert_with(|| base.clone());
            values.entry(LAST_OFFSET).or_insert(base);
        }
        if !values.contains_key(&0) || !values.contains_key(&LAST_OFFSET) {
            continue;
        }
        let values = std::mem::take(values)
            .into_iter()
            .map(|(at, value)| Keyframe {
                at: f64::from(at) / f64::from(LAST_OFFSET),
                value,
                ease: easings.get(&at).copied().unwrap_or(ease),
            })
            .collect();
        result.push((*name, values));
    }
    Some(result)
}

fn underlying(
    name: &str,
    style: &ElementStyle<'_>,
    css: &StyleSheet<'_>,
    node: Node<'_, '_>,
) -> Option<Value> {
    let nearest = style
        .scoped
        .get(name)
        .map(|d| d.value)
        .or_else(|| node.attribute(name));
    match nearest {
        Some("initial") => return Value::fallback(None, name, None),
        Some(value) if value != "inherit" && value != "unset" => {
            return Value::read(value, name, None);
        }
        _ => {}
    }
    if nearest == Some("inherit") || Value::inherited(name) {
        for parent in node.ancestors().skip(1).filter(Node::is_element) {
            let inherited = ElementStyle::read(css, parent);
            match inherited
                .scoped
                .get(name)
                .map(|rule| rule.value)
                .or_else(|| parent.attribute(name))
            {
                Some("initial") => break,
                Some(value) if value != "inherit" && value != "unset" => {
                    return Value::read(value, name, None);
                }
                _ => {}
            }
        }
    }
    Value::fallback(None, name, None)
}

type Properties = BTreeMap<&'static str, BTreeMap<u32, Value>>;

fn keyframe_properties(
    definition: &[(String, String)],
) -> Option<(Properties, BTreeMap<u32, Easing>)> {
    let mut tracks = Properties::new();
    let mut easing = BTreeMap::new();
    for (stops, declarations) in definition {
        let positions = stops
            .split(',')
            .take(MAX_VALUES + 1)
            .map(position)
            .collect::<Option<Vec<_>>>()?;
        for declaration in
            DeclarationTokenizer::from(declarations.as_str()).filter(|rule| !rule.important)
        {
            if declaration.name == "animation-timing-function" {
                if let Some(curve) = Easing::read(declaration.value) {
                    easing.extend(positions.iter().map(|&at| (at, curve)));
                }
            } else if let Some(&name) = PROPERTIES.iter().find(|&&name| name == declaration.name)
                && let Some(value) = Value::read(declaration.value, name, None)
            {
                let track = tracks.entry(name).or_default();
                track.extend(positions.iter().map(|&at| (at, value.clone())));
                if track.len() > MAX_VALUES {
                    return None;
                }
            }
        }
    }
    Some((tracks, easing))
}

struct SvgElement<'a, 'input: 'a>(Node<'a, 'input>);

impl Element for SvgElement<'_, '_> {
    fn parent_element(&self) -> Option<Self> {
        self.0.parent_element().map(Self)
    }
    fn prev_sibling_element(&self) -> Option<Self> {
        self.0.prev_sibling_element().map(Self)
    }
    fn has_local_name(&self, name: &str) -> bool {
        self.0.tag_name().name() == name
    }
    fn attribute_matches(&self, name: &str, operator: AttributeOperator<'_>) -> bool {
        self.0
            .attribute(name)
            .is_some_and(|value| operator.matches(value))
    }
    fn pseudo_class_matches(&self, class: PseudoClass<'_>) -> bool {
        matches!(class, PseudoClass::FirstChild) && self.0.prev_sibling_element().is_none()
    }
}
