use super::{Canvas, KeepGoing, MAX_EDGE, WriteFrame, rust_result};
use heifer::{HeifFile, Image, ImageInfo, Options, PreviewOptions};
use heifer_isobmff::track::{Track, parse_tracks};
use std::ffi::c_void;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::slice;

// Match the Windows reader's source, pixel, and frame admission limits.
const MAX_SOURCE_BYTES: usize = 64 * 1024 * 1024;
const MAX_PIXELS: u64 = 32_000_000;
const MAX_FRAMES: usize = 300;
const NO_LOOP: u32 = u32::MAX;

#[repr(u32)]
#[derive(Clone, Copy)]
enum Format {
    Heic = 1,
    Heif = 2,
    Sequence = 3,
}

enum Source {
    Still(Format, ImageInfo),
    Sequence(Sequence),
}

struct Sequence {
    canvas: Canvas,
    durations: Vec<u32>,
    max_pixels_per_frame: u64,
    delay: u32,
    loop_start: u32,
}

impl Source {
    fn inspect(bytes: &[u8]) -> Option<Self> {
        let tracks = parse_tracks(bytes).ok()?;
        if let Some(main) = tracks.iter().find(|track| is_main_sequence(track))
            && matches!(&main.coding.0, b"hvc1" | b"hev1")
        {
            return Sequence::inspect(bytes, main, &tracks).map(Self::Sequence);
        }

        let file = HeifFile::parse(bytes).ok()?;
        let info = heifer::item_info(&file, file.primary_id).ok()?;
        if !matches!(
            &info.item_type.0,
            b"hvc1" | b"hev1" | b"grid" | b"iovl" | b"iden" | b"unci"
        ) || !fits_pixels(info.width, info.height, 1)
        {
            return None;
        }
        let format = if matches!(&info.item_type.0, b"hvc1" | b"hev1")
            || [b"heic", b"heix", b"heim", b"heis"]
                .into_iter()
                .any(|brand| file.file_type.has_brand(brand))
        {
            Format::Heic
        } else {
            Format::Heif
        };
        Some(Self::Still(format, info))
    }

    fn format(&self) -> Format {
        match self {
            Self::Still(format, _) => *format,
            Self::Sequence(_) => Format::Sequence,
        }
    }
}

fn is_main_sequence(track: &Track) -> bool {
    matches!(&track.handler.0, b"pict" | b"vide")
        && !track
            .references
            .iter()
            .any(|(kind, _)| matches!(&kind.0, b"thmb" | b"auxl"))
}

fn fits_pixels(width: u32, height: u32, count: usize) -> bool {
    (1..=MAX_FRAMES).contains(&count)
        && width > 0
        && height > 0
        && u64::from(width) * u64::from(height) <= MAX_PIXELS / count as u64
}

fn preview_canvas(source_width: u32, source_height: u32) -> Canvas {
    let longest = u64::from(source_width.max(source_height));
    let limit = longest.min(u64::from(MAX_EDGE));
    let scale = |edge| ((u64::from(edge) * limit + longest / 2) / longest).max(1) as u32;
    Canvas {
        source_width,
        source_height,
        width: scale(source_width),
        height: scale(source_height),
    }
}

impl Sequence {
    fn inspect(bytes: &[u8], main: &Track, tracks: &[Track]) -> Option<Self> {
        let main_count = main.samples.len();
        if main.timescale == 0 || !fits_pixels(main.width, main.height, main_count) {
            return None;
        }
        if !valid_samples(main, bytes)
            || !tracks
                .iter()
                .filter(|track| {
                    track
                        .references
                        .iter()
                        .any(|(kind, ids)| kind.0 == *b"auxl" && ids.contains(&main.id))
                })
                .all(|track| {
                    fits_pixels(track.width, track.height, track.samples.len())
                        && valid_samples(track, bytes)
                })
        {
            return None;
        }
        let order = main.presentation();
        if !fits_pixels(main.width, main.height, order.len()) {
            return None;
        }
        let delay = milliseconds(main.start_delay(), main.timescale);
        let loop_start = if main.repeats_forever() {
            delay
        } else {
            NO_LOOP
        };
        let max_pixels_per_frame = MAX_PIXELS / main_count.max(order.len()) as u64;
        let durations = order
            .into_iter()
            .map(|(_, ticks)| milliseconds(ticks, main.timescale).max(1))
            .collect();
        Some(Self {
            canvas: preview_canvas(main.width, main.height),
            durations,
            max_pixels_per_frame,
            delay,
            loop_start,
        })
    }
}

fn valid_samples(track: &Track, source: &[u8]) -> bool {
    (0..track.samples.len()).all(|index| {
        track
            .sample_data(source, index)
            .is_ok_and(|data| !data.is_empty())
    })
}

fn milliseconds(ticks: u64, rate: u32) -> u32 {
    let rate = u64::from(rate);
    ((ticks.saturating_mul(1000).saturating_add(rate / 2)) / rate).min(3_600_000) as u32
}

fn options(max_pixels: u64) -> Options {
    Options::new()
        .with_max_threads(1)
        .with_max_pixels(max_pixels)
        .with_max_memory_bytes(MAX_PIXELS * 12)
        .with_fallback_to_coded_color(true)
}

fn premultiplied_bgra(r: u8, g: u8, b: u8, a: u8) -> [u8; 4] {
    let scale = |component| ((u16::from(component) * u16::from(a) + 127) / 255) as u8;
    [scale(b), scale(g), scale(r), a]
}

fn still_preview(source: &[u8], info: ImageInfo) -> Option<(Canvas, Vec<u8>)> {
    let config = PreviewOptions::new(MAX_EDGE, MAX_EDGE)
        .with_max_canvas_pixels(MAX_PIXELS)
        .with_decode_options(options(MAX_PIXELS));
    let mut image = heifer::decode_preview_rgba8(source, &config).ok()?;
    if image.width == 0
        || image.height == 0
        || image.width > MAX_EDGE
        || image.height > MAX_EDGE
        || image.data.len() != image.width as usize * image.height as usize * 4
    {
        return None;
    }
    for pixel in image.data.chunks_exact_mut(4) {
        pixel.copy_from_slice(&premultiplied_bgra(pixel[0], pixel[1], pixel[2], pixel[3]));
    }
    Some((
        Canvas {
            source_width: info.width,
            source_height: info.height,
            width: image.width,
            height: image.height,
        },
        image.data,
    ))
}

fn sequence_pixels(
    image: &Image<u16>,
    canvas: Canvas,
    active: &dyn Fn() -> bool,
    pixels: &mut Vec<u8>,
) -> Option<()> {
    if (image.width, image.height) != (canvas.source_width, canvas.source_height)
        || image.data.len() != image.width as usize * image.height as usize * 4
    {
        return None;
    }
    let max = u32::from(image.max_value());
    let component = |value| ((u32::from(value) * 255 + max / 2) / max) as u8;
    let (width, height) = (image.width as usize, image.height as usize);
    let (out_width, out_height) = (canvas.width as usize, canvas.height as usize);
    pixels.clear();
    for y in 0..out_height {
        if !active() {
            return None;
        }
        let top = y * height / out_height;
        let bottom = (y + 1) * height / out_height;
        for x in 0..out_width {
            let left = x * width / out_width;
            let right = (x + 1) * width / out_width;
            let mut sum = [0u64; 4];
            for row in top..bottom {
                let line = &image.data[(row * width + left) * 4..(row * width + right) * 4];
                for pixel in line.chunks_exact(4) {
                    let bgra = premultiplied_bgra(
                        component(pixel[0]),
                        component(pixel[1]),
                        component(pixel[2]),
                        component(pixel[3]),
                    );
                    for (total, value) in sum.iter_mut().zip(bgra) {
                        *total += u64::from(value);
                    }
                }
            }
            let area = ((right - left) * (bottom - top)) as u64;
            pixels.extend(sum.map(|value| ((value + area / 2) / area) as u8));
        }
    }
    Some(())
}

fn decode(
    source: &[u8],
    active: &dyn Fn() -> bool,
    mut visit: impl FnMut(&Canvas, u32, u32, &[u8]) -> bool,
) -> Option<()> {
    if !active() {
        return None;
    }
    match Source::inspect(source)? {
        Source::Still(_, info) => {
            if !active() {
                return None;
            }
            let (canvas, pixels) = still_preview(source, info)?;
            (active() && visit(&canvas, 1, NO_LOOP, &pixels)).then_some(())
        }
        Source::Sequence(sequence) => {
            let mut frames = heifer::decode_sequence_with_options(
                source,
                &options(sequence.max_pixels_per_frame),
            )
            .ok()?;
            if frames.len() != sequence.durations.len() {
                return None;
            }
            let mut pixels = Vec::with_capacity(
                sequence.canvas.width as usize * sequence.canvas.height as usize * 4,
            );
            for (index, duration) in sequence.durations.into_iter().enumerate() {
                if !active() {
                    return None;
                }
                sequence_pixels(&frames.next()?.ok()?, sequence.canvas, active, &mut pixels)?;
                if index == 0
                    && sequence.delay > 0
                    && !visit(
                        &sequence.canvas,
                        sequence.delay,
                        sequence.loop_start,
                        &pixels,
                    )
                {
                    return None;
                }
                if !active() || !visit(&sequence.canvas, duration, sequence.loop_start, &pixels) {
                    return None;
                }
            }
            Some(())
        }
    }
}

/// `source` points to `size` readable bytes. The callback may not unwind or retain the context.
#[unsafe(no_mangle)]
unsafe extern "C" fn easymarkdown_heif_kind(
    source: *const u8,
    size: usize,
    keep_going: Option<KeepGoing>,
    context: *const c_void,
) -> u32 {
    if source.is_null() || !(16..=MAX_SOURCE_BYTES).contains(&size) {
        return 0;
    }
    let active = || keep_going.is_none_or(|check| unsafe { check(context) });
    catch_unwind(AssertUnwindSafe(|| {
        if !active() {
            return 0;
        }
        let bytes = unsafe { slice::from_raw_parts(source, size) };
        Source::inspect(bytes)
            .filter(|_| active())
            .map_or(0, |source| source.format() as u32)
    }))
    .unwrap_or(0)
}

/// `source` points to `size` readable bytes. Callbacks consume borrowed data synchronously and may not unwind.
#[unsafe(no_mangle)]
unsafe extern "C" fn easymarkdown_heif_decode(
    source: *const u8,
    size: usize,
    keep_going: Option<KeepGoing>,
    write: Option<WriteFrame>,
    context: *mut c_void,
) -> bool {
    let Some(write) = write else { return false };
    if source.is_null() || !(16..=MAX_SOURCE_BYTES).contains(&size) {
        return false;
    }
    rust_result(|| {
        let bytes = unsafe { slice::from_raw_parts(source, size) };
        let active = || keep_going.is_none_or(|check| unsafe { check(context.cast_const()) });
        decode(
            bytes,
            &active,
            |canvas, duration, loop_start, pixels| unsafe {
                write(
                    context,
                    canvas,
                    duration,
                    loop_start,
                    pixels.as_ptr(),
                    pixels.len(),
                )
            },
        )
        .is_some()
    })
}
