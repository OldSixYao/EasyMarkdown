use crate::timing::{Direction, Timing};
use resvg::{tiny_skia, usvg::ImageKind};
use std::io::Cursor;
use std::sync::Arc;

pub(crate) const CACHE_BYTES: usize = 16 * 1024 * 1024;
const MAX_CYCLE_MS: u32 = 8_000;

pub(crate) struct Clip {
    frames: Vec<(u32, Arc<Vec<u8>>)>,
    duration: u32,
    plays: Option<u32>,
}

impl Clip {
    pub(crate) fn timing(&self) -> Timing {
        Timing {
            begin: 0,
            duration: self.duration,
            cycles: self.plays.map(f64::from),
            stop: None,
            direction: Direction::Normal,
            before: false,
            after: true,
            paused: false,
        }
    }

    pub(crate) fn frame(&self, time: u32) -> Option<ImageKind> {
        let index = if self
            .plays
            .is_some_and(|plays| time >= self.duration.saturating_mul(plays))
        {
            self.frames.len() - 1
        } else {
            let elapsed = time % self.duration;
            self.frames
                .partition_point(|(start, _)| *start <= elapsed)
                .checked_sub(1)?
        };
        Some(ImageKind::PNG(Arc::clone(&self.frames[index].1)))
    }

    pub(crate) fn transitions(&self, end: u32) -> impl Iterator<Item = u32> + '_ {
        let active = self
            .plays
            .map_or(end, |count| end.min(self.duration.saturating_mul(count)));
        (0..active)
            .step_by(self.duration as usize)
            .flat_map(move |cycle| {
                self.frames
                    .iter()
                    .map(move |(start, _)| cycle + start)
                    .take_while(move |&time| time < end)
            })
    }
}

pub(crate) fn decode(
    image: &ImageKind,
    count: u32,
    available: &mut usize,
    active: &impl Fn() -> bool,
) -> Option<Clip> {
    let mut builder = Frames {
        bytes: *available,
        frames: Vec::new(),
        time: 0,
        maximum_time: MAX_CYCLE_MS,
        active,
    };
    let plays = match image {
        ImageKind::GIF(bytes) => decode_gif(bytes, count, &mut builder)?,
        ImageKind::WEBP(bytes) => decode_webp(bytes, count, &mut builder)?,
        ImageKind::PNG(bytes) => {
            let plays = decode_png(
                bytes,
                |_, _, frames| frames == count,
                active,
                |canvas, delay, _| builder.push(canvas, delay),
            )?;
            (plays != 0).then_some(plays)
        }
        _ => return None,
    };
    *available = builder.bytes;
    Some(Clip {
        frames: builder.frames,
        duration: builder.time,
        plays,
    })
}

pub(crate) fn gif_poster(
    bytes: &[u8],
    available: &mut usize,
    active: &impl Fn() -> bool,
) -> Option<ImageKind> {
    let mut builder = Frames {
        bytes: *available,
        frames: Vec::new(),
        time: 0,
        maximum_time: u32::MAX,
        active,
    };
    decode_gif(bytes, 1, &mut builder)?;
    *available = builder.bytes;
    builder.frames.pop().map(|(_, png)| ImageKind::PNG(png))
}

struct Frames<'a> {
    bytes: usize,
    frames: Vec<(u32, Arc<Vec<u8>>)>,
    time: u32,
    maximum_time: u32,
    active: &'a dyn Fn() -> bool,
}

impl Frames<'_> {
    fn push(&mut self, pixels: &tiny_skia::Pixmap, delay_ms: u32) -> Option<()> {
        let duration = if delay_ms < 20 { 100 } else { delay_ms };
        let end = self
            .time
            .checked_add(duration)
            .filter(|&end| end <= self.maximum_time)?;
        let png = pixels.encode_png().ok()?;
        self.bytes = self.bytes.checked_sub(png.len())?;
        self.frames.push((self.time, Arc::new(png)));
        self.time = end;
        Some(())
    }
}

fn decode_webp(bytes: &[u8], count: u32, frames: &mut Frames<'_>) -> Option<Option<u32>> {
    let mut decoder = image_webp::WebPDecoder::new(Cursor::new(bytes)).ok()?;
    let (width, height) = decoder.dimensions();
    if !decoder.is_animated() || decoder.num_frames() != count {
        return None;
    }
    let mut bytes = vec![0; decoder.output_buffer_size()?];
    let channels = if decoder.has_alpha() {
        Channels::Rgba
    } else {
        Channels::Rgb
    };
    for _ in 0..count {
        if !(frames.active)() {
            return None;
        }
        let delay = decoder.read_frame(&mut bytes).ok()?;
        frames.push(&pixmap(width, height, channels, &bytes)?, delay)?;
    }
    Some(match decoder.loop_count() {
        image_webp::LoopCount::Forever => None,
        image_webp::LoopCount::Times(plays) => Some(u32::from(plays.get())),
    })
}

fn decode_gif(bytes: &[u8], count: u32, frames: &mut Frames<'_>) -> Option<Option<u32>> {
    let mut options = gif::DecodeOptions::new();
    options.check_frame_consistency(true);
    options.set_color_output(gif::ColorOutput::RGBA);
    let mut decoder = options.read_info(bytes).ok()?;
    let mut canvas =
        tiny_skia::Pixmap::new(u32::from(decoder.width()), u32::from(decoder.height()))?;
    let background = decoder
        .bg_color()
        .and_then(|index| decoder.global_palette()?.chunks_exact(3).nth(index))
        .map(|rgb| tiny_skia::ColorU8::from_rgba(rgb[0], rgb[1], rgb[2], 255).premultiply());
    let clear = tiny_skia::PremultipliedColorU8::TRANSPARENT;
    for index in 0..count {
        if !(frames.active)() {
            return None;
        }
        let frame = decoder.read_next_frame().ok()??;
        let background = if frame.transparent.is_none() {
            background.unwrap_or(clear)
        } else {
            clear
        };
        if index == 0 {
            canvas.pixels_mut().fill(background);
        }
        let bounds = Area {
            x: frame.left.into(),
            y: frame.top.into(),
            width: frame.width.into(),
            height: frame.height.into(),
        };
        let layer = pixmap(bounds.width, bounds.height, Channels::Rgba, &frame.buffer)?;
        let dispose = match frame.dispose {
            gif::DisposalMethod::Background => Disposal::Clear(background),
            gif::DisposalMethod::Previous => Disposal::Previous,
            _ => Disposal::Keep,
        };
        composite(
            &mut canvas,
            &layer,
            bounds,
            tiny_skia::BlendMode::SourceOver,
            dispose,
            u32::from(frame.delay) * 10,
            |canvas, delay| frames.push(canvas, delay),
        )?;
    }
    Some(match decoder.repeat() {
        gif::Repeat::Infinite => None,
        gif::Repeat::Finite(repeats) => Some(u32::from(repeats) + 1),
    })
}

pub(crate) fn decode_png(
    bytes: &[u8],
    admits: impl FnOnce(u32, u32, u32) -> bool,
    active: &dyn Fn() -> bool,
    mut visit: impl FnMut(&tiny_skia::Pixmap, u32, u32) -> Option<()>,
) -> Option<u32> {
    let mut decoder = png::Decoder::new_with_limits(
        Cursor::new(bytes),
        png::Limits {
            bytes: 16 * 1024 * 1024,
        },
    );
    decoder.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    decoder.set_ignore_text_chunk(true);
    decoder.set_ignore_iccp_chunk(true);
    let mut decoder = decoder.read_info().ok()?;
    let info = decoder.info();
    let animation = *info.animation_control()?;
    if !active() || !admits(info.width, info.height, animation.num_frames) {
        return None;
    }
    let mut canvas = tiny_skia::Pixmap::new(info.width, info.height)?;
    let mut bytes = vec![0; decoder.output_buffer_size()?];
    if decoder.info().frame_control().is_none() {
        // The default PNG image can precede the first animation frame.
        decoder.next_frame(&mut bytes).ok()?;
    }
    for _ in 0..animation.num_frames {
        if !active() {
            return None;
        }
        let output = decoder.next_frame(&mut bytes).ok()?;
        let frame = decoder.info().frame_control()?;
        let layer = pixmap(
            output.width,
            output.height,
            Channels::from_png(output.color_type)?,
            bytes.get(..output.buffer_size())?,
        )?;
        let bounds = Area {
            x: frame.x_offset,
            y: frame.y_offset,
            width: output.width,
            height: output.height,
        };
        let dispose = match frame.dispose_op {
            png::DisposeOp::None => Disposal::Keep,
            png::DisposeOp::Background => {
                Disposal::Clear(tiny_skia::PremultipliedColorU8::TRANSPARENT)
            }
            png::DisposeOp::Previous => Disposal::Previous,
        };
        let blend = match frame.blend_op {
            png::BlendOp::Source => tiny_skia::BlendMode::Source,
            png::BlendOp::Over => tiny_skia::BlendMode::SourceOver,
        };
        let millis = u32::from(frame.delay_num) * 1000;
        let denominator = if frame.delay_den == 0 {
            100
        } else {
            u32::from(frame.delay_den)
        };
        composite(
            &mut canvas,
            &layer,
            bounds,
            blend,
            dispose,
            (millis + denominator / 2) / denominator,
            |canvas, delay| visit(canvas, delay, animation.num_plays),
        )?;
    }
    decoder.finish().ok()?;
    Some(animation.num_plays)
}

#[derive(Clone, Copy)]
struct Area {
    x: u32,
    y: u32,
    width: u32,
    height: u32,
}

enum Disposal {
    Keep,
    Clear(tiny_skia::PremultipliedColorU8),
    Previous,
}

fn composite(
    canvas: &mut tiny_skia::Pixmap,
    layer: &tiny_skia::Pixmap,
    area: Area,
    blend_mode: tiny_skia::BlendMode,
    dispose: Disposal,
    delay: u32,
    visit: impl FnOnce(&tiny_skia::Pixmap, u32) -> Option<()>,
) -> Option<()> {
    if area.x.checked_add(area.width)? > canvas.width()
        || area.y.checked_add(area.height)? > canvas.height()
    {
        return None;
    }
    let previous = matches!(dispose, Disposal::Previous).then(|| canvas.clone());
    let paint = tiny_skia::PixmapPaint {
        blend_mode,
        ..Default::default()
    };
    canvas.draw_pixmap(
        area.x as i32,
        area.y as i32,
        layer.as_ref(),
        &paint,
        tiny_skia::Transform::identity(),
        None,
    );
    visit(canvas, delay)?;
    if let Some(previous) = previous {
        *canvas = previous;
    }
    if let Disposal::Clear(color) = dispose {
        let stride = canvas.width() as usize;
        for row in area.y..area.y + area.height {
            let start = row as usize * stride + area.x as usize;
            canvas.pixels_mut()[start..start + area.width as usize].fill(color);
        }
    }
    Some(())
}

#[derive(Clone, Copy)]
enum Channels {
    Gray,
    GrayAlpha,
    Rgb,
    Rgba,
}

impl Channels {
    fn from_png(kind: png::ColorType) -> Option<Self> {
        Some(match kind {
            png::ColorType::Grayscale => Self::Gray,
            png::ColorType::GrayscaleAlpha => Self::GrayAlpha,
            png::ColorType::Rgb => Self::Rgb,
            png::ColorType::Rgba => Self::Rgba,
            png::ColorType::Indexed => return None,
        })
    }
}

fn pixmap(width: u32, height: u32, channels: Channels, bytes: &[u8]) -> Option<tiny_skia::Pixmap> {
    let stride = match channels {
        Channels::Gray => 1,
        Channels::GrayAlpha => 2,
        Channels::Rgb => 3,
        Channels::Rgba => 4,
    };
    let mut pixels = tiny_skia::Pixmap::new(width, height)?;
    if pixels.pixels().len().checked_mul(stride)? != bytes.len() {
        return None;
    }
    for (pixel, input) in pixels
        .pixels_mut()
        .iter_mut()
        .zip(bytes.chunks_exact(stride))
    {
        let (r, g, b, a) = match channels {
            Channels::Gray => (input[0], input[0], input[0], 255),
            Channels::GrayAlpha => (input[0], input[0], input[0], input[1]),
            Channels::Rgb => (input[0], input[1], input[2], 255),
            Channels::Rgba => (input[0], input[1], input[2], input[3]),
        };
        *pixel = tiny_skia::ColorU8::from_rgba(r, g, b, a).premultiply();
    }
    Some(pixels)
}
