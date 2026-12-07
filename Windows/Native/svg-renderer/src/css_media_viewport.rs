use crate::svg_viewport::Viewport;

pub(crate) const INITIAL_FONT_SIZE: f64 = 16.0;

#[derive(Clone, Copy)]
enum Measure {
    Width,
    Height,
    Ratio,
}

impl Measure {
    fn read(name: &str) -> Option<Self> {
        if name.eq_ignore_ascii_case("width") {
            Some(Self::Width)
        } else if name.eq_ignore_ascii_case("height") {
            Some(Self::Height)
        } else if name.eq_ignore_ascii_case("aspect-ratio") {
            Some(Self::Ratio)
        } else {
            None
        }
    }

    fn actual(self, viewport: Viewport) -> f64 {
        let (width, height) = (f64::from(viewport.width), f64::from(viewport.height));
        match self {
            Self::Width => width,
            Self::Height => height,
            Self::Ratio => width / height,
        }
    }

    fn value(self, raw: &str) -> Option<f64> {
        match self {
            Self::Width | Self::Height => length_in_pixels(raw, false, INITIAL_FONT_SIZE),
            Self::Ratio => {
                let (numerator, denominator) = raw.split_once('/').unwrap_or((raw, "1"));
                let denominator = nonnegative_number(denominator.trim())?;
                let value = nonnegative_number(numerator.trim())? / denominator;
                value.is_finite().then_some(value)
            }
        }
    }
}

fn nonnegative_number(raw: &str) -> Option<f64> {
    let number = raw.parse::<f64>().ok()?;
    (number.is_finite() && number >= 0.0).then_some(number)
}

pub(crate) fn length_in_pixels(raw: &str, allow_unitless: bool, font_size: f64) -> Option<f64> {
    let raw = raw.trim();
    let number = raw.trim_end_matches(|ch: char| ch.is_ascii_alphabetic());
    let unit = &raw[number.len()..];
    let value = nonnegative_number(number)?;
    let units = [
        ("px", 1.0),
        ("em", font_size),
        ("ex", font_size / 2.0),
        ("rem", font_size),
        ("in", 96.0),
        ("cm", 96.0 / 2.54),
        ("mm", 96.0 / 25.4),
        ("q", 96.0 / 101.6),
        ("pt", 96.0 / 72.0),
        ("pc", 16.0),
    ];
    let scale = if unit.is_empty() && (allow_unitless || value == 0.0) {
        1.0
    } else {
        units.iter().find(|(name, _)| unit.eq_ignore_ascii_case(name))?.1
    };
    let result = value * scale;
    result.is_finite().then_some(result)
}

#[derive(Clone, Copy, PartialEq)]
enum Comparison {
    Less,
    AtMost,
    Equal,
    AtLeast,
    Greater,
}

impl Comparison {
    fn direction(self) -> i8 {
        match self {
            Self::Less | Self::AtMost => -1,
            Self::Equal => 0,
            Self::AtLeast | Self::Greater => 1,
        }
    }

    fn matches(self, lhs: f64, rhs: f64) -> bool {
        // Layout supplies single-precision CSS pixels. Treat round-off at a
        // shared boundary as equality instead of changing the selected rule.
        let equal = (lhs - rhs).abs() <= f64::from(f32::EPSILON) * lhs.abs().max(rhs.abs());
        match self {
            Self::Less => !equal && lhs < rhs,
            Self::AtMost => equal || lhs < rhs,
            Self::Equal => equal,
            Self::AtLeast => equal || lhs > rhs,
            Self::Greater => !equal && lhs > rhs,
        }
    }
}

fn prefix(name: &str) -> (Comparison, &str) {
    match name.get(..4) {
        Some(first) if first.eq_ignore_ascii_case("min-") => (Comparison::AtLeast, &name[4..]),
        Some(first) if first.eq_ignore_ascii_case("max-") => (Comparison::AtMost, &name[4..]),
        _ => (Comparison::Equal, name),
    }
}

pub(crate) fn depends_on_viewport(query: &str) -> bool {
    query
        .split(|ch: char| !ch.is_ascii_alphabetic() && ch != '-')
        .any(|token| token.eq_ignore_ascii_case("orientation") || Measure::read(prefix(token).1).is_some())
}

pub(crate) fn matches(input: &str, viewport: Viewport) -> Option<bool> {
    if let Some((name, value)) = input.split_once(':') {
        let name = name.trim_end();
        let value = value.trim();
        if name.eq_ignore_ascii_case("orientation") {
            return if value.eq_ignore_ascii_case("portrait") {
                Some(viewport.height >= viewport.width)
            } else if value.eq_ignore_ascii_case("landscape") {
                Some(viewport.width > viewport.height)
            } else {
                None
            };
        }
        let (operator, name) = prefix(name);
        let feature = Measure::read(name)?;
        return Some(operator.matches(feature.actual(viewport), feature.value(value)?));
    }
    if let Some((left, first, rest)) = comparison(input) {
        return range(left, first, rest, viewport);
    }
    (input.eq_ignore_ascii_case("orientation") || Measure::read(input).is_some()).then_some(true)
}

fn comparison(input: &str) -> Option<(&str, Comparison, &str)> {
    let index = input.find(['<', '>', '='])?;
    let (left, tail) = input.split_at(index);
    let (operator, length) = match tail.as_bytes() {
        [b'<', b'=', ..] => (Comparison::AtMost, 2),
        [b'>', b'=', ..] => (Comparison::AtLeast, 2),
        [b'<', ..] => (Comparison::Less, 1),
        [b'>', ..] => (Comparison::Greater, 1),
        _ => (Comparison::Equal, 1),
    };
    Some((left.trim_end(), operator, tail[length..].trim_start()))
}

fn range(left: &str, first: Comparison, rest: &str, viewport: Viewport) -> Option<bool> {
    if let Some((middle, second, right)) = comparison(rest) {
        if first == Comparison::Equal || first.direction() != second.direction() {
            return None;
        }
        let feature = Measure::read(middle)?;
        let actual = feature.actual(viewport);
        let (minimum, maximum) = (feature.value(left)?, feature.value(right)?);
        Some(first.matches(minimum, actual) && second.matches(actual, maximum))
    } else if let Some(feature) = Measure::read(left) {
        Some(first.matches(feature.actual(viewport), feature.value(rest)?))
    } else {
        let feature = Measure::read(rest)?;
        Some(first.matches(feature.value(left)?, feature.actual(viewport)))
    }
}
