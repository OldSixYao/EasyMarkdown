use crate::values::{length_text, valid_number};
use std::fmt::Write;
use svgtypes::{Color, FilterValue, FilterValueListParser, Length};

const MAX_FUNCTIONS: usize = 16;

#[derive(Clone)]
pub(crate) struct Filters(Vec<Function>);

#[derive(Clone)]
enum Function {
    Blur(Length),
    Scalar(&'static str, f64, f64),
    Shadow { color: Option<Color>, dx: Length, dy: Length, blur: Length },
}

impl Filters {
    pub(crate) fn read(value: &str) -> Option<Self> {
        if value == "none" { return Some(Self(Vec::new())); }
        let parsed = FilterValueListParser::from(value)
            .take(MAX_FUNCTIONS + 1)
            .map(|function| Function::read(function.ok()?))
            .collect::<Option<Vec<_>>>()?;
        (parsed.len() <= MAX_FUNCTIONS && !parsed.is_empty()).then_some(Self(parsed))
    }

    pub(crate) fn blend(&self, to: &Self, portion: f64) -> Option<Self> {
        let count = self.0.len().max(to.0.len());
        let values = (0..count).map(|index| match (self.0.get(index), to.0.get(index)) {
            (Some(left), Some(right)) => left.blend(right, portion),
            (None, Some(right)) => right.identity().blend(right, portion),
            (Some(left), None) => left.blend(&left.identity(), portion),
            (None, None) => unreachable!(),
        }).collect::<Option<Vec<_>>>()?;
        Some(Self(values))
    }

    pub(crate) fn text(&self) -> String {
        if self.0.is_empty() { return "none".to_owned(); }
        let mut result = String::new();
        for item in &self.0 {
            if !result.is_empty() { result.push(' '); }
            match item {
                Function::Blur(value) => { let _ = write!(result, "blur({})", length_text(*value)); }
                Function::Scalar(name, value, _) => {
                    let unit = if *name == "hue-rotate" { "deg" } else { "" };
                    let _ = write!(result, "{name}({value}{unit})");
                }
                Function::Shadow { color, dx, dy, blur } => {
                    let color = color.map_or_else(|| "currentColor".to_owned(), |color| {
                        format!("rgba({},{},{},{:.5})", color.red, color.green, color.blue, f64::from(color.alpha) / 255.0)
                    });
                    let _ = write!(result, "drop-shadow({} {} {} {color})", length_text(*dx), length_text(*dy), length_text(*blur));
                }
            }
        }
        result
    }
}

impl Function {
    fn read(value: FilterValue<'_>) -> Option<Self> {
        use FilterValue::*;
        let result = match value {
            Blur(radius) if valid_number(radius.number) => Self::Blur(radius),
            DropShadow { color, dx, dy, std_dev } if [dx, dy, std_dev].iter().all(|length| valid_number(length.number)) => {
                Self::Shadow { color, dx, dy, blur: std_dev }
            }
            Brightness(value) => return Self::scalar("brightness", value, 1.0),
            Contrast(value) => return Self::scalar("contrast", value, 1.0),
            Grayscale(value) => return Self::scalar("grayscale", value.min(1.0), 0.0),
            HueRotate(value) => return Self::scalar("hue-rotate", value.to_degrees(), 0.0),
            Invert(value) => return Self::scalar("invert", value.min(1.0), 0.0),
            Opacity(value) => return Self::scalar("opacity", value.min(1.0), 1.0),
            Saturate(value) => return Self::scalar("saturate", value, 1.0),
            Sepia(value) => return Self::scalar("sepia", value.min(1.0), 0.0),
            _ => return None,
        };
        Some(result)
    }

    fn scalar(name: &'static str, value: f64, identity: f64) -> Option<Self> {
        valid_number(value).then_some(Self::Scalar(name, value, identity))
    }

    fn identity(&self) -> Self {
        let zero = |value: &Length| Length::new(0.0, value.unit);
        match self {
            Self::Blur(radius) => Self::Blur(zero(radius)),
            Self::Scalar(name, _, identity) => Self::Scalar(name, *identity, *identity),
            Self::Shadow { color, dx, dy, blur } => Self::Shadow {
                color: Some(Color { alpha: 0, ..color.unwrap_or(Color { red: 0, green: 0, blue: 0, alpha: 0 }) }),
                dx: zero(dx), dy: zero(dy), blur: zero(blur),
            },
        }
    }

    fn blend(&self, to: &Self, portion: f64) -> Option<Self> {
        let lerp = |a: f64, b: f64| a + (b - a) * portion;
        let length = |a: &Length, b: &Length| {
            if a.unit == b.unit || b.number == 0.0 { Some(Length::new(lerp(a.number, b.number), a.unit)) }
            else if a.number == 0.0 { Some(Length::new(lerp(a.number, b.number), b.unit)) }
            else { None }
        };
        match (self, to) {
            (Self::Blur(a), Self::Blur(b)) => Some(Self::Blur(length(a, b)?)),
            (Self::Scalar(name, a, identity), Self::Scalar(other, b, _)) if name == other => {
                Some(Self::Scalar(name, lerp(*a, *b), *identity))
            }
            (Self::Shadow { color, dx, dy, blur }, Self::Shadow { color: other, dx: x, dy: y, blur: radius }) => {
                let color = match (color, other) {
                    (Some(a), Some(b)) => Some(crate::values::blend_colors(*a, *b, portion)),
                    (None, None) => None,
                    _ => return None,
                };
                Some(Self::Shadow { color, dx: length(dx, x)?, dy: length(dy, y)?, blur: length(blur, radius)? })
            }
            _ => None,
        }
    }
}

