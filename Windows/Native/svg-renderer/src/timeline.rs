use crate::easing::Easing;
use crate::motion::Motion;
use crate::timing::{Sample, Timing};
use crate::values::{Value, read_numbers};
use roxmltree::{Document, Node};
use std::collections::BTreeMap;
use std::fmt::Write;
use std::ops::Range;
use svgtypes::NumberListParser;

const XLINK: &str = "http://www.w3.org/1999/xlink";
const SVG: &str = "http://www.w3.org/2000/svg";
pub(crate) const MAX_TRACKS: usize = 64;
pub(crate) const MAX_VALUES: usize = 64;

pub(crate) fn is_animation(name: &str) -> bool {
    matches!(
        name,
        "animate" | "animateColor" | "animateTransform" | "animateMotion" | "set"
    )
}

pub(crate) struct Timeline<'a> {
    pub(crate) tracks: Vec<Track<'a>>,
}

impl<'a> Timeline<'a> {
    pub(crate) fn read(doc: &'a Document<'_>, source: &str) -> Option<Self> {
        let nodes = doc
            .descendants()
            .filter(|n| n.is_element() && is_animation(n.tag_name().name()))
            .take(MAX_TRACKS + 1)
            .collect::<Vec<_>>();
        if nodes.len() > MAX_TRACKS {
            return None;
        }
        let resolved = crate::svg_timing::resolve(&nodes);
        let tracks = nodes
            .into_iter()
            .zip(resolved)
            .filter_map(|(node, timings)| Track::read(node, source, timings))
            .collect();
        Some(Self { tracks })
    }

    pub(crate) fn frame<'s>(
        &self,
        source: &'s str,
        time: u32,
    ) -> Option<std::borrow::Cow<'s, str>> {
        let mut samples = self
            .tracks
            .iter()
            .filter_map(|track| {
                let (order, value) = track.sample(time)?;
                Some((order, track, value))
            })
            .collect::<Vec<_>>();
        // This is stable, so equal starts and CSS tracks keep their declaration order.
        samples.sort_by_key(|(order, _, _)| *order);
        let mut properties = BTreeMap::new();
        for (_, track, mut value) in samples {
            let target = (track.target, track.property);
            if let Some(base) = &track.additive_base {
                let underlying = properties.get(&target).map(|(_, sample)| sample);
                value = value.over(underlying, base);
            }
            properties.insert(target, (track, value));
        }
        let mut edits = BTreeMap::new();
        for (track, value) in properties.into_values() {
            track.output.write(&mut edits, track.property, value.text());
        }
        if edits.is_empty() {
            return Some(std::borrow::Cow::Borrowed(source));
        }
        let mut markup = String::with_capacity(source.len());
        let mut cursor = 0;
        for ((start, end, name), edit) in edits {
            markup.push_str(source.get(cursor..start)?);
            match edit {
                Edit::Attribute { insert, value } => {
                    if insert {
                        write!(markup, " {name}=\"{value}\"").ok()?;
                    } else {
                        markup.push_str(&value);
                    }
                }
                Edit::Style {
                    insert,
                    separator,
                    properties,
                } => {
                    if insert {
                        markup.push_str(" style=\"");
                    }
                    if separator {
                        markup.push(';');
                    }
                    for (property, value) in properties {
                        write!(markup, "{property}:{value};").ok()?;
                    }
                    if insert {
                        markup.push('"');
                    }
                }
            }
            cursor = end;
        }
        markup.push_str(source.get(cursor..)?);
        Some(std::borrow::Cow::Owned(markup))
    }

    pub(crate) fn has_unbounded_accumulation(&self) -> bool {
        self.tracks.iter().any(|track| {
            matches!(&track.samples, Samples::Values(values) if values.accumulate)
                && track.timings.iter().any(|time| time.active_end().is_none())
        })
    }

    pub(crate) fn discrete_transitions(&self, duration: u32) -> impl Iterator<Item = Option<u32>> + '_ {
        self.tracks.iter().flat_map(move |track| {
            let stepped = match &track.samples {
                Samples::Values(keys) if keys.values.iter().any(|key| key.ease.steps_count().is_some()) => Some(keys),
                _ => None,
            };
            track.timings.iter().copied().flat_map(move |timing| {
                track.discrete_positions().flat_map(move |position| timing.discrete_transitions(position, duration))
                    .chain(track.uses_repeat_boundaries().then(|| timing.repeat_transitions(duration)).into_iter().flatten())
                    .map(move |time| {
                        let changes = stepped.is_none_or(|keys| {
                            let progress = |time| timing.sample(time).and_then(|sample| keys.eased_position(sample));
                            time == 0 || progress(time) != progress(time - 1)
                        });
                        changes.then_some(time)
                    })
            })
        })
    }
}

enum Edit<'a> {
    Attribute {
        insert: bool,
        value: String,
    },
    Style {
        insert: bool,
        separator: bool,
        properties: BTreeMap<&'a str, String>,
    },
}

type Edits<'a> = BTreeMap<(usize, usize, &'a str), Edit<'a>>;

struct Output {
    range: Range<usize>,
    insert: bool,
    style: bool,
    separator: bool,
}

impl Output {
    fn write<'a>(&self, edits: &mut Edits<'a>, property: &'a str, value: String) {
        let (start, end) = (self.range.start, self.range.end);
        if !self.style {
            edits.insert(
                (start, end, property),
                Edit::Attribute {
                    insert: self.insert,
                    value,
                },
            );
            return;
        }
        let edit = edits
            .entry((end, end, "style"))
            .or_insert_with(|| Edit::Style {
                insert: self.insert,
                separator: self.separator,
                properties: BTreeMap::new(),
            });
        if let Edit::Style { properties, .. } = edit {
            properties.insert(property, value);
        }
    }
}

#[derive(Clone, Copy, Eq, Ord, PartialEq, PartialOrd)]
enum CompositionOrder {
    SvgBegin(i32),
    Css,
}

pub(crate) struct Track<'a> {
    target: usize,
    property: &'a str,
    output: Output,
    pub(crate) timings: Vec<Timing>,
    samples: Samples<'a>,
    additive_base: Option<Value>,
    css_animation: bool,
}

impl<'a> Track<'a> {
    fn read(node: Node<'a, '_>, source: &str, timings: Vec<Timing>) -> Option<Self> {
        let target = animation_target(node)?;
        let kind = node.tag_name().name();
        let property = if matches!(kind, "animateTransform" | "animateMotion") {
            "transform"
        } else {
            node.attribute("attributeName")?
        };
        if timings.is_empty() || !stable_canvas(target, property) {
            return None;
        }
        let base = target
            .attributes()
            .find(|attr| matches!(attr.namespace(), None | Some(SVG)) && attr.name() == property);
        let output = if node.attribute("attributeType") == Some("CSS") {
            style_output(target, source)?
        } else {
            Output {
                range: base
                    .map(|attr| attr.range_value())
                    .or_else(|| insertion_range(target, source))?,
                style: false,
                insert: base.is_none(),
                separator: false,
            }
        };
        let base = base.map(|attr| attr.value());
        let (samples, additive_base) = if kind == "animateMotion" {
            (
                Samples::Motion(Motion::read(node, base.unwrap_or_default())?),
                None,
            )
        } else {
            let frames = Keyframes::read(node, target, property, base)?;
            let additive_base = if frames.additive {
                Value::fallback(base, property, None)
            } else {
                None
            };
            (Samples::Values(frames), additive_base)
        };
        Some(Self {
            target: target.range().start,
            property,
            output,
            timings,
            samples,
            additive_base,
            css_animation: false,
        })
    }

    pub(crate) fn styled(
        target: Node<'a, '_>,
        source: &str,
        property: &'a str,
        timing: Timing,
        samples: Vec<Keyframe>,
    ) -> Option<Self> {
        if !stable_canvas(target, property) {
            return None;
        }
        Some(Self {
            target: target.range().start,
            property,
            output: style_output(target, source)?,
            timings: vec![timing],
            samples: Samples::Values(Keyframes {
                values: samples,
                discrete: false,
                additive: false,
                accumulate: false,
            }),
            additive_base: None,
            css_animation: true,
        })
    }

    fn discrete_positions(&self) -> impl Iterator<Item = f64> + '_ {
        let keys = match &self.samples {
            Samples::Values(keys) if keys.discrete && keys.values.len() > 1 => keys.values.as_slice(),
            _ => &[],
        };
        let interpolated = match &self.samples {
            Samples::Values(keys) if !keys.discrete => keys.values.as_slice(),
            _ => &[],
        };
        let steps = interpolated.windows(2).flat_map(|pair| {
            let from = pair[0].at;
            let span = pair[1].at - from;
            pair[0].ease.steps_count().into_iter().flat_map(move |count| {
                (0..=count).map(move |step| from + span * f64::from(step) / f64::from(count))
            })
        });
        let motion = match &self.samples {
            Samples::Motion(motion) => Some(motion),
            Samples::Values(_) => None,
        };
        keys.iter().map(|key| key.at).chain(steps).chain(motion.into_iter().flat_map(Motion::discrete_positions))
    }

    fn uses_repeat_boundaries(&self) -> bool {
        !matches!(&self.samples, Samples::Values(keys) if keys.values.len() < 2)
    }

    fn sample(&self, time: u32) -> Option<(CompositionOrder, FrameValue)> {
        let started = self
            .timings
            .partition_point(|timing| i64::from(timing.begin) <= i64::from(time));
        let timing = self.timings[started.saturating_sub(1)];
        let progress = timing.sample(time)?;
        let value = match &self.samples {
            Samples::Values(keyframes) => {
                let value = keyframes.sample(progress)?;
                let value = if keyframes.accumulate && progress.iteration != 0 {
                    let final_value = &keyframes.values.last()?.value;
                    value
                        .sum_scaled(final_value, progress.iteration)
                        .unwrap_or(value)
                } else {
                    value
                };
                FrameValue::Keyframed(value)
            }
            Samples::Motion(path) => FrameValue::Motion(path.sample(progress.fraction)),
        };
        let order = if self.css_animation {
            CompositionOrder::Css
        } else {
            CompositionOrder::SvgBegin(timing.begin)
        };
        Some((order, value))
    }
}

enum FrameValue {
    Keyframed(Value),
    Motion(String),
}

impl FrameValue {
    fn over(self, underlying: Option<&Self>, base: &Value) -> Self {
        let Self::Keyframed(ref effect) = self else {
            return self;
        };
        match underlying {
            Some(Self::Motion(value)) if matches!(effect, Value::Transform(_)) => {
                Self::Motion(format!("{value} {}", effect.text()))
            }
            other => {
                let previous = match other {
                    Some(Self::Keyframed(value)) => value,
                    _ => base,
                };
                previous.add_effect(effect).map_or(self, Self::Keyframed)
            }
        }
    }

    fn text(self) -> String {
        match self {
            Self::Keyframed(value) => value.text(),
            Self::Motion(text) => text,
        }
    }
}

fn stable_canvas(target: Node<'_, '_>, property: &str) -> bool {
    !matches!(property, "width" | "height") || target != target.document().root_element()
}

fn style_output(target: Node<'_, '_>, source: &str) -> Option<Output> {
    if let Some(style) = target.attribute_node("style") {
        let end = style.range_value().end;
        let previous = crate::input::clean_css(style.value())?;
        let previous = previous.trim();
        Some(Output {
            range: end..end,
            insert: false,
            style: true,
            separator: !previous.is_empty() && !previous.ends_with(';'),
        })
    } else {
        Some(Output {
            range: insertion_range(target, source)?,
            insert: true,
            style: true,
            separator: false,
        })
    }
}

pub(crate) fn finite_cycles(value: &str) -> Option<f64> {
    value
        .parse::<f64>()
        .ok()
        .filter(|value| (0.0..=10_000.0).contains(value))
}

fn animation_target<'a, 'input>(node: Node<'a, 'input>) -> Option<Node<'a, 'input>> {
    if let Some(href) = node
        .attribute("href")
        .or_else(|| node.attribute((XLINK, "href")))
    {
        let id = href.trim().strip_prefix('#')?;
        node.document()
            .descendants()
            .find(|target| target.attribute("id") == Some(id))
    } else {
        node.parent_element()
    }
    .filter(|target| !is_animation(target.tag_name().name()))
}

fn insertion_range(node: Node<'_, '_>, source: &str) -> Option<Range<usize>> {
    let start = node.range().start.checked_add(1)?;
    let end = start
        + source
            .get(start..)?
            .find(|ch: char| ch.is_ascii_whitespace() || ch == '>' || ch == '/')?;
    Some(end..end)
}

pub(crate) struct Keyframe {
    pub(crate) at: f64,
    pub(crate) value: Value,
    pub(crate) ease: Easing,
}

struct Keyframes {
    values: Vec<Keyframe>,
    discrete: bool,
    additive: bool,
    accumulate: bool,
}

enum Samples<'a> {
    Values(Keyframes),
    Motion(Motion<'a>),
}

impl Keyframes {
    fn read(node: Node<'_, '_>, target: Node<'_, '_>, property: &str, base: Option<&str>) -> Option<Self> {
        let kind = node.tag_name().name();
        let transform = (kind == "animateTransform")
            .then(|| node.attribute("type"))
            .flatten();
        let mode = node.attribute("calcMode").unwrap_or("linear");
        let discrete = mode == "discrete" || kind == "set";
        if !matches!(mode, "linear" | "discrete" | "spline" | "paced") {
            return None;
        }
        let parse = |raw: &str| {
            if property == "values" && target.has_tag_name("feColorMatrix") {
                let count = match target.attribute("type").unwrap_or("matrix") {
                    "matrix" => 20,
                    "saturate" | "hueRotate" => 1,
                    _ => return None,
                };
                return read_numbers(raw, count, count, false, false).map(Value::Numbers);
            }
            Value::read(raw.trim(), property, transform)
        };
        let (from, to, by, list) = (
            node.attribute("from"),
            node.attribute("to"),
            node.attribute("by"),
            node.attribute("values"),
        );
        let by_only =
            kind != "set" && list.is_none() && from.is_none() && to.is_none() && by.is_some();
        let to_only = kind != "set" && list.is_none() && from.is_none() && to.is_some();
        let values = if kind == "set" {
            vec![parse(node.attribute("to")?)?]
        } else if let Some(list) = list {
            list.split(';')
                .take(MAX_VALUES + 1)
                .map(parse)
                .collect::<Option<Vec<_>>>()?
        } else if let Some(to) = to {
            let start = from
                .map(parse)
                .unwrap_or_else(|| base.map(parse).unwrap_or_else(|| Value::fallback(None, property, transform)))?;
            vec![start, parse(to)?]
        } else {
            let delta = parse(by?)?;
            let start = from.map(parse).unwrap_or_else(|| delta.zero())?;
            let end = start.sum_scaled(&delta, 1)?;
            vec![start, end]
        };
        if values.len() > MAX_VALUES || (kind != "set" && values.len() < 2) {
            return None;
        }
        let times = if mode == "paced" && !discrete {
            paced_times(&values).unwrap_or_else(|| evenly_spaced(values.len(), false))
        } else {
            key_times(node, values.len(), discrete)?
        };
        let easing = if mode == "spline" {
            spline_easing(node, values.len())?
        } else {
            Vec::new()
        };
        Some(Self {
            discrete,
            additive: kind != "set"
                && !to_only
                && (by_only || node.attribute("additive") == Some("sum")),
            accumulate: kind != "set"
                && !to_only
                && node.attribute("accumulate") == Some("sum")
                && !matches!(values.last(), Some(Value::Geometry(_) | Value::ViewBox(_) | Value::DashArray(_) | Value::Keyword(_) | Value::Filters(_))),
            values: times
                .into_iter()
                .zip(values)
                .enumerate()
                .map(|(index, (at, value))| Keyframe {
                    at,
                    value,
                    ease: easing.get(index).copied().unwrap_or_default(),
                })
                .collect(),
        })
    }

    fn segment(&self, sample: Sample) -> Option<(&Keyframe, Option<(&Keyframe, f64)>)> {
        let index = self
            .values
            .partition_point(|value| sample.fraction >= value.at)
            .checked_sub(1)?;
        let from = &self.values[index];
        let end = self.values.get(index + 1).filter(|_| !self.discrete).map(|to| {
            let position = (sample.fraction - from.at) / (to.at - from.at);
            (to, from.ease.apply_with_step_boundary(position, sample.before_step))
        });
        Some((from, end))
    }

    fn eased_position(&self, sample: Sample) -> Option<f64> {
        let (from, end) = self.segment(sample)?;
        Some(end.map_or(from.at, |(to, portion)| from.at + (to.at - from.at) * portion))
    }

    fn sample(&self, sample: Sample) -> Option<Value> {
        let (from, end) = self.segment(sample)?;
        let Some((to, fraction)) = end else {
            return Some(from.value.clone());
        };
        from.value.blend(&to.value, fraction).or_else(|| {
            Some(if fraction < 0.5 {
                from.value.clone()
            } else {
                to.value.clone()
            })
        })
    }
}

pub(crate) fn spline_easing(node: Node<'_, '_>, count: usize) -> Option<Vec<Easing>> {
    let curves = node
        .attribute("keySplines")?
        .split(';')
        .take(MAX_VALUES)
        .map(|curve| {
            let values = NumberListParser::from(curve)
                .take(5)
                .collect::<Result<Vec<_>, _>>()
                .ok()?;
            Easing::bezier(values.try_into().ok()?)
        })
        .collect::<Option<Vec<_>>>()?;
    (curves.len() + 1 == count).then_some(curves)
}

pub(crate) fn key_times(node: Node<'_, '_>, count: usize, discrete: bool) -> Option<Vec<f64>> {
    if let Some(keys) = node.attribute("keyTimes") {
        let times = keys
            .split(';')
            .take(MAX_VALUES + 1)
            .map(|key| key.trim().parse::<f64>())
            .collect::<Result<Vec<_>, _>>()
            .ok()?;
        if times.len() != count
            || times[0] != 0.0
            || (!discrete && times[count - 1] != 1.0)
            || times.iter().any(|value| !(0.0..=1.0).contains(value))
            || times.windows(2).any(|pair| pair[0] > pair[1])
        {
            return None;
        }
        return Some(times);
    }
    Some(evenly_spaced(count, discrete))
}

fn evenly_spaced(count: usize, discrete: bool) -> Vec<f64> {
    let divider = if discrete { count } else { count - 1 } as f64;
    (0..count).map(|index| index as f64 / divider).collect()
}

fn paced_times(values: &[Value]) -> Option<Vec<f64>> {
    let mut offsets = vec![0.0];
    let mut total = 0.0;
    for pair in values.windows(2) {
        total += pair[0].distance(&pair[1])?;
        offsets.push(total);
    }
    (total > 0.0).then(|| offsets.into_iter().map(|offset| offset / total).collect())
}
