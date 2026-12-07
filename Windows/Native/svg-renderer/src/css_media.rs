pub(crate) const MAX_DEPTH: usize = 8;
const MAX_QUERY_BYTES: usize = 512;

#[derive(Clone, Copy, Default)]
pub(crate) struct MediaPreferences {
    dark: bool,
    reduced_motion: bool,
    pub(crate) viewport: Option<Viewport>,
}

impl MediaPreferences {
    pub(crate) fn from_flags(flags: u32) -> Self {
        Self {
            dark: flags & 1 != 0,
            reduced_motion: flags & 2 != 0,
            viewport: None,
        }
    }

    pub(crate) fn with_viewport(self, viewport: Option<Viewport>) -> Self {
        Self { viewport, ..self }
    }

    pub(crate) fn matches(self, query: &str) -> bool {
        if query.len() > MAX_QUERY_BYTES {
            return false;
        }
        let mut start = 0;
        for (end, _) in top_level(query).filter(|&(_, ch)| ch == ',') {
            if self.query(query[start..end].trim()) == Some(Match::Yes) {
                return true;
            }
            start = end + 1;
        }
        self.query(query[start..].trim()) == Some(Match::Yes)
    }

    fn query(self, input: &str) -> Option<Match> {
        let (first, rest) = keyword(input);
        let not = first.eq_ignore_ascii_case("not");
        if input.starts_with('(') || (not && rest.starts_with('(')) {
            return self.condition(input, 0, true);
        }
        let (kind, condition) = if not || first.eq_ignore_ascii_case("only") {
            keyword(rest)
        } else {
            (first, rest)
        };
        let matched = if kind.eq_ignore_ascii_case("all") || kind.eq_ignore_ascii_case("screen") {
            Match::Yes
        } else if kind.eq_ignore_ascii_case("print") || kind.eq_ignore_ascii_case("speech") {
            Match::No
        } else {
            Match::Unknown
        };
        let matched = if condition.is_empty() {
            matched
        } else {
            let (connector, expression) = keyword(condition);
            if !connector.eq_ignore_ascii_case("and") {
                return None;
            }
            matched.and(self.condition(expression, 0, false)?)
        };
        Some(if not { matched.negate() } else { matched })
    }

    fn condition(self, input: &str, depth: usize, allow_or: bool) -> Option<Match> {
        if depth == MAX_DEPTH {
            return None;
        }
        let (first, rest) = keyword(input);
        if first.eq_ignore_ascii_case("not") {
            let (matched, tail) = self.term(rest, depth)?;
            return tail.is_empty().then_some(matched.negate());
        }
        let (mut matched, mut tail) = self.term(input, depth)?;
        if tail.is_empty() {
            return Some(matched);
        }
        let (connector, _) = keyword(tail);
        let and = connector.eq_ignore_ascii_case("and");
        if !and && !(allow_or && connector.eq_ignore_ascii_case("or")) {
            return None;
        }
        while !tail.is_empty() {
            let (next, rest) = keyword(tail);
            if !next.eq_ignore_ascii_case(connector) {
                return None;
            }
            let (right, remaining) = self.term(rest, depth)?;
            matched = if and { matched.and(right) } else { matched.or(right) };
            tail = remaining;
        }
        Some(matched)
    }

    fn term(self, input: &str, depth: usize) -> Option<(Match, &str)> {
        if !input.starts_with('(') {
            return None;
        }
        let (end, _) = top_level(input).find(|&(_, ch)| ch == ')')?;
        let contents = input[1..end].trim();
        let (first, rest) = keyword(contents);
        let matched = if contents.starts_with('(')
            || (first.eq_ignore_ascii_case("not") && rest.starts_with('('))
        {
            self.condition(contents, depth + 1, true)?
        } else {
            self.feature(contents)
        };
        Some((matched, input[end + 1..].trim_start()))
    }

    fn feature(self, contents: &str) -> Match {
        let (name, value) = contents.split_once(':').map_or((contents, None), |(name, value)| {
            (name.trim_end(), Some(value.trim()))
        });
        if name.eq_ignore_ascii_case("prefers-color-scheme") {
            return match value {
                None => Match::Yes,
                Some(value) if value.eq_ignore_ascii_case("dark") => self.dark.into(),
                Some(value) if value.eq_ignore_ascii_case("light") => (!self.dark).into(),
                _ => Match::Unknown,
            };
        }
        if name.eq_ignore_ascii_case("prefers-reduced-motion") {
            return match value {
                None => self.reduced_motion.into(),
                Some(value) if value.eq_ignore_ascii_case("reduce") => self.reduced_motion.into(),
                Some(value) if value.eq_ignore_ascii_case("no-preference") => {
                    (!self.reduced_motion).into()
                }
                _ => Match::Unknown,
            };
        }
        self.viewport
            .and_then(|viewport| css_media_viewport::matches(contents, viewport))
            .map(Match::from)
            .unwrap_or(Match::Unknown)
    }
}

fn keyword(input: &str) -> (&str, &str) {
    let end = input
        .find(|ch: char| ch.is_ascii_whitespace() || ch == '(')
        .unwrap_or(input.len());
    (&input[..end], input[end..].trim_start())
}

fn top_level(input: &str) -> impl Iterator<Item = (usize, char)> + '_ {
    let mut depth = 0usize;
    let mut quote = None;
    input.char_indices().filter(move |&(_, ch)| {
        if let Some(delimiter) = quote {
            if ch == delimiter {
                quote = None;
            }
            return false;
        }
        match ch {
            '\'' | '"' => quote = Some(ch),
            '(' => depth += 1,
            ')' => depth = depth.saturating_sub(1),
            _ => {}
        }
        depth == 0 && quote.is_none()
    })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Match {
    Yes,
    No,
    // Unsupported features must not become applicable through negation.
    Unknown,
}

impl From<bool> for Match {
    fn from(value: bool) -> Self {
        if value { Self::Yes } else { Self::No }
    }
}

impl Match {
    fn negate(self) -> Self {
        match self {
            Self::Yes => Self::No,
            Self::No => Self::Yes,
            Self::Unknown => Self::Unknown,
        }
    }

    fn and(self, other: Self) -> Self {
        match (self, other) {
            (Self::No, _) | (_, Self::No) => Self::No,
            (Self::Yes, Self::Yes) => Self::Yes,
            _ => Self::Unknown,
        }
    }

    fn or(self, other: Self) -> Self {
        match (self, other) {
            (Self::Yes, _) | (_, Self::Yes) => Self::Yes,
            (Self::No, Self::No) => Self::No,
            _ => Self::Unknown,
        }
    }
}
use crate::css_media_viewport;
use crate::svg_viewport::Viewport;

