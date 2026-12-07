use crate::filter_values::Filters;
use crate::shape::Geometry;
use std::fmt::Write;
use svgtypes::{Color, Length, LengthListParser, LengthUnit, NumberListParser};

const MAX_DASH_SEGMENTS: usize = 64;

#[derive(Clone)]
pub(crate) enum Value {
    Length(Length),
    Numbers(Vec<f64>),
    Color(Color),
    Filters(Filters),
    Transform(Vec<Transform>),
    Geometry(Geometry),
    ViewBox([f64; 4]),
    DashArray(Vec<Length>),
    Keyword(&'static str),
}

impl Value {
    pub(crate) fn inherited(property: &str) -> bool {
        matches!(
            property,
            "color"
                | "fill"
                | "stroke"
                | "fill-opacity"
                | "stroke-opacity"
                | "stroke-width"
                | "stroke-dasharray"
                | "stroke-dashoffset"
                | "visibility"
        )
    }

    pub(crate) fn read(value: &str, property: &str, smil_transform: Option<&str>) -> Option<Self> {
        match property {
            "fill" | "stroke" | "color" | "stop-color" | "flood-color" => {
                if value == "none" {
                    Some(Self::Keyword("none"))
                } else {
                    Some(Self::Color(value.parse().ok()?))
                }
            }
            "transform" => match smil_transform {
                Some(name) => Some(Self::Transform(vec![Transform::smil(name, value)?])),
                None => Some(Self::Transform(css_transforms(value)?)),
            },
            "d" => Geometry::path(value).map(Self::Geometry),
            "points" => Geometry::points(value).map(Self::Geometry),
            "viewBox" => Self::view_box(read_numbers(value, 4, 4, false, false)?.try_into().ok()?),
            "stroke-dasharray" if value == "none" => Some(Self::Keyword("none")),
            "stroke-dasharray" => read_dashes(value).map(Self::DashArray),
            "filter" => Filters::read(value).map(Self::Filters),
            "stdDeviation" | "radius" | "baseFrequency" => read_numbers(value, 1, 2, true, true).map(Self::Numbers),
            "kernelMatrix" | "tableValues" => read_numbers(value, 1, 81, false, false).map(Self::Numbers),
            "visibility" | "display" => Some(Self::Keyword(match value {
                "hidden" => "hidden",
                "visible" => "visible",
                "collapse" => "collapse",
                "none" => "none",
                "inline" => "inline",
                _ => return None,
            })),
            "x" | "y" | "x1" | "y1" | "x2" | "y2" | "cx" | "cy" | "r" | "rx" | "ry" | "width"
            | "height" | "opacity" | "fill-opacity" | "stroke-opacity" | "stop-opacity"
            | "flood-opacity" | "stroke-width" | "stroke-dashoffset" | "offset"
            | "dx" | "dy" | "scale" | "surfaceScale" | "diffuseConstant" | "specularConstant"
            | "specularExponent" | "exponent" | "amplitude" | "intercept" | "slope"
            | "k1" | "k2" | "k3" | "k4" | "divisor" | "bias" | "azimuth" | "elevation"
            | "z" | "pointsAtX" | "pointsAtY" | "pointsAtZ" | "limitingConeAngle" => {
                let mut length = value.parse::<Length>().ok()?;
                if length.unit == LengthUnit::Px {
                    length.unit = LengthUnit::None;
                }
                valid_number(length.number).then_some(Self::Length(length))
            }
            _ => None,
        }
    }

    pub(crate) fn fallback(
        base: Option<&str>,
        property: &str,
        transform: Option<&str>,
    ) -> Option<Self> {
        let fallback = match property {
            "opacity" | "fill-opacity" | "stroke-opacity" | "stop-opacity" | "flood-opacity"
            | "stroke-width" | "divisor" | "surfaceScale" | "diffuseConstant" | "specularConstant"
            | "specularExponent" | "amplitude" | "exponent" | "slope" => "1",
            "fill" | "color" | "stop-color" | "flood-color" => "black",
            "stroke" | "stroke-dasharray" | "filter" => "none",
            "transform" => match transform {
                None => "none",
                Some("scale") => "1",
                _ => "0",
            },
            "visibility" => "visible",
            "display" => "inline",
            _ => "0",
        };
        Self::read(base.unwrap_or(fallback).trim(), property, transform)
    }

    pub(crate) fn blend(&self, to: &Self, portion: f64) -> Option<Self> {
        let lerp = |a: f64, b: f64| a + (b - a) * portion;
        match (self, to) {
            (Self::Length(a), Self::Length(b)) if a.unit == b.unit => {
                Some(Self::Length(Length::new(lerp(a.number, b.number), a.unit)))
            }
            (Self::Numbers(a), Self::Numbers(b)) => combine_numbers(a, b, lerp).map(Self::Numbers),
            (Self::Color(a), Self::Color(b)) => Some(Self::Color(blend_colors(*a, *b, portion))),
            (Self::Filters(a), Self::Filters(b)) => a.blend(b, portion).map(Self::Filters),
            (Self::Transform(a), Self::Transform(b)) => {
                blend_transform(a, b, lerp).map(Self::Transform)
            }
            (Self::Geometry(a), Self::Geometry(b)) => a.blend(b, portion).map(Self::Geometry),
            (Self::ViewBox(a), Self::ViewBox(b)) => Self::view_box(std::array::from_fn(|i| lerp(a[i], b[i]))),
            (Self::DashArray(a), Self::DashArray(b)) => blend_dashes(a, b, portion).map(Self::DashArray),
            (Self::Keyword(a), Self::Keyword(b)) if a == b => Some(self.clone()),
            _ => None,
        }
    }

    pub(crate) fn distance(&self, to: &Self) -> Option<f64> {
        match (self, to) {
            (Self::Length(a), Self::Length(b)) if a.unit == b.unit => Some((a.number - b.number).abs()),
            (Self::Numbers(a), Self::Numbers(b)) if a.len() == b.len() => {
                Some(a.iter().zip(b).fold(0.0_f64, |distance, (left, right)| distance.hypot(left - right)))
            }
            (Self::ViewBox(a), Self::ViewBox(b)) => {
                Some(a.iter().zip(b).fold(0.0_f64, |distance, (left, right)| distance.hypot(left - right)))
            }
            (Self::Color(a), Self::Color(b)) => {
                let red = f64::from(a.red) - f64::from(b.red);
                let green = f64::from(a.green) - f64::from(b.green);
                let blue = f64::from(a.blue) - f64::from(b.blue);
                Some(red.hypot(green).hypot(blue))
            }
            (Self::Transform(a), Self::Transform(b)) => match (a.as_slice(), b.as_slice()) {
                ([from], [to]) if from.kind == to.kind => match from.kind {
                    "translate" | "scale" => Some((to.values[0] - from.values[0]).hypot(to.values[1] - from.values[1])),
                    "rotate" | "skewX" | "skewY" => Some((to.values[0] - from.values[0]).abs()),
                    _ => None,
                },
                _ => None,
            },
            _ => None,
        }
    }

    pub(crate) fn zero(&self) -> Option<Self> {
        match self {
            Self::Length(length) => Some(Self::Length(Length::new(0.0, length.unit))),
            Self::Numbers(values) => Some(Self::Numbers(vec![0.0; values.len()])),
            Self::Color(color) => Some(Self::Color(Color {
                red: 0,
                green: 0,
                blue: 0,
                alpha: color.alpha,
            })),
            Self::Transform(transforms) => Some(Self::Transform(
                transforms
                    .iter()
                    .map(|part| Transform {
                        kind: part.kind,
                        values: vec![0.0; part.values.len()],
                    })
                    .collect(),
            )),
            Self::Geometry(_) | Self::ViewBox(_) | Self::DashArray(_) | Self::Keyword(_) | Self::Filters(_) => None,
        }
    }

    pub(crate) fn sum_scaled(&self, other: &Self, repetitions: u32) -> Option<Self> {
        let sum = |base: f64, delta: f64| base + delta * f64::from(repetitions);
        match (self, other) {
            (Self::Length(base), Self::Length(delta)) if base.unit == delta.unit => {
                let number = sum(base.number, delta.number);
                valid_number(number).then_some(Self::Length(Length::new(number, base.unit)))
            }
            (Self::Numbers(base), Self::Numbers(delta)) => combine_numbers(base, delta, sum).map(Self::Numbers),
            (Self::Color(base), Self::Color(delta)) => {
                let add = |left, right| sum(f64::from(left), f64::from(right)).round() as u8;
                Some(Self::Color(Color {
                    red: add(base.red, delta.red),
                    green: add(base.green, delta.green),
                    blue: add(base.blue, delta.blue),
                    alpha: base.alpha,
                }))
            }
            (Self::Transform(base), Self::Transform(delta)) if base.len() == delta.len() => {
                let transforms = blend_transform(base, delta, sum)?;
                transforms
                    .iter()
                    .flat_map(|part| part.values.iter().copied())
                    .all(valid_number)
                    .then_some(Self::Transform(transforms))
            }
            _ => None,
        }
    }

    pub(crate) fn add_effect(&self, effect: &Self) -> Option<Self> {
        if let (Self::Transform(base), Self::Transform(effect)) = (self, effect) {
            // Composing a transform post-multiplies it. Repeated iterations sum its parameters instead.
            return Some(Self::Transform(
                base.iter().chain(effect).cloned().collect(),
            ));
        }
        self.sum_scaled(effect, 1)
    }

    pub(crate) fn text(&self) -> String {
        match self {
            Self::Length(value) => length_text(*value),
            Self::Numbers(values) => values.iter().map(f64::to_string).collect::<Vec<_>>().join(" "),
            Self::Filters(filters) => filters.text(),
            Self::Color(color) => format!(
                "rgba({},{},{},{:.5})",
                color.red,
                color.green,
                color.blue,
                f64::from(color.alpha) / 255.0
            ),
            Self::Transform(list) => transform_text(list),
            Self::Geometry(value) => value.text(),
            Self::ViewBox([x, y, width, height]) => format!("{x} {y} {width} {height}"),
            Self::DashArray(values) => values.iter().copied().map(length_text).collect::<Vec<_>>().join(" "),
            Self::Keyword(value) => (*value).to_owned(),
        }
    }

    fn view_box(values: [f64; 4]) -> Option<Self> {
        (values[2] > 0.0 && values[3] > 0.0 && values.into_iter().all(valid_number))
            .then_some(Self::ViewBox(values))
    }
}

fn read_dashes(value: &str) -> Option<Vec<Length>> {
    let mut values = LengthListParser::from(value)
        .take(MAX_DASH_SEGMENTS + 1)
        .map(|piece| {
            let mut length = piece.ok()?;
            if length.unit == LengthUnit::Px {
                length.unit = LengthUnit::None;
            }
            (length.number >= 0.0 && valid_number(length.number)).then_some(length)
        })
        .collect::<Option<Vec<_>>>()?;
    if values.is_empty() || values.len() > MAX_DASH_SEGMENTS {
        return None;
    }
    if values.len() % 2 == 1 {
        values.extend_from_within(..);
    }
    (values.len() <= MAX_DASH_SEGMENTS).then_some(values)
}

fn blend_dashes(from: &[Length], to: &[Length], portion: f64) -> Option<Vec<Length>> {
    // Repeating both lists to their least common length preserves each dash cycle.
    let count = (from.len()..=MAX_DASH_SEGMENTS)
        .step_by(from.len())
        .find(|count| count % to.len() == 0)?;
    from.iter().cycle().zip(to.iter().cycle()).take(count).map(|(a, b)| {
        let unit = if a.unit == b.unit || b.number == 0.0 {
            a.unit
        } else if a.number == 0.0 {
            b.unit
        } else {
            return None;
        };
        let number = (a.number + (b.number - a.number) * portion).max(0.0);
        valid_number(number).then_some(Length::new(number, unit))
    }).collect()
}

pub(crate) fn read_numbers(value: &str, minimum: usize, maximum: usize, positive: bool, pair: bool) -> Option<Vec<f64>> {
    let mut values = NumberListParser::from(value).take(maximum + 1).collect::<Result<Vec<_>, _>>().ok()?;
    if !(minimum..=maximum).contains(&values.len()) || values.iter().any(|&n| !valid_number(n) || (positive && n < 0.0)) {
        return None;
    }
    if pair && values.len() == 1 { values.push(values[0]); }
    Some(values)
}

fn combine_numbers(left: &[f64], right: &[f64], combine: impl Fn(f64, f64) -> f64) -> Option<Vec<f64>> {
    if left.len() != right.len() { return None; }
    left.iter().zip(right).map(|(&a, &b)| {
        let number = combine(a, b);
        valid_number(number).then_some(number)
    }).collect()
}

pub(crate) fn blend_colors(a: Color, b: Color, portion: f64) -> Color {
    let lerp = |left: f64, right: f64| left + (right - left) * portion;
    let alpha = lerp(f64::from(a.alpha), f64::from(b.alpha));
    let channel = |first, second| {
        if alpha <= 0.0 { return 0; }
        (lerp(f64::from(first) * f64::from(a.alpha), f64::from(second) * f64::from(b.alpha)) / alpha).round() as u8
    };
    Color {
        red: channel(a.red, b.red), green: channel(a.green, b.green), blue: channel(a.blue, b.blue), alpha: alpha.round() as u8,
    }
}

pub(crate) fn length_text(value: Length) -> String {
    format!("{}{}", value.number, units(value.unit))
}

fn units(unit: LengthUnit) -> &'static str {
    match unit {
        LengthUnit::None => "",
        LengthUnit::Px => "px",
        LengthUnit::Percent => "%",
        LengthUnit::Em => "em",
        LengthUnit::Ex => "ex",
        LengthUnit::In => "in",
        LengthUnit::Cm => "cm",
        LengthUnit::Mm => "mm",
        LengthUnit::Pt => "pt",
        LengthUnit::Pc => "pc",
    }
}

pub(crate) fn valid_number(value: f64) -> bool {
    (-1_000_000.0..=1_000_000.0).contains(&value)
}

#[derive(Clone)]
pub(crate) struct Transform {
    kind: &'static str,
    values: Vec<f64>,
}

impl Transform {
    fn smil(name: &str, source: &str) -> Option<Self> {
        let values = NumberListParser::from(source)
            .take(7)
            .collect::<Result<Vec<_>, _>>()
            .ok()?;
        Self::new(name, &values)
    }

    fn new(name: &str, values: &[f64]) -> Option<Self> {
        let (kind, values) = match (name, values) {
            ("translate", [x]) => ("translate", vec![*x, 0.0]),
            ("translate", [_, _]) => ("translate", values.to_vec()),
            ("translateX", [x]) => ("translate", vec![*x, 0.0]),
            ("translateY", [y]) => ("translate", vec![0.0, *y]),
            ("scale", [x]) => ("scale", vec![*x; 2]),
            ("scale", [_, _]) => ("scale", values.to_vec()),
            ("scaleX", [x]) => ("scale", vec![*x, 1.0]),
            ("scaleY", [y]) => ("scale", vec![1.0, *y]),
            ("rotate", [angle]) => ("rotate", vec![*angle, 0.0, 0.0]),
            ("rotate", [_, _, _]) => ("rotate", values.to_vec()),
            ("skewX", [_]) => ("skewX", values.to_vec()),
            ("skewY", [_]) => ("skewY", values.to_vec()),
            ("matrix", [_, _, _, _, _, _]) => ("matrix", values.to_vec()),
            _ => return None,
        };
        values
            .iter()
            .copied()
            .all(valid_number)
            .then_some(Self { kind, values })
    }

    fn identity(&self) -> Vec<f64> {
        match self.kind {
            "scale" => vec![1.0; 2],
            "matrix" => vec![1.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            _ => vec![0.0; self.values.len()],
        }
    }
}

fn css_transforms(mut source: &str) -> Option<Vec<Transform>> {
    if source == "none" {
        return Some(Vec::new());
    }
    let mut list = Vec::new();
    while !source.is_empty() {
        let (name, arguments) = source.split_once('(')?;
        let (values, tail) = arguments.split_once(')')?;
        let name = name.trim();
        let values = values
            .split(',')
            .flat_map(str::split_ascii_whitespace)
            .take(7)
            .map(|value| transform_number(name, value))
            .collect::<Option<Vec<_>>>()?;
        if list.len() == 12 {
            return None;
        }
        list.push(Transform::new(name, &values)?);
        source = tail.trim_start();
    }
    (!list.is_empty()).then_some(list)
}

fn transform_number(name: &str, value: &str) -> Option<f64> {
    if name.starts_with("translate") {
        return value.strip_suffix("px").unwrap_or(value).parse().ok();
    }
    if name == "rotate" || name.starts_with("skew") {
        for (unit, factor) in [
            ("deg", 1.0),
            ("grad", 0.9),
            ("rad", 180.0 / std::f64::consts::PI),
            ("turn", 360.0),
        ] {
            if let Some(angle) = value.strip_suffix(unit) {
                return angle.parse::<f64>().ok().map(|v| v * factor);
            }
        }
    }
    value.parse().ok()
}

fn blend_transform(
    a: &[Transform],
    b: &[Transform],
    lerp: impl Fn(f64, f64) -> f64,
) -> Option<Vec<Transform>> {
    let mut values = Vec::new();
    for index in 0..a.len().max(b.len()) {
        let (first, second) = (a.get(index), b.get(index));
        if matches!((first, second), (Some(a), Some(b)) if a.kind != b.kind) {
            return None;
        }
        let model = first.or(second)?;
        let identity = model.identity();
        let first = first.map_or(&identity, |v| &v.values);
        let second = second.map_or(&identity, |v| &v.values);
        values.push(Transform {
            kind: model.kind,
            values: first
                .iter()
                .zip(second)
                .map(|(&a, &b)| lerp(a, b))
                .collect(),
        });
    }
    Some(values)
}

fn transform_text(list: &[Transform]) -> String {
    if list.is_empty() {
        return "matrix(1 0 0 1 0 0)".to_owned();
    }
    let mut text = String::new();
    for transform in list {
        let values = transform
            .values
            .iter()
            .map(f64::to_string)
            .collect::<Vec<_>>()
            .join(" ");
        let _ = write!(text, "{}({values}) ", transform.kind);
    }
    text
}
