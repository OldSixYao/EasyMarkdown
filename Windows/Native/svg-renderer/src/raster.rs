use crate::raster_animation::{self, Clip};
use data_url::DataUrl;
use resvg::usvg::{ImageHrefResolver, ImageKind};
use std::collections::HashMap;
use std::fmt::Write;
use std::io::Cursor;
use std::ops::Range;
use std::sync::Arc;

const INTERNAL_PREFIX: &str = "easymarkdown-embedded:";
const MAX_IMAGES: usize = 64;
pub(crate) const MAX_IMAGE_PIXELS: u64 = 4_000_000;
const MAX_TOTAL_PIXELS: u64 = 12_000_000;
const MAX_FRAMES: u32 = 300;

pub(crate) struct Rasters<'a> {
    sources: HashMap<&'a str, usize>,
    images: Vec<EmbeddedImage>,
    locations: Vec<(Range<usize>, usize)>,
    remaining_pixels: u64,
}

struct EmbeddedImage {
    kind: ImageKind,
    frames: u32,
    gif_needs_canvas: bool,
}

impl Default for Rasters<'_> {
    fn default() -> Self {
        Self {
            sources: HashMap::new(),
            images: Vec::new(),
            locations: Vec::new(),
            remaining_pixels: MAX_TOTAL_PIXELS,
        }
    }
}

impl<'a> Rasters<'a> {
    pub(crate) fn add(&mut self, href: &'a str, location: Range<usize>) -> Option<()> {
        let index = match self.sources.get(href) {
            Some(&index) => index,
            None => {
                let index = self.images.len();
                if index == MAX_IMAGES {
                    return None;
                }
                let (image, pixels) = embedded_image(href)?;
                self.remaining_pixels = self.remaining_pixels.checked_sub(pixels)?;
                self.sources.insert(href, index);
                self.images.push(image);
                index
            }
        };
        self.locations.push((location, index));
        Some(())
    }

    pub(crate) fn locations(&self) -> &[(Range<usize>, usize)] {
        &self.locations
    }

    pub(crate) fn write_location(markup: &mut String, index: usize) -> std::fmt::Result {
        // Repeated <use> and CSS references can reuse the validated data URL payload.
        write!(markup, "{INTERNAL_PREFIX}{index}")
    }

    pub(crate) fn animations(&self, active: &impl Fn() -> bool) -> Vec<Option<Clip>> {
        let mut budget = raster_animation::CACHE_BYTES;
        self.images
            .iter()
            .map(|image| {
                if image.frames < 2 || !active() {
                    return None;
                }
                raster_animation::decode(&image.kind, image.frames, &mut budget, active)
            })
            .collect()
    }

    pub(crate) fn posters(
        &self,
        clips: &[Option<Clip>],
        active: &impl Fn() -> bool,
    ) -> Vec<Option<ImageKind>> {
        let mut budget = raster_animation::CACHE_BYTES;
        self.images
            .iter()
            .enumerate()
            .map(|(index, image)| {
                if !image.gif_needs_canvas
                    || clips.get(index).is_some_and(Option::is_some)
                    || !active()
                {
                    return None;
                }
                let ImageKind::GIF(bytes) = &image.kind else {
                    return None;
                };
                raster_animation::gif_poster(bytes, &mut budget, active)
            })
            .collect()
    }

    pub(crate) fn resolver<'r>(
        &'r self,
        clips: &'r [Option<Clip>],
        posters: &'r [Option<ImageKind>],
        time: u32,
    ) -> ImageHrefResolver<'r> {
        ImageHrefResolver {
            resolve_data: Box::new(|_, _, _| None),
            resolve_string: Box::new(move |href, _| {
                let index = href.strip_prefix(INTERNAL_PREFIX)?.parse::<usize>().ok()?;
                if let Some(Some(clip)) = clips.get(index) {
                    return clip.frame(time);
                }
                if let Some(Some(poster)) = posters.get(index) {
                    return Some(poster.clone());
                }
                self.images.get(index).map(|image| image.kind.clone())
            }),
        }
    }
}

fn embedded_image(href: &str) -> Option<(EmbeddedImage, u64)> {
    let url = DataUrl::process(href).ok()?;
    let mime = url.mime_type();
    if mime.type_ != "image" {
        return None;
    }
    let (bytes, _) = url.decode_to_vec().ok()?;
    let bytes = Arc::new(bytes);
    let ((pixels, frames, gif_needs_canvas), kind) = match mime.subtype.as_str() {
        "png" => (
            png_pixels(&bytes).map(|(pixels, frames)| (pixels, frames, false))?,
            ImageKind::PNG(bytes),
        ),
        "jpeg" | "jpg" => ((jpeg_pixels(&bytes)?, 1, false), ImageKind::JPEG(bytes)),
        "gif" => (gif_pixels(&bytes)?, ImageKind::GIF(bytes)),
        "webp" => (
            webp_pixels(&bytes).map(|(pixels, frames)| (pixels, frames, false))?,
            ImageKind::WEBP(bytes),
        ),
        _ => return None,
    };
    Some((
        EmbeddedImage {
            kind,
            frames,
            gif_needs_canvas,
        },
        pixels,
    ))
}

fn png_pixels(bytes: &[u8]) -> Option<(u64, u32)> {
    let mut decoder = png::Decoder::new_with_limits(
        Cursor::new(bytes),
        png::Limits {
            bytes: super::input::MAX_SOURCE_BYTES,
        },
    );
    let header = decoder.read_header_info().ok()?;
    let pixels = bitmap_pixels(header.width, header.height, 1)?;
    let image = decoder.read_info().ok()?;
    match image.info().animation_control() {
        Some(control) => Some((
            bitmap_pixels(image.info().width, image.info().height, control.num_frames)?,
            control.num_frames,
        )),
        None => Some((pixels, 1)),
    }
}

fn jpeg_pixels(bytes: &[u8]) -> Option<u64> {
    let mut decoder = zune_jpeg::JpegDecoder::new(Cursor::new(bytes));
    decoder.decode_headers().ok()?;
    let header = decoder.info()?;
    bitmap_pixels(u32::from(header.width), u32::from(header.height), 1)
}

fn gif_pixels(bytes: &[u8]) -> Option<(u64, u32, bool)> {
    let mut options = gif::DecodeOptions::new();
    options.check_frame_consistency(true);
    options.skip_frame_decoding(true);
    let mut decoder = options.read_info(bytes).ok()?;
    let (width, height) = (u32::from(decoder.width()), u32::from(decoder.height()));
    let mut frames = 0;
    let mut needs_canvas = false;
    while let Some(frame) = decoder.next_frame_info().ok()? {
        if frames == 0 {
            needs_canvas = frame.left != 0
                || frame.top != 0
                || u32::from(frame.width) != width
                || u32::from(frame.height) != height;
        }
        frames += 1;
        bitmap_pixels(width, height, frames)?;
    }
    Some((bitmap_pixels(width, height, frames)?, frames, needs_canvas))
}

fn webp_pixels(bytes: &[u8]) -> Option<(u64, u32)> {
    let decoder = image_webp::WebPDecoder::new(Cursor::new(bytes)).ok()?;
    let (width, height) = decoder.dimensions();
    let frames = decoder.num_frames().max(1);
    Some((bitmap_pixels(width, height, frames)?, frames))
}

fn bitmap_pixels(width: u32, height: u32, frames: u32) -> Option<u64> {
    if width == 0 || height == 0 || !(1..=MAX_FRAMES).contains(&frames) {
        return None;
    }
    let pixels = (u64::from(width) * u64::from(height)).checked_mul(u64::from(frames))?;
    (pixels <= MAX_IMAGE_PIXELS).then_some(pixels)
}
