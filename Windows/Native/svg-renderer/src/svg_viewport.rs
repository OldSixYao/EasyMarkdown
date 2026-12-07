use crate::css_media_viewport::{INITIAL_FONT_SIZE, length_in_pixels};
use svgtypes::ViewBox;

#[derive(Clone, Copy, PartialEq)]
pub(crate) struct Viewport {
    pub(crate) width: f32,
    pub(crate) height: f32,
}

impl Viewport {
    pub(crate) fn new(width: f32, height: f32) -> Option<Self> {
        ((0.001..=16_384.0).contains(&width)
            && (0.001..=16_384.0).contains(&height)
            && width.ceil() * height.ceil() <= 12_000_000.0)
            .then_some(Self { width, height })
    }

    pub(crate) fn intrinsic(
        width: Option<&str>,
        height: Option<&str>,
        view_box: Option<&str>,
        font_size: Option<&str>,
    ) -> Option<Self> {
        const DEFAULT_WIDTH: f64 = 300.0;
        const DEFAULT_HEIGHT: f64 = 150.0;
        let view_box = view_box.and_then(|value| value.parse::<ViewBox>().ok());
        let font = font_size.and_then(root_font_size).unwrap_or(INITIAL_FONT_SIZE);
        let width = width.and_then(|value| length_in_pixels(value, true, font));
        let height = height.and_then(|value| length_in_pixels(value, true, font));
        let (width, height) = match (width, height, view_box) {
            (Some(width), None, Some(view)) => (width, width * view.h / view.w),
            (None, Some(height), Some(view)) => (height * view.w / view.h, height),
            (None, None, Some(view)) => (
                DEFAULT_WIDTH.min(DEFAULT_HEIGHT * view.w / view.h),
                DEFAULT_HEIGHT.min(DEFAULT_WIDTH * view.h / view.w),
            ),
            (width, height, _) => (width.unwrap_or(DEFAULT_WIDTH), height.unwrap_or(DEFAULT_HEIGHT)),
        };
        Self::new(width as f32, height as f32)
    }
}

fn root_font_size(value: &str) -> Option<f64> {
    let trimmed = value.trim();
    if let Some(percent) = trimmed.strip_suffix('%') {
        let size = percent.parse::<f64>().ok()? * INITIAL_FONT_SIZE / 100.0;
        return (size.is_finite() && size >= 0.0).then_some(size);
    }
    let factor = match trimmed {
        "xx-small" => -3,
        "x-small" => -2,
        "small" | "smaller" => -1,
        "large" | "larger" => 1,
        "x-large" => 2,
        "xx-large" => 3,
        _ => return length_in_pixels(trimmed, true, INITIAL_FONT_SIZE),
    };
    Some(INITIAL_FONT_SIZE * 1.2_f64.powi(factor))
}
