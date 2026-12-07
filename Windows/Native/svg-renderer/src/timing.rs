use crate::easing::snap_integer;

const ACCUMULATION_PREFIX_MS: u32 = 8_000;
const MAX_PLAYBACK_MS: u32 = 3_600_000;
pub(crate) const FRAME_MS: u32 = 40;
const MAX_SAMPLES: usize = 300;
const MAX_TRANSITION_CANDIDATES: usize = 65_536;

#[derive(Clone, Copy, Default)]
pub(crate) enum Direction {
    #[default]
    Normal,
    Reverse,
    Alternate,
    AlternateReverse,
}

impl Direction {
    fn period_multiplier(self) -> u32 {
        match self {
            Self::Alternate | Self::AlternateReverse => 2,
            _ => 1,
        }
    }

    fn reversed(self, iteration: u32) -> bool {
        match self {
            Self::Normal => false,
            Self::Reverse => true,
            Self::Alternate => iteration % 2 != 0,
            Self::AlternateReverse => iteration % 2 == 0,
        }
    }

    fn progress(self, iteration: u32, fraction: f64) -> f64 {
        if self.reversed(iteration) { 1.0 - fraction } else { fraction }
    }
}

#[derive(Clone, Copy)]
pub(crate) struct Timing {
    pub(crate) begin: i32,
    pub(crate) duration: u32,
    pub(crate) cycles: Option<f64>,
    pub(crate) stop: Option<i32>,
    pub(crate) direction: Direction,
    pub(crate) before: bool,
    pub(crate) after: bool,
    pub(crate) paused: bool,
}

#[derive(Clone, Copy)]
pub(crate) struct Sample {
    pub(crate) iteration: u32,
    pub(crate) fraction: f64,
    pub(crate) before_step: bool,
}

impl Timing {
    fn repeating(self) -> bool {
        !self.paused && self.duration != 0 && self.cycles.is_none() && self.stop.is_none()
    }

    pub(crate) fn active_end(self) -> Option<i32> {
        let natural = self.cycles.map(|count| {
            self.begin
                .saturating_add((f64::from(self.duration) * count).ceil() as i32)
        });
        match (natural, self.stop) {
            (Some(natural), Some(stop)) => Some(natural.min(stop)),
            _ => natural.or(self.stop),
        }
    }

    fn changing_range(self, playback_duration: u32) -> Option<(u32, u32)> {
        let start = self.begin.max(0) as u32;
        let end = self.active_end().map_or(playback_duration, |time| time.max(0) as u32)
            .min(playback_duration);
        (!self.paused && self.duration != 0 && end > start).then_some((start, end))
    }

    pub(crate) fn discrete_transitions(self, position: f64, duration: u32) -> impl Iterator<Item = u32> {
        let limit = self.changing_range(duration).map_or(0, |(_, end)| i64::from(end));
        let cycle = self.duration.max(1);
        let stride = cycle * self.direction.period_multiplier();
        let forward = (snap_integer(position * f64::from(cycle)).ceil() as u32).min(cycle);
        // In reverse the old step is still visible at its threshold.
        let reversed = cycle - forward + 1;
        (0..self.direction.period_multiplier()).flat_map(move |iteration| {
            let offset = if self.direction.reversed(iteration) { reversed } else { forward };
            let first = i64::from(self.begin) + i64::from(iteration * cycle + offset);
            let start = if first < 0 { first.rem_euclid(i64::from(stride)) } else { first };
            let end = if offset > cycle { 0 } else { limit };
            (start..end).step_by(stride as usize).map(|time| time as u32)
        })
    }

    pub(crate) fn repeat_transitions(self, duration: u32) -> impl Iterator<Item = u32> {
        let end = self.changing_range(duration).map_or(0, |(_, end)| i64::from(end));
        let step = i64::from(self.duration.max(1));
        let start = i64::from(self.begin) + step;
        let start = if start < 0 { start.rem_euclid(step) } else { start };
        (start..end).step_by(step as usize).map(|time| time as u32)
    }

    pub(crate) fn sample(self, time: u32) -> Option<Sample> {
        let time = if self.paused { 0 } else { i64::from(time) };
        let elapsed = time - i64::from(self.begin);
        if elapsed < 0 {
            return self.before.then(|| self.held_sample(0, 0.0, true));
        }
        let duration = f64::from(self.duration.max(1));
        let limited = self.stop.map_or(f64::INFINITY, |stop| {
            (i64::from(stop) - i64::from(self.begin)) as f64 / duration
        });
        let cycles = self.cycles.unwrap_or(f64::INFINITY).min(limited);
        let progress = elapsed as f64 / duration;
        if self.duration == 0 || progress >= cycles {
            if !self.after {
                return None;
            }
            let end = if cycles.is_finite() { cycles } else { 1.0 };
            let last = (end.ceil() as u32).saturating_sub(1);
            return Some(self.held_sample(
                last,
                if end > 0.0 {
                    end - f64::from(last)
                } else {
                    0.0
                }, false,
            ));
        }
        let duration_ms = i64::from(self.duration);
        let iteration = (elapsed / duration_ms) as u32;
        let within_iteration = elapsed % duration_ms;
        let position = if self.direction.reversed(iteration) { duration_ms - within_iteration } else { within_iteration };
        Some(Sample { iteration, fraction: position as f64 / duration, before_step: false })
    }

    fn held_sample(self, iteration: u32, fraction: f64, before: bool) -> Sample {
        Sample {
            iteration,
            fraction: self.direction.progress(iteration, fraction),
            before_step: before != self.direction.reversed(iteration),
        }
    }
}

pub(crate) struct Playback {
    pub(crate) times: Vec<u32>,
    pub(crate) duration: u32,
    pub(crate) loop_start: Option<u32>,
}

impl Playback {
    pub(crate) fn plan(tracks: impl Iterator<Item = Timing>, prefix_only: bool) -> Option<Self> {
        let mut steady = 0;
        let mut period = 0;
        let mut times = vec![0];
        for time in tracks.filter(|time| !time.paused) {
            let begin = time.begin.max(0) as u32;
            let end = time.active_end().unwrap_or(time.begin).max(0) as u32;
            steady = steady.max(end);
            times.extend([begin, end]);
            if prefix_only {
                continue;
            }
            if time.repeating() {
                let cycle = time
                    .duration
                    .checked_mul(time.direction.period_multiplier())?;
                period = if period == 0 {
                    cycle
                } else {
                    (period / gcd(period, cycle)).checked_mul(cycle)?
                };
            }
            if steady.checked_add(period)? > MAX_PLAYBACK_MS {
                return None;
            }
        }

        if prefix_only {
            return Some(Self {
                times,
                duration: ACCUMULATION_PREFIX_MS + FRAME_MS,
                loop_start: None,
            });
        }
        let end = steady + period;
        if end == 0 {
            return None;
        }
        Some(Self {
            times,
            duration: if period == 0 { end + FRAME_MS } else { end },
            loop_start: (period != 0).then_some(steady),
        })
    }

    pub(crate) fn sample(&mut self, vectors: impl Iterator<Item = Timing>, transitions: impl Iterator<Item = Option<u32>>) -> Option<()> {
        let mut times = BTreeSet::new();
        for (index, candidate) in self
            .times
            .iter()
            .copied()
            .chain(self.loop_start)
            .map(Some)
            .chain(transitions)
            .enumerate()
        {
            if index >= MAX_TRANSITION_CANDIDATES { return None; }
            if let Some(time) = candidate.filter(|&time| time < self.duration) {
                times.insert(time);
            }
            if times.len() > MAX_SAMPLES {
                return None;
            }
        }
        let ranges = changing_ranges(vectors, self.duration);
        let available = MAX_SAMPLES - times.len();
        let step = sample_interval(&ranges, available, self.duration);
        for (start, end) in ranges {
            let first_tick = (start / step + 1) * step;
            times.extend((first_tick..end).step_by(step as usize));
        }
        self.times = times.into_iter().collect();
        Some(())
    }
}

fn changing_ranges(tracks: impl Iterator<Item = Timing>, duration: u32) -> Vec<(u32, u32)> {
    let mut ranges: Vec<_> = tracks.filter_map(|timing| timing.changing_range(duration)).collect();
    ranges.sort_unstable();
    let mut merged: Vec<(u32, u32)> = Vec::new();
    for (start, end) in ranges {
        if let Some(previous) = merged.last_mut().filter(|previous| start <= previous.1) {
            previous.1 = previous.1.max(end);
        } else {
            merged.push((start, end));
        }
    }
    merged
}

fn sample_interval(ranges: &[(u32, u32)], available: usize, duration: u32) -> u32 {
    // Anchor samples to one clock so moving in and out of overlapping tracks does not shift their phase.
    let mut step = FRAME_MS;
    while step < duration {
        let count: u32 = ranges.iter().map(|&(start, end)| (end - 1) / step - start / step).sum();
        if count as usize <= available {
            break;
        }
        step *= 2;
    }
    step
}

pub(crate) fn clock_ms(value: &str) -> Option<i32> {
    let value = value.trim();
    let (number, factor) = if let Some(ms) = value.strip_suffix("ms") {
        (ms, 1.0)
    } else if let Some(minutes) = value.strip_suffix("min") {
        (minutes, 60_000.0)
    } else {
        (value.strip_suffix('s').unwrap_or(value), 1_000.0)
    };
    let ms = number.parse::<f64>().ok()? * factor;
    (-3_600_000.0..=3_600_000.0)
        .contains(&ms)
        .then_some(ms.round() as i32)
}

fn gcd(mut a: u32, mut b: u32) -> u32 {
    while b != 0 {
        (a, b) = (b, a % b);
    }
    a
}
use std::collections::BTreeSet;
