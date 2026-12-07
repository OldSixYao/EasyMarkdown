use crate::easing::Easing;
use crate::timeline::{MAX_VALUES, key_times, spline_easing};
use crate::values::valid_number;
use kurbo::{BezPath, Line, ParamCurve, ParamCurveArclen, PathSeg, Point};
use roxmltree::Node;
use svgtypes::{NumberListParser, SimplePathSegment, SimplifyingPathParser, TransformListParser};

const XLINK: &str = "http://www.w3.org/1999/xlink";
const MAX_SEGMENTS: usize = 128;
const PRECISION: f64 = 0.002;

pub(crate) struct Motion<'a> {
    segments: Vec<Segment>,
    length: f64,
    angle: Angle,
    transform: &'a str,
    pacing: Pacing,
}

struct Segment {
    curve: PathSeg,
    start: f64,
    length: f64,
}

enum Angle {
    Fixed(f64),
    Tangent(f64),
}

enum Pacing {
    ConstantSpeed,
    Keyframes { timing: Vec<MotionKey>, discrete: bool },
}

struct MotionKey {
    time: f64,
    distance: f64,
    easing: Easing,
}

impl Pacing {
    fn read(node: Node<'_, '_>, segments: &[Segment], length: f64) -> Option<Self> {
        let mode = node.attribute("calcMode").unwrap_or("paced");
        if mode == "paced" {
            return Some(Self::ConstantSpeed);
        }
        if !matches!(mode, "linear" | "discrete" | "spline") {
            return None;
        }
        let positions: Vec<f64> = if let Some(points) = node.attribute("keyPoints") {
            node.attribute("keyTimes")?;
            points.split(';').take(MAX_VALUES + 1)
                .map(|point| point.trim().parse::<f64>().ok().filter(|n| (0.0..=1.0).contains(n)))
                .collect::<Option<Vec<_>>>()?
                .into_iter().map(|point| point * length).collect()
        } else {
            std::iter::once(0.0).chain(segments.iter().map(|segment| segment.start + segment.length)).collect()
        };
        if !(2..=MAX_VALUES).contains(&positions.len()) {
            return None;
        }
        let discrete = mode == "discrete";
        let times = key_times(node, positions.len(), discrete)?;
        let curves = if mode == "spline" { spline_easing(node, positions.len())? } else { Vec::new() };
        let timing = times.into_iter().zip(positions).enumerate().map(|(index, (time, distance))| MotionKey {
            time, distance, easing: curves.get(index).copied().unwrap_or_default(),
        }).collect();
        Some(Self::Keyframes { timing, discrete })
    }

    fn distance(&self, progress: f64, length: f64) -> f64 {
        let Self::Keyframes { timing, discrete } = self else { return progress * length };
        let index = timing.partition_point(|key| key.time <= progress).saturating_sub(1);
        let from = &timing[index];
        let Some(to) = timing.get(index + 1).filter(|_| !discrete) else { return from.distance };
        let progress = from.easing.apply((progress - from.time) / (to.time - from.time));
        from.distance + (to.distance - from.distance) * progress
    }
}

impl<'a> Motion<'a> {
    pub(crate) fn read(node: Node<'a, '_>, transform: &'a str) -> Option<Self> {
        if transform.len() > 1024 || !TransformListParser::from(transform).all(|item| item.is_ok())
        {
            return None;
        }
        let path = motion_path(node)?;
        let mut length = 0.0;
        let mut segments = Vec::new();
        for curve in path.segments() {
            let distance = curve.arclen(PRECISION);
            if !distance.is_finite() {
                return None;
            }
            segments.push(Segment { curve, start: length, length: distance });
            length += distance;
        }
        let angle = match node.attribute("rotate").unwrap_or("0").trim() {
            "auto" => Angle::Tangent(0.0),
            "auto-reverse" => Angle::Tangent(180.0),
            number => Angle::Fixed(
                number
                    .parse::<f64>()
                    .ok()
                    .filter(|v| (-36_000.0..=36_000.0).contains(v))?,
            ),
        };
        if segments.is_empty() {
            let point = path.elements().first()?.end_point()?;
            segments.push(Segment { curve: PathSeg::Line(Line::new(point, point)), start: 0.0, length: 0.0 });
        }
        let pacing = Pacing::read(node, &segments, length)?;
        Some(Self {
            segments,
            length,
            angle,
            transform,
            pacing,
        })
    }

    pub(crate) fn sample(&self, progress: f64) -> String {
        let distance = self.pacing.distance(progress, self.length).clamp(0.0, self.length);
        let index = self
            .segments
            .partition_point(|segment| segment.start + segment.length < distance);
        let segment = &self.segments[index.min(self.segments.len() - 1)];
        let fraction = if segment.length > 0.0 {
            segment.curve.inv_arclen((distance - segment.start).clamp(0.0, segment.length), PRECISION)
        } else {
            0.0
        };
        let position = segment.curve.eval(fraction);
        let angle = match self.angle {
            Angle::Fixed(angle) => angle,
            Angle::Tangent(offset) => {
                let before = segment.curve.eval((fraction - 0.001).max(0.0));
                let after = segment.curve.eval((fraction + 0.001).min(1.0));
                let tangent = after - before;
                tangent.y.atan2(tangent.x).to_degrees() + offset
            }
        };
        format!(
            "translate({:.5} {:.5}) rotate({angle:.5}) {}",
            position.x, position.y, self.transform
        )
    }

    pub(crate) fn discrete_positions(&self) -> impl Iterator<Item = f64> + '_ {
        let keys = match &self.pacing {
            Pacing::Keyframes { timing, discrete: true } => timing.as_slice(),
            _ => &[],
        };
        keys.iter().map(|key| key.time)
    }
}

fn motion_path(node: Node<'_, '_>) -> Option<BezPath> {
    if let Some(path) = node.children().find(|child| child.has_tag_name("mpath")) {
        let id = path
            .attribute("href")
            .or_else(|| path.attribute((XLINK, "href")))?
            .trim()
            .strip_prefix('#')?;
        let data = node
            .document()
            .descendants()
            .find(|target| target.has_tag_name("path") && target.attribute("id") == Some(id))?
            .attribute("d")?;
        return parse_path(data);
    }
    if let Some(data) = node.attribute("path") {
        return parse_path(data);
    }
    coordinate_path(node)
}

fn coordinate_path(node: Node<'_, '_>) -> Option<BezPath> {
    let positions = if let Some(values) = node.attribute("values") {
        values.split(';').take(MAX_VALUES + 1).map(coordinates).collect::<Option<Vec<_>>>()?
    } else {
        let start = coordinates(node.attribute("from").unwrap_or("0 0"))?;
        let end = if let Some(to) = node.attribute("to") {
            coordinates(to)?
        } else {
            let delta = coordinates(node.attribute("by")?)?;
            let end = start + delta.to_vec2();
            if !valid_number(end.x) || !valid_number(end.y) { return None; }
            end
        };
        vec![start, end]
    };
    if !(2..=MAX_VALUES).contains(&positions.len()) {
        return None;
    }
    let mut path = BezPath::new();
    path.move_to(positions[0]);
    for &point in &positions[1..] {
        path.line_to(point);
    }
    Some(path)
}

fn coordinates(value: &str) -> Option<Point> {
    let numbers = NumberListParser::from(value).take(3).collect::<Result<Vec<_>, _>>().ok()?;
    let (x, y) = match numbers.as_slice() {
        [x] => (*x, 0.0),
        [x, y] => (*x, *y),
        _ => return None,
    };
    (valid_number(x) && valid_number(y)).then_some(Point::new(x, y))
}

fn parse_path(data: &str) -> Option<BezPath> {
    let mut path = BezPath::new();
    for (index, segment) in SimplifyingPathParser::from(data).enumerate() {
        if index == MAX_SEGMENTS {
            return None;
        }
        let point = |x, y| {
            ((-1_000_000.0..=1_000_000.0).contains(&x) && (-1_000_000.0..=1_000_000.0).contains(&y))
                .then_some((x, y))
        };
        match segment.ok()? {
            SimplePathSegment::MoveTo { x, y } => path.move_to(point(x, y)?),
            SimplePathSegment::LineTo { x, y } => path.line_to(point(x, y)?),
            SimplePathSegment::CurveTo {
                x1,
                y1,
                x2,
                y2,
                x,
                y,
            } => path.curve_to(point(x1, y1)?, point(x2, y2)?, point(x, y)?),
            SimplePathSegment::Quadratic { x1, y1, x, y } => {
                path.quad_to(point(x1, y1)?, point(x, y)?)
            }
            SimplePathSegment::ClosePath => path.close_path(),
        }
    }
    Some(path)
}
