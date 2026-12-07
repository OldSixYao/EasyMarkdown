use std::fmt::Write;
use svgtypes::{NumberListParser, PathParser, PathSegment};

const MAX_COMMANDS: usize = 256;
const MAX_POINTS: usize = 512;

#[derive(Clone)]
pub(crate) enum Geometry {
    Path(Vec<Command>),
    Points(Vec<f64>),
}

impl Geometry {
    pub(crate) fn path(text: &str) -> Option<Self> {
        let commands = PathParser::from(text)
            .take(MAX_COMMANDS + 1)
            .map(|segment| Command::read(segment.ok()?))
            .collect::<Option<Vec<_>>>()?;
        (!commands.is_empty() && commands.len() <= MAX_COMMANDS).then_some(Self::Path(commands))
    }

    pub(crate) fn points(text: &str) -> Option<Self> {
        let points = NumberListParser::from(text)
            .take(2 * MAX_POINTS + 1)
            .map(|part| {
                part.ok()
                    .filter(|&value| crate::values::valid_number(value))
            })
            .collect::<Option<Vec<_>>>()?;
        (points.len() >= 2 && points.len() <= 2 * MAX_POINTS && points.len() % 2 == 0)
            .then_some(Self::Points(points))
    }

    pub(crate) fn blend(&self, to: &Self, fraction: f64) -> Option<Self> {
        let interpolate = |left: f64, right: f64| left + (right - left) * fraction;
        match (self, to) {
            (Self::Points(left), Self::Points(right)) if left.len() == right.len() => {
                Some(Self::Points(
                    left.iter()
                        .zip(right)
                        .map(|(&a, &b)| interpolate(a, b))
                        .collect(),
                ))
            }
            (Self::Path(left), Self::Path(right)) if left.len() == right.len() => left
                .iter()
                .zip(right)
                .map(|(a, b)| a.blend(b, fraction, interpolate))
                .collect::<Option<Vec<_>>>()
                .map(Self::Path),
            _ => None,
        }
    }

    pub(crate) fn text(&self) -> String {
        let mut text = String::new();
        match self {
            Self::Path(commands) => {
                for command in commands {
                    let _ = write!(text, "{}", char::from(command.code));
                    append_numbers(&mut text, &command.values[..command.length]);
                }
            }
            Self::Points(points) => append_numbers(&mut text, points),
        }
        text
    }
}

fn append_numbers(text: &mut String, values: &[f64]) {
    for value in values {
        let _ = write!(text, " {value}");
    }
}

#[derive(Clone)]
pub(crate) struct Command {
    code: u8,
    length: usize,
    values: [f64; 7],
}

impl Command {
    fn read(segment: PathSegment) -> Option<Self> {
        use PathSegment::*;
        let code = segment.command();
        let values: &[f64] = match segment {
            MoveTo { x, y, .. } | LineTo { x, y, .. } | SmoothQuadratic { x, y, .. } => &[x, y],
            HorizontalLineTo { x, .. } => &[x],
            VerticalLineTo { y, .. } => &[y],
            CurveTo {
                x1,
                y1,
                x2,
                y2,
                x,
                y,
                ..
            } => &[x1, y1, x2, y2, x, y],
            SmoothCurveTo { x2, y2, x, y, .. } => &[x2, y2, x, y],
            Quadratic { x1, y1, x, y, .. } => &[x1, y1, x, y],
            EllipticalArc {
                rx,
                ry,
                x_axis_rotation,
                large_arc,
                sweep,
                x,
                y,
                ..
            } => &[
                rx,
                ry,
                x_axis_rotation,
                f64::from(u8::from(large_arc)),
                f64::from(u8::from(sweep)),
                x,
                y,
            ],
            ClosePath { .. } => &[],
        };
        if !values.iter().copied().all(crate::values::valid_number) {
            return None;
        }
        let mut command = Self {
            code,
            length: values.len(),
            values: [0.0; 7],
        };
        command.values[..values.len()].copy_from_slice(values);
        Some(command)
    }

    fn blend(
        &self,
        to: &Self,
        fraction: f64,
        interpolate: impl Fn(f64, f64) -> f64,
    ) -> Option<Self> {
        if self.code != to.code {
            return None;
        }
        let mut result = self.clone();
        for (index, number) in result.values.iter_mut().enumerate().take(self.length) {
            *number = if matches!(self.code, b'A' | b'a') && matches!(index, 3 | 4) {
                // Arc flags are discrete operands. Keep the sampled path grammar valid.
                if fraction < 0.5 {
                    self.values[index]
                } else {
                    to.values[index]
                }
            } else {
                interpolate(self.values[index], to.values[index])
            };
        }
        Some(result)
    }
}
