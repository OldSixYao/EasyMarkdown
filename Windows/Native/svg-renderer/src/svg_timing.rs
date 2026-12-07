use crate::timeline::finite_cycles;
use crate::timing::{Direction, Timing, clock_ms};
use roxmltree::Node;
use std::collections::{BTreeSet, HashMap};

const MAX_EVENTS: usize = 16;

pub(crate) fn resolve(nodes: &[Node<'_, '_>]) -> Vec<Vec<Timing>> {
    let ids = nodes
        .iter()
        .enumerate()
        .filter_map(|(index, node)| Some((node.attribute("id")?, index)))
        .collect();
    let states = nodes.iter().map(|_| State::New).collect();
    let mut resolver = Resolver { nodes, ids, states };
    (0..nodes.len())
        .map(|index| {
            resolver
                .track(index)
                .into_iter()
                .map(|interval| interval.timing)
                .collect()
        })
        .collect()
}

#[derive(Clone, Copy)]
struct Interval {
    timing: Timing,
    persistent: bool,
}

#[derive(Clone, Copy)]
enum Boundary {
    Begin,
    End,
    Repeat(u32),
}

impl Interval {
    fn end(self) -> Option<i32> {
        if self.persistent {
            self.timing.stop
        } else {
            self.timing.active_end()
        }
    }

    fn at(self, boundary: Boundary) -> Option<i32> {
        match boundary {
            Boundary::Begin => Some(self.timing.begin),
            Boundary::End => self.end(),
            Boundary::Repeat(iteration) if !self.persistent => {
                let duration = i64::from(self.timing.duration).checked_mul(i64::from(iteration))?;
                let repeat =
                    i32::try_from(i64::from(self.timing.begin).checked_add(duration)?).ok()?;
                self.end().is_none_or(|end| repeat < end).then_some(repeat)
            }
            Boundary::Repeat(_) => None,
        }
    }
}

enum State {
    New,
    Visiting,
    Ready(Vec<Interval>),
}

struct Resolver<'a, 'doc, 'input> {
    nodes: &'a [Node<'doc, 'input>],
    ids: HashMap<&'doc str, usize>,
    states: Vec<State>,
}

impl Resolver<'_, '_, '_> {
    fn track(&mut self, index: usize) -> Vec<Interval> {
        match &self.states[index] {
            State::Ready(intervals) => return intervals.clone(),
            State::Visiting => return Vec::new(),
            State::New => self.states[index] = State::Visiting,
        }
        let node = self.nodes[index];
        let intervals = self.resolve_node(node).unwrap_or_default();
        self.states[index] = State::Ready(intervals.clone());
        intervals
    }

    fn resolve_node(&mut self, node: Node<'_, '_>) -> Option<Vec<Interval>> {
        let settings = Settings::read(node)?;
        let begins = self.events(node.attribute("begin").unwrap_or("0"))?;
        let ends = self.events(node.attribute("end").unwrap_or("indefinite"))?;
        let mut intervals: Vec<Interval> = Vec::new();
        for begin in begins {
            if let Some(previous) = intervals.last_mut() {
                if matches!(settings.restart, Restart::Never) {
                    break;
                }
                if previous.end().is_none_or(|end| end > begin) {
                    if matches!(settings.restart, Restart::WhenInactive) {
                        continue;
                    }
                    previous.timing.stop = Some(begin);
                    previous.timing.after = settings.hold;
                    if previous.persistent {
                        previous.timing.cycles = None;
                    }
                }
            }
            let end = ends.range(begin..).next().copied();
            intervals.push(settings.interval(begin, end));
        }
        Some(intervals)
    }

    fn events(&mut self, spec: &str) -> Option<BTreeSet<i32>> {
        let mut times = BTreeSet::new();
        for (index, event) in spec.split(';').enumerate() {
            if index == MAX_EVENTS {
                return None;
            }
            if let Some(offset) = svg_clock(event) {
                times.insert(offset);
            } else if let Some((target, boundary, offset)) = syncbase(event)
                && let Some(&index) = self.ids.get(target)
            {
                for interval in self.track(index) {
                    if let Some(moment) = interval
                        .at(boundary)
                        .and_then(|time| time.checked_add(offset))
                    {
                        times.insert(moment);
                    }
                }
            }
            if times.len() > MAX_EVENTS {
                return None;
            }
        }
        Some(times)
    }
}

fn syncbase(event: &str) -> Option<(&str, Boundary, i32)> {
    let event = event.trim();
    for (word, boundary) in [(".begin", Boundary::Begin), (".end", Boundary::End)] {
        if let Some((name, following)) = event.rsplit_once(word)
            && let Some(offset) = boundary_offset(following)
        {
            return Some((name, boundary, offset));
        }
    }
    let (name, repeat) = event.rsplit_once(".repeat(")?;
    let (number, following) = repeat.split_once(')')?;
    let number = number.trim().parse::<u32>().ok().filter(|&n| n > 0)?;
    Some((name, Boundary::Repeat(number), boundary_offset(following)?))
}

fn boundary_offset(source: &str) -> Option<i32> {
    let source = source.trim();
    if source.is_empty() {
        Some(0)
    } else if source.starts_with(['+', '-']) {
        svg_clock(source)
    } else {
        None
    }
}

#[derive(Clone, Copy)]
enum Restart {
    Always,
    WhenInactive,
    Never,
}

struct Settings {
    duration: u32,
    cycles: Option<f64>,
    repeat_duration: Option<i32>,
    hold: bool,
    persistent: bool,
    restart: Restart,
}

impl Settings {
    fn read(node: Node<'_, '_>) -> Option<Self> {
        let persistent =
            node.has_tag_name("set") && matches!(node.attribute("dur"), None | Some("indefinite"));
        let duration = if persistent {
            1
        } else {
            u32::try_from(svg_clock(node.attribute("dur")?)?)
                .ok()?
                .max(1)
        };
        let repeat = node.attribute("repeatDur").map(str::trim);
        let repeat_duration = match repeat {
            None | Some("indefinite") => None,
            Some(raw) => Some(svg_clock(raw).filter(|&time| time >= 0)?),
        };
        let cycles = match node.attribute("repeatCount").map(str::trim) {
            Some("indefinite") => None,
            Some(raw) => Some(finite_cycles(raw)?),
            None if repeat.is_some() => None,
            None => Some(1.0),
        };
        let restart = match node.attribute("restart").unwrap_or("always").trim() {
            "always" => Restart::Always,
            "whenNotActive" => Restart::WhenInactive,
            "never" => Restart::Never,
            _ => return None,
        };
        Some(Self {
            duration,
            cycles,
            repeat_duration,
            persistent,
            restart,
            hold: node.attribute("fill") == Some("freeze"),
        })
    }

    fn interval(&self, begin: i32, end: Option<i32>) -> Interval {
        let local_limit = self
            .repeat_duration
            .map(|duration| begin.saturating_add(duration));
        let stop = match (local_limit, end) {
            (Some(left), Some(right)) => Some(left.min(right)),
            _ => local_limit.or(end),
        };
        let cycles = if self.persistent {
            stop.is_none().then_some(1.0)
        } else {
            self.cycles
        };
        let after = self.hold || (self.persistent && stop.is_none());
        Interval {
            persistent: self.persistent,
            timing: Timing {
                begin,
                duration: self.duration,
                cycles,
                stop,
                direction: Direction::Normal,
                before: false,
                after,
                paused: false,
            },
        }
    }
}

fn svg_clock(value: &str) -> Option<i32> {
    let value = value.trim();
    let (sign, body) = match value.as_bytes().first()? {
        b'+' => (1, value[1..].trim_start()),
        b'-' => (-1, value[1..].trim_start()),
        _ => (1, value),
    };
    let duration = if body.contains(':') {
        let (prefix, seconds) = body.rsplit_once(':')?;
        let (hours, minutes) = prefix.split_once(':').unwrap_or(("0", prefix));
        let hours = hours.parse::<u32>().ok()?;
        let minutes = minutes
            .parse::<u32>()
            .ok()
            .filter(|&minutes| minutes < 60)?;
        let seconds = seconds
            .parse::<f64>()
            .ok()
            .filter(|seconds| (0.0..60.0).contains(seconds))?;
        let millis = (f64::from(hours) * 3600.0 + f64::from(minutes) * 60.0 + seconds) * 1_000.0;
        (millis <= 3_600_000.0).then_some(millis.round() as i32)?
    } else if let Some(hours) = body.strip_suffix('h') {
        let hours = hours
            .parse::<f64>()
            .ok()
            .filter(|value| (0.0..=1.0).contains(value))?;
        (hours * 3_600_000.0).round() as i32
    } else {
        clock_ms(body).filter(|&value| value >= 0)?
    };
    Some(sign * duration)
}
