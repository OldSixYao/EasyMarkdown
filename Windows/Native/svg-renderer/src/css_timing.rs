use crate::easing::Easing;
use crate::timeline::finite_cycles;
use crate::timing::{Direction, Timing, clock_ms};

const MAX_ANIMATIONS_PER_ELEMENT: usize = 8;
const COMPONENTS: [&str; 8] = [
    "name",
    "duration",
    "delay",
    "timing-function",
    "iteration-count",
    "direction",
    "fill-mode",
    "play-state",
];
const DEFAULTS: [&str; 8] = ["none", "0s", "0s", "ease", "1", "normal", "none", "running"];

pub(crate) struct Animation<'a> {
    pub(crate) name: &'a str,
    pub(crate) timing: Timing,
    pub(crate) ease: Easing,
}

#[derive(Default)]
pub(crate) struct Cascade<'a> {
    parts: [Option<RankedList<'a>>; 8],
}

struct RankedList<'a> {
    values: Vec<&'a str>,
    important: bool,
}

impl<'a> Cascade<'a> {
    pub(crate) fn apply(&mut self, declaration: &simplecss::Declaration<'a>) {
        let name = declaration.name;
        let value = declaration.value;
        if name == "animation" || name == "-webkit-animation" {
            if let Some(items) = split_list(value).and_then(|values| {
                values
                    .into_iter()
                    .map(shorthand)
                    .collect::<Option<Vec<_>>>()
            }) {
                for part in 0..COMPONENTS.len() {
                    self.set(
                        part,
                        items.iter().map(|item| item[part]).collect(),
                        declaration.important,
                    );
                }
            }
        } else if let Some(part) = name
            .trim_start_matches("-webkit-")
            .strip_prefix("animation-")
            .and_then(|name| COMPONENTS.iter().position(|&component| component == name))
            && let Some(values) =
                split_list(value).filter(|items| items.iter().all(|item| valid_part(part, item)))
        {
            self.set(part, values, declaration.important);
        }
    }

    fn set(&mut self, part: usize, values: Vec<&'a str>, important: bool) {
        if !self.parts[part]
            .as_ref()
            .is_some_and(|current| current.important && !important)
        {
            self.parts[part] = Some(RankedList { values, important });
        }
    }

    pub(crate) fn animations(&self) -> impl Iterator<Item = Animation<'a>> + '_ {
        self.parts[0].iter().flat_map(|names| {
            (0..names.values.len()).filter_map(|index| {
                let tokens = std::array::from_fn(|part| {
                    self.parts[part].as_ref().map_or(DEFAULTS[part], |list| {
                        list.values[index % list.values.len()]
                    })
                });
                animation(tokens)
            })
        })
    }
}

fn animation(tokens: [&str; 8]) -> Option<Animation<'_>> {
    let [
        name,
        duration,
        delay,
        easing,
        iterations,
        travel,
        fill,
        state,
    ] = tokens;
    if name == "none" {
        return None;
    }
    Some(Animation {
        name: animation_name(name)?,
        timing: Timing {
            begin: css_clock(delay)?,
            duration: u32::try_from(css_clock(duration)?).ok()?,
            cycles: if iterations == "infinite" {
                None
            } else {
                Some(finite_cycles(iterations)?)
            },
            stop: None,
            direction: direction(travel)?,
            before: matches!(fill, "backwards" | "both"),
            after: matches!(fill, "forwards" | "both"),
            paused: state == "paused",
        },
        ease: Easing::read(easing)?,
    })
}

fn shorthand(value: &str) -> Option<[&str; 8]> {
    if value == "none" {
        return Some(DEFAULTS);
    }
    let mut assigned = [false; 8];
    let mut tokens = DEFAULTS;
    for token in split(value, false)? {
        let part = (1..COMPONENTS.len())
            .find(|&part| !assigned[part] && valid_part(part, token))
            .or_else(|| (!assigned[0] && animation_name(token).is_some()).then_some(0))?;
        tokens[part] = token;
        assigned[part] = true;
    }
    Some(tokens)
}

fn valid_part(part: usize, value: &str) -> bool {
    match part {
        0 => animation_name(value).is_some(),
        1 => css_clock(value).is_some_and(|value| value >= 0),
        2 => css_clock(value).is_some(),
        3 => Easing::read(value).is_some(),
        4 => value == "infinite" || finite_cycles(value).is_some(),
        5 => direction(value).is_some(),
        6 => matches!(value, "none" | "forwards" | "backwards" | "both"),
        7 => matches!(value, "running" | "paused"),
        _ => false,
    }
}

fn direction(value: &str) -> Option<Direction> {
    Some(match value {
        "normal" => Direction::Normal,
        "reverse" => Direction::Reverse,
        "alternate" => Direction::Alternate,
        "alternate-reverse" => Direction::AlternateReverse,
        _ => return None,
    })
}

fn css_clock(value: &str) -> Option<i32> {
    (value.ends_with('s') || value == "0")
        .then(|| clock_ms(value))
        .flatten()
}

pub(crate) fn animation_name(value: &str) -> Option<&str> {
    if let Some(quote @ (b'\'' | b'"')) = value.as_bytes().first() {
        let value = value
            .strip_prefix(*quote as char)?
            .strip_suffix(*quote as char)?;
        return (!value.is_empty() && value.len() <= 128 && !value.contains(*quote as char))
            .then_some(value);
    }
    let identifier =
        |byte: u8| byte.is_ascii_alphabetic() || matches!(byte, b'_' | b'-') || byte >= 128;
    (value.len() <= 128
        && value.bytes().next().is_some_and(identifier)
        && value
            .bytes()
            .all(|byte| identifier(byte) || byte.is_ascii_digit()))
    .then_some(value)
}

fn split_list(source: &str) -> Option<Vec<&str>> {
    split(source, true)
}

fn split(source: &str, comma: bool) -> Option<Vec<&str>> {
    let mut tokens = Vec::new();
    let (mut start, mut quote, mut depth) = (0, None, 0_u32);
    for (index, byte) in source.bytes().enumerate() {
        if let Some(active) = quote {
            if byte == active {
                quote = None;
            }
            continue;
        }
        match byte {
            b'\'' | b'"' => quote = Some(byte),
            b'(' => depth += 1,
            b')' => depth = depth.checked_sub(1)?,
            value
                if depth == 0
                    && ((comma && value == b',') || (!comma && value.is_ascii_whitespace())) =>
            {
                let token = source.get(start..index)?.trim();
                if !token.is_empty() {
                    tokens.push(token);
                } else if comma {
                    return None;
                }
                start = index + 1;
                if tokens.len() > MAX_ANIMATIONS_PER_ELEMENT {
                    return None;
                }
            }
            _ => {}
        }
    }
    let tail = source.get(start..)?.trim();
    if !tail.is_empty() {
        tokens.push(tail);
    } else if comma {
        return None;
    }
    (quote.is_none() && depth == 0 && (1..=MAX_ANIMATIONS_PER_ELEMENT).contains(&tokens.len()))
        .then_some(tokens)
}
