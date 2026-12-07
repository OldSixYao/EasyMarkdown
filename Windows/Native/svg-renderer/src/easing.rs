#[derive(Clone, Copy, Default)]
pub(crate) enum Easing {
    #[default]
    Linear,
    Bezier([f64; 4]),
    Steps(u16, StepPosition),
}

#[derive(Clone, Copy)]
pub(crate) enum StepPosition {
    Start,
    End,
    None,
    Both,
}

impl Easing {
    pub(crate) fn steps_count(self) -> Option<u16> {
        match self {
            Self::Steps(count, _) => Some(count),
            _ => None,
        }
    }

    pub(crate) fn read(text: &str) -> Option<Self> {
        Some(match text {
            "linear" => Self::Linear,
            "ease" => Self::Bezier([0.25, 0.1, 0.25, 1.0]),
            "ease-in" => Self::Bezier([0.42, 0.0, 1.0, 1.0]),
            "ease-out" => Self::Bezier([0.0, 0.0, 0.58, 1.0]),
            "ease-in-out" => Self::Bezier([0.42, 0.0, 0.58, 1.0]),
            "step-start" => Self::Steps(1, StepPosition::Start),
            "step-end" => Self::Steps(1, StepPosition::End),
            function => {
                let (name, values) = function.strip_suffix(')')?.split_once('(')?;
                let values: Vec<_> = values.split(',').map(str::trim).collect();
                match (name, values.as_slice()) {
                    ("cubic-bezier", [x1, y1, x2, y2]) => Self::bezier([
                        x1.parse().ok()?,
                        y1.parse().ok()?,
                        x2.parse().ok()?,
                        y2.parse().ok()?,
                    ])?,
                    ("steps", [n]) => Self::steps(n, "end")?,
                    ("steps", [n, position]) => Self::steps(n, position)?,
                    _ => return None,
                }
            }
        })
    }

    pub(crate) fn bezier(values: [f64; 4]) -> Option<Self> {
        let [x1, y1, x2, y2] = values;
        ((0.0..=1.0).contains(&x1)
            && (0.0..=1.0).contains(&x2)
            && (-10.0..=10.0).contains(&y1)
            && (-10.0..=10.0).contains(&y2))
        .then_some(Self::Bezier(values))
    }

    fn steps(n: &str, position: &str) -> Option<Self> {
        let count = n.parse::<u16>().ok().filter(|n| (1..=300).contains(n))?;
        let position = match position {
            "start" | "jump-start" => StepPosition::Start,
            "end" | "jump-end" => StepPosition::End,
            "jump-none" if count > 1 => StepPosition::None,
            "jump-both" => StepPosition::Both,
            _ => return None,
        };
        Some(Self::Steps(count, position))
    }

    pub(crate) fn apply(self, progress: f64) -> f64 {
        self.apply_with_step_boundary(progress, false)
    }

    pub(crate) fn apply_with_step_boundary(self, progress: f64, before: bool) -> f64 {
        match self {
            Self::Linear => progress,
            Self::Bezier([x1, y1, x2, y2]) => {
                if progress == 0.0 || progress == 1.0 {
                    return progress;
                }
                let (mut low, mut high) = (0.0, 1.0);
                for _ in 0..18 {
                    let mid = (low + high) * 0.5;
                    if cubic(mid, x1, x2) < progress {
                        low = mid;
                    } else {
                        high = mid;
                    }
                }
                cubic((low + high) * 0.5, y1, y2)
            }
            Self::Steps(count, position) => {
                let count = f64::from(count);
                let scaled = snap_integer(progress * count);
                let offset = matches!(position, StepPosition::Start | StepPosition::Both);
                let mut step = scaled.floor() + f64::from(u8::from(offset));
                if before && scaled.fract() == 0.0 { step -= 1.0; }
                let jumps = match position {
                    StepPosition::None => count - 1.0,
                    StepPosition::Both => count + 1.0,
                    _ => count,
                };
                step.clamp(0.0, jumps) / jumps
            }
        }
    }
}

pub(crate) fn snap_integer(value: f64) -> f64 {
    let rounded = value.round();
    if (value - rounded).abs() <= 4.0 * f64::EPSILON * value.abs().max(1.0) {
        rounded
    } else {
        value
    }
}

fn cubic(t: f64, first: f64, second: f64) -> f64 {
    let u = 1.0 - t;
    3.0 * u * u * t * first + 3.0 * u * t * t * second + t * t * t
}
