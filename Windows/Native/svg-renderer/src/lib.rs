#![deny(unsafe_op_in_unsafe_fn)]

#[cfg(test)]
mod animation_tests;
mod budget;
mod css_animation;
mod css_media;
#[cfg(test)]
mod css_media_tests;
mod css_media_viewport;
mod css_timing;
mod easing;
mod filter_values;
mod heif;
mod input;
mod motion;
mod raster;
mod raster_animation;
mod shape;
mod svg_timing;
mod svg_viewport;
mod timeline;
mod timing;
mod values;
mod zip_inflate;

use css_media::MediaPreferences;
use resvg::{tiny_skia, usvg};
use std::ffi::c_void;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::slice;
use std::sync::{Arc, OnceLock};
use svg_viewport::Viewport;

const MAX_EDGE: u32 = 1_280;
const MAX_FONT_BYTES: usize = 32 * 1024 * 1024;
const NATIVE_SVG_DEPTH: u32 = 64;
const MAX_ANIMATION_SOURCE: usize = 128 * 1024;
const MAX_ANIMATION_PARSE_BYTES: usize = 16 * 1024 * 1024;
const MAX_ANIMATION_WORK: u64 = 32_000_000;
const MAX_ANIMATION_NODES: usize = 200_000;

type ReadFont = unsafe extern "C" fn(*mut c_void, *const u8, usize);
type LoadFonts = unsafe extern "C" fn(u32, ReadFont, *mut c_void);
type WriteMarkup = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> bool;
type WriteFrame =
    unsafe extern "C" fn(*mut c_void, *const Canvas, u32, u32, *const u8, usize) -> bool;
type KeepGoing = unsafe extern "C" fn(*const c_void) -> bool;

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct Canvas {
    source_width: u32,
    source_height: u32,
    width: u32,
    height: u32,
}

pub struct Drawing {
    tree: usvg::Tree,
    canvas: Canvas,
    transform: tiny_skia::Transform,
    work: budget::RenderWork,
    viewport_dependent: bool,
}

fn load_font_collection(load: Option<LoadFonts>, east_asian: bool) -> Arc<usvg::fontdb::Database> {
    static BASE: OnceLock<Arc<usvg::fontdb::Database>> = OnceLock::new();

    let Some(load) = load else {
        return Arc::new(usvg::fontdb::Database::new());
    };
    let base = BASE.get_or_init(|| {
        let mut db = usvg::fontdb::Database::new();
        db.set_sans_serif_family("Segoe UI");
        db.set_serif_family("Times New Roman");
        db.set_monospace_family("Consolas");
        // The callback visits known system font files synchronously with an exclusive database pointer.
        unsafe { load(0, add_font, ptr::from_mut(&mut db).cast()) };
        Arc::new(db)
    });
    if !east_asian {
        return Arc::clone(base);
    }
    let mut db = (**base).clone();
    // Font bytes are copied before the caller releases its mapping. Large fonts are scoped to this drawing.
    unsafe { load(1, add_font, ptr::from_mut(&mut db).cast()) };
    Arc::new(db)
}

unsafe extern "C" fn add_font(context: *mut c_void, data: *const u8, size: usize) {
    if context.is_null() || data.is_null() || size == 0 || size > MAX_FONT_BYTES {
        return;
    }
    _ = catch_unwind(AssertUnwindSafe(|| {
        // The loader supplies a readable buffer and the exclusive database until this call returns.
        let db = unsafe { &mut *context.cast::<usvg::fontdb::Database>() };
        let bytes = unsafe { slice::from_raw_parts(data, size) };
        db.load_font_data(bytes.to_vec());
    }));
}

fn with_source<T>(
    source: &[u8],
    load: Option<LoadFonts>,
    animation_only: bool,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
    action: impl FnOnce(
        &str,
        &roxmltree::Document<'_>,
        &usvg::Options<'_>,
        &input::DocumentFeatures<'_>,
    ) -> Option<T>,
) -> Option<T> {
    if source.is_empty() || source.len() > input::MAX_SOURCE_BYTES || !keep_going() {
        return None;
    }
    let xml = input::xml_source(source)?;
    if animation_only
        && !has_smil_markup(&xml)
        && !has_css_animation_markup(&xml)
        && !xml.contains("<image")
        && !xml.contains(":image")
        && !xml.contains("feImage")
    {
        return None;
    }
    let document = input::parse_xml(&xml)?;
    let features = input::inspect(&document, keep_going, preferences)?;
    let rewritten = features.rewrite(&xml)?;
    let with_rewrites = match &rewritten {
        std::borrow::Cow::Borrowed(_) => None,
        std::borrow::Cow::Owned(markup) => Some(input::parse_xml(markup)?),
    };
    let fontdb = if features.contains_text {
        load_font_collection(load, features.contains_east_asian_text)
    } else {
        Arc::new(usvg::fontdb::Database::new())
    };
    let options = svg_options(fontdb, features.rasters.resolver(&[], &[], 0))?;
    if !keep_going() {
        return None;
    }
    action(
        &rewritten,
        with_rewrites.as_ref().unwrap_or(&document),
        &options,
        &features,
    )
}

fn svg_options(
    fontdb: Arc<usvg::fontdb::Database>,
    image_href_resolver: usvg::ImageHrefResolver<'_>,
) -> Option<usvg::Options<'_>> {
    Some(usvg::Options {
        max_depth: NATIVE_SVG_DEPTH,
        default_size: usvg::Size::from_wh(300.0, 150.0)?,
        font_family: "Segoe UI".to_owned(),
        font_size: css_media_viewport::INITIAL_FONT_SIZE as f32,
        fontdb,
        image_href_resolver,
        ..usvg::Options::default()
    })
}

fn has_smil_markup(markup: &str) -> bool {
    markup.contains("animate") || markup.contains("<set") || markup.contains(":set")
}

fn has_css_animation_markup(markup: &str) -> bool {
    (markup.contains('@') || markup.contains('&'))
        && (markup.contains("<style") || markup.contains(":style"))
        && (markup.contains('&')
            || markup
                .as_bytes()
                .windows(9)
                .any(|part| part.eq_ignore_ascii_case(b"keyframes")))
}

#[cfg(test)]
fn parse(
    source: &[u8],
    load: Option<LoadFonts>,
    keep_going: &impl Fn() -> bool,
) -> Option<Drawing> {
    parse_drawing(source, load, keep_going, false, MediaPreferences::default())
}

fn parse_drawing(
    source: &[u8],
    load: Option<LoadFonts>,
    keep_going: &impl Fn() -> bool,
    original_images: bool,
    preferences: MediaPreferences,
) -> Option<Drawing> {
    with_source(
        source,
        load,
        false,
        keep_going,
        preferences,
        |xml, doc, options, features| {
            let posters = if original_images {
                Vec::new()
            } else {
                features.rasters.posters(&[], keep_going)
            };
            let options = svg_options(
                Arc::clone(&options.fontdb),
                features.rasters.resolver(&[], &posters, 0),
            )?;
            if !keep_going() {
                return None;
            }
            if (features.styles.has_keyframes() || has_smil_markup(xml))
                && let Some(timeline) = read_timeline(xml, doc, &features.styles)
            {
                if let std::borrow::Cow::Owned(sampled) = timeline.frame(xml, 0)? {
                    let frame = input::parse_xml(&sampled)?;
                    if let Some(drawing) = convert(&frame, &options, true, features) {
                        return Some(drawing);
                    }
                }
            }
            convert(doc, &options, features.has_conditioned_styles(), features)
        },
    )
}

fn read_timeline<'a>(
    xml: &str,
    doc: &'a roxmltree::Document<'_>,
    styles: &'a css_animation::Stylesheets,
) -> Option<timeline::Timeline<'a>> {
    let mut timeline = timeline::Timeline::read(doc, xml)?;
    styles.prepare(doc, xml, &mut timeline)?;
    Some(timeline)
}

fn convert(
    document: &roxmltree::Document<'_>,
    options: &usvg::Options<'_>,
    allow_empty: bool,
    features: &input::DocumentFeatures<'_>,
) -> Option<Drawing> {
    let viewport = match features.rendered_viewport {
        Some(size) => Some(usvg::Size::from_wh(size.width, size.height)?),
        None => None,
    };
    let tree = usvg::Tree::from_xmltree_with_viewport(document, options, viewport).ok()?;
    if !allow_empty && tree.root().children().is_empty() {
        return None;
    }
    let size = tree.size();
    let (width, height) = (size.width(), size.height());
    let mut canvas = canvas_dimensions(width, height)?;
    if let Some(intrinsic) = features.intrinsic_viewport {
        canvas.source_width = intrinsic.width.ceil() as u32;
        canvas.source_height = intrinsic.height.ceil() as u32;
    }
    let transform = tiny_skia::Transform::from_scale(
        canvas.width as f32 / width,
        canvas.height as f32 / height,
    );
    let work = budget::render_work(&tree, transform, canvas.width, canvas.height)?;
    Some(Drawing {
        tree,
        canvas,
        transform,
        work,
        viewport_dependent: features.viewport_dependent,
    })
}

fn canvas_dimensions(width: f32, height: f32) -> Option<Canvas> {
    Viewport::new(width, height)?;
    let scale = (MAX_EDGE as f32 / width.max(height)).min(1.0);
    Some(Canvas {
        source_width: width.ceil() as u32,
        source_height: height.ceil() as u32,
        width: (width * scale).round().max(1.0) as u32,
        height: (height * scale).round().max(1.0) as u32,
    })
}

fn render_pixels(drawing: &Drawing, pixels: &mut [u8]) -> bool {
    let canvas = drawing.canvas;
    let Some(mut pixmap) = tiny_skia::PixmapMut::from_bytes(pixels, canvas.width, canvas.height)
    else {
        return false;
    };
    pixmap.fill(tiny_skia::Color::TRANSPARENT);
    resvg::render(&drawing.tree, drawing.transform, &mut pixmap);
    for pixel in pixmap.data_mut().chunks_exact_mut(4) {
        pixel.swap(0, 2);
    }
    true
}

#[cfg(test)]
fn render_animation(
    source: &[u8],
    load: Option<LoadFonts>,
    keep_going: &impl Fn() -> bool,
    visit: impl FnMut(&Canvas, u32, Option<u32>, &[u8]) -> bool,
) -> Option<()> {
    render_animation_with_preferences(
        source,
        load,
        keep_going,
        MediaPreferences::default(),
        visit,
    )
}

#[cfg(test)]
fn render_animation_with_preferences(
    source: &[u8],
    load: Option<LoadFonts>,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
    mut visit: impl FnMut(&Canvas, u32, Option<u32>, &[u8]) -> bool,
) -> Option<()> {
    render_animation_at_viewport(source, load, keep_going, preferences, |canvas, _, duration, repeats, pixels| {
        visit(canvas, duration, repeats, pixels)
    })
}

fn render_animation_at_viewport(
    source: &[u8],
    load: Option<LoadFonts>,
    keep_going: &impl Fn() -> bool,
    preferences: MediaPreferences,
    mut visit: impl FnMut(&Canvas, bool, u32, Option<u32>, &[u8]) -> bool,
) -> Option<()> {
    with_source(
        source,
        load,
        true,
        keep_going,
        preferences,
        |xml, doc, options, features| {
            let timeline = read_timeline(xml, doc, &features.styles)?;
            let clips = features.rasters.animations(keep_going);
            let posters = features.rasters.posters(&clips, keep_going);
            let vectors = timeline.tracks.iter().flat_map(|track| track.timings.iter().copied());
            let mut playback = timing::Playback::plan(
                vectors.clone().chain(clips.iter().flatten().map(raster_animation::Clip::timing)),
                timeline.has_unbounded_accumulation(),
            )?;
            let duration = playback.duration;
            playback.sample(
                vectors,
                timeline.discrete_transitions(duration)
                    .chain(clips.iter().flatten().flat_map(|clip| clip.transitions(duration)).map(Some)),
            )?;
            if playback.times.len() * xml.len() > MAX_ANIMATION_PARSE_BYTES {
                return None;
            }
            let mut work = MAX_ANIMATION_WORK;
            let mut nodes = MAX_ANIMATION_NODES;
            let mut pixels = Vec::new();
            let mut fixed_canvas = None;
            for (index, &time) in playback.times.iter().enumerate() {
                if !keep_going() {
                    return None;
                }
                let frame = timeline.frame(xml, time)?;
                let options = svg_options(
                    Arc::clone(&options.fontdb),
                    features.rasters.resolver(&clips, &posters, time),
                )?;
                let drawing = match frame {
                    std::borrow::Cow::Borrowed(_) => convert(doc, &options, true, features),
                    std::borrow::Cow::Owned(markup) => {
                        convert(&input::parse_xml(&markup)?, &options, true, features)
                    }
                }?;
                let canvas = drawing.canvas;
                if *fixed_canvas.get_or_insert(canvas) != canvas {
                    return None;
                }
                work = work.checked_sub(drawing.work.pixels)?;
                nodes = nodes.checked_sub(drawing.work.nodes)?;
                pixels.resize((canvas.width * canvas.height * 4) as usize, 0);
                let duration = playback
                    .times
                    .get(index + 1)
                    .copied()
                    .unwrap_or(playback.duration)
                    - time;
                if !render_pixels(&drawing, &mut pixels)
                    || !visit(&canvas, drawing.viewport_dependent, duration, playback.loop_start, &pixels)
                {
                    return None;
                }
            }
            Some(())
        },
    )
}

fn image_media(flags: u32, width: f32, height: f32) -> Option<MediaPreferences> {
    let viewport = if (width, height) == (0.0, 0.0) {
        None
    } else {
        Some(Viewport::new(width, height)?)
    };
    Some(MediaPreferences::from_flags(flags).with_viewport(viewport))
}

fn render_png_animation(
    source: &[u8],
    active: &impl Fn() -> bool,
    mut visit: impl FnMut(&Canvas, u32, u32, &[u8]) -> bool,
) -> Option<()> {
    const MAX_PNG_PIXELS: u32 = 32_000_000;
    let admits = |width, height, frames| {
        width > 0
            && height > 0
            && (1..=300).contains(&frames)
            && width <= MAX_PNG_PIXELS / frames / height
    };
    let mut pixels = Vec::new();
    raster_animation::decode_png(source, admits, active, |frame, delay, plays| {
        let (source_width, source_height) = (frame.width(), frame.height());
        let scale = (f64::from(MAX_EDGE) / f64::from(source_width.max(source_height))).min(1.0);
        let edge = |size| (f64::from(size) * scale).round().max(1.0) as u32;
        let (width, height) = (edge(source_width), edge(source_height));
        let resized = if (width, height) == (source_width, source_height) {
            None
        } else {
            let mut output = tiny_skia::Pixmap::new(width, height)?;
            let paint = tiny_skia::PixmapPaint {
                quality: tiny_skia::FilterQuality::Bilinear,
                ..Default::default()
            };
            let transform = tiny_skia::Transform::from_scale(
                width as f32 / source_width as f32,
                height as f32 / source_height as f32,
            );
            output.draw_pixmap(0, 0, frame.as_ref(), &paint, transform, None);
            Some(output)
        };
        let size = Canvas {
            source_width,
            source_height,
            width,
            height,
        };
        pixels.clear();
        pixels.extend(
            resized
                .as_ref()
                .unwrap_or(frame)
                .pixels()
                .iter()
                .flat_map(|pixel| [pixel.blue(), pixel.green(), pixel.red(), pixel.alpha()]),
        );
        let duration = if delay < 20 { 100 } else { delay };
        (active() && visit(&size, duration, plays, &pixels)).then_some(())
    })?;
    Some(())
}

/// # Safety
/// `source` points to `size` readable bytes. Callbacks consume borrowed data
/// synchronously and cannot unwind. The frame callback receives total plays, with zero for infinite playback.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_png_animate(
    source: *const u8,
    size: usize,
    keep_going: Option<KeepGoing>,
    write: Option<WriteFrame>,
    context: *mut c_void,
) -> bool {
    let Some(write) = write else { return false };
    if source.is_null() || size == 0 || size > 64 * 1024 * 1024 {
        return false;
    }
    rust_result(|| {
        let bytes = unsafe { slice::from_raw_parts(source, size) };
        let active = || keep_going.is_none_or(|check| unsafe { check(context.cast_const()) });
        render_png_animation(bytes, &active, |canvas, duration, plays, pixels| unsafe {
            write(
                context,
                canvas,
                duration,
                plays,
                pixels.as_ptr(),
                pixels.len(),
            )
        })
        .is_some()
    })
}

/// # Safety
/// `source` must point to `size` readable bytes and `width` and `height` to writable floats.
/// The optional cancellation callback runs synchronously with its borrowed context and may not unwind.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_responsive_size(
    source: *const u8,
    size: usize,
    keep_going: Option<KeepGoing>,
    context: *const c_void,
    media_flags: u32,
    width: *mut f32,
    height: *mut f32,
) -> bool {
    if source.is_null()
        || size == 0
        || size > input::MAX_SOURCE_BYTES
        || width.is_null()
        || height.is_null()
    {
        return false;
    }
    rust_result(|| {
        let active = || keep_going.is_none_or(|check| unsafe { check(context) });
        if !active() {
            return false;
        }
        let Some(viewport) = (|| {
            let bytes = unsafe { slice::from_raw_parts(source, size) };
            let xml = input::xml_source(bytes)?;
            let doc = input::parse_xml(&xml)?;
            input::responsive_viewport(&doc, &active, MediaPreferences::from_flags(media_flags))
        })() else {
            return false;
        };
        if !active() {
            return false;
        }
        unsafe {
            width.write(viewport.width);
            height.write(viewport.height);
        }
        true
    })
}

/// # Safety
/// `source` must point to `size` readable bytes. `write` receives borrowed frame data
/// synchronously and may not unwind. The optional font provider and cancellation callback follow the same rule.
/// `viewport_dependent` may be null or point to a writable boolean.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_animate(
    source: *const u8,
    size: usize,
    load: Option<LoadFonts>,
    keep_going: Option<KeepGoing>,
    write: Option<WriteFrame>,
    context: *mut c_void,
    media_flags: u32,
    viewport_width: f32,
    viewport_height: f32,
    viewport_dependent: *mut bool,
) -> bool {
    if !viewport_dependent.is_null() {
        unsafe { viewport_dependent.write(false) };
    }
    let Some(write) = write else { return false };
    if source.is_null() || size == 0 || size > MAX_ANIMATION_SOURCE {
        return false;
    }
    let Some(media) = image_media(media_flags, viewport_width, viewport_height) else { return false };
    rust_result(|| {
        let bytes = unsafe { slice::from_raw_parts(source, size) };
        let active = || keep_going.is_none_or(|check| unsafe { check(context.cast_const()) });
        render_animation_at_viewport(
            bytes,
            load,
            &active,
            media,
            |canvas, uses_viewport, duration, loops, pixels| unsafe {
                if !viewport_dependent.is_null() {
                    viewport_dependent.write(uses_viewport);
                }
                write(
                    context,
                    canvas,
                    duration,
                    loops.unwrap_or(u32::MAX),
                    pixels.as_ptr(),
                    pixels.len(),
                )
            },
        )
        .is_some()
    })
}

/// # Safety
/// `source` must point to `size` readable bytes, and `canvas` must be writable.
/// Callbacks run synchronously with their borrowed context and may not unwind.
/// `viewport_dependent` may be null or point to a writable boolean.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_parse(
    source: *const u8,
    size: usize,
    load: Option<LoadFonts>,
    canvas: *mut Canvas,
    keep_going: Option<KeepGoing>,
    context: *const c_void,
    original_images: bool,
    media_flags: u32,
    viewport_width: f32,
    viewport_height: f32,
    viewport_dependent: *mut bool,
) -> *mut Drawing {
    if !viewport_dependent.is_null() {
        unsafe { viewport_dependent.write(false) };
    }
    if source.is_null() || size == 0 || size > input::MAX_SOURCE_BYTES || canvas.is_null() {
        return ptr::null_mut();
    }
    let Some(media) = image_media(media_flags, viewport_width, viewport_height) else { return ptr::null_mut() };
    let drawing = catch_unwind(|| {
        let active = || keep_going.is_none_or(|check| unsafe { check(context) });
        parse_drawing(
            unsafe { slice::from_raw_parts(source, size) },
            load,
            &active,
            original_images,
            media,
        )
    });
    let Ok(Some(drawing)) = drawing else {
        return ptr::null_mut();
    };
    unsafe { canvas.write(drawing.canvas) };
    if !viewport_dependent.is_null() {
        unsafe { viewport_dependent.write(drawing.viewport_dependent) };
    }
    Box::into_raw(Box::new(drawing))
}

/// # Safety
/// `drawing` must be null or a live drawing returned by `easymarkdown_svg_parse`.
/// `pixels` must point to `size` exclusive writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_render(
    drawing: *const Drawing,
    pixels: *mut u8,
    size: usize,
) -> bool {
    let Some(drawing) = (unsafe { drawing.as_ref() }) else {
        return false;
    };
    if pixels.is_null() || size != (drawing.canvas.width * drawing.canvas.height * 4) as usize {
        return false;
    }
    rust_result(|| render_pixels(drawing, unsafe { slice::from_raw_parts_mut(pixels, size) }))
}

/// # Safety
/// `drawing` must be null or a live drawing returned by `easymarkdown_svg_parse`.
/// `write` must consume its borrowed byte buffer synchronously and may not unwind.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_write(
    drawing: *const Drawing,
    write: Option<WriteMarkup>,
    context: *mut c_void,
) -> bool {
    let (Some(drawing), Some(write)) = (unsafe { drawing.as_ref() }, write) else {
        return false;
    };
    rust_result(|| {
        let markup = drawing.tree.to_string(&usvg::WriteOptions::default());
        markup.len() <= input::MAX_SOURCE_BYTES
            && unsafe { write(context, markup.as_ptr(), markup.len()) }
    })
}

fn rust_result(action: impl FnOnce() -> bool) -> bool {
    catch_unwind(AssertUnwindSafe(action)).unwrap_or(false)
}

/// # Safety
/// `drawing` must be null or the original pointer returned by `easymarkdown_svg_parse`, once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn easymarkdown_svg_free(drawing: *mut Drawing) {
    if !drawing.is_null() {
        drop(unsafe { Box::from_raw(drawing) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_offline_and_renders_bgra() {
        let source = br##"<svg xmlns="http://www.w3.org/2000/svg" width="12" height="8">
          <filter id="halo"><feGaussianBlur stdDeviation="1"/></filter>
          <rect x="2" y="2" width="6" height="4" fill="red" filter="url(#halo)"/>
        </svg>"##;
        let drawing = parse(source, None, &|| true).expect("filters should render offscreen");
        let mut pixels = vec![0; 12 * 8 * 4];
        assert!(render_pixels(&drawing, &mut pixels));
        let offset = (12 * 3 + 4) * 4;
        let pixel = &pixels[offset..offset + 4];
        assert_eq!(&pixel[..2], &[0, 0]);
        assert!(pixel[2] == pixel[3] && pixel[3] > 180);
    }

    #[test]
    fn rejects_external_references_even_in_advanced_drawings() {
        for payload in [
            "<style>@import 'example.invalid/colors';</style>",
            "<rect style='fill:u&#114;l(file:///temporary/image.svg)'/>",
            "<feImage href='example.invalid/image.svg'/>",
            "<g xml:base='file:///temporary/'/>",
            "<script>void(0)</script>",
            "<use id='cycle' href='#cycle'/>",
        ] {
            let source = format!(
                "<svg><filter id='f'><feGaussianBlur stdDeviation='2'/></filter>{payload}<rect width='5' height='6'/></svg>"
            );
            assert!(
                parse(source.as_bytes(), None, &|| true).is_none(),
                "{payload}"
            );
        }
        assert!(
            parse(
                b"<!DOCTYPE svg><svg><symbol id='icon'/></svg>",
                None,
                &|| true
            )
            .is_none()
        );
    }

    #[test]
    fn declines_excessive_pattern_tile_dimensions() {
        let source = br##"<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">
          <pattern id="tile" width="100000" height="100000" patternUnits="userSpaceOnUse">
            <rect width="32" height="32" fill="blue"/>
          </pattern><rect width="32" height="32" fill="url(#tile)"/>
        </svg>"##;
        assert!(parse(source, None, &|| true).is_none());
    }

    #[test]
    fn animation_respects_explicit_start_end_and_discrete_values() {
        let source = br#"<svg width="8" height="6"><rect width="8" height="6" fill="red">
          <animate attributeName="fill" values="green;blue" calcMode="discrete" keyTimes="0;.5"
              begin="40ms" dur="160ms" repeatCount="2"/>
        </rect></svg>"#;
        let mut samples = Vec::new();
        let mut time = 0;
        assert!(
            render_animation(source, None, &|| true, |_, delay, loops, pixels| {
                assert!(loops.is_none());
                samples.push((time, [pixels[0], pixels[1], pixels[2], pixels[3]]));
                time += delay;
                true
            })
            .is_some()
        );
        assert!(samples.contains(&(0, [0, 0, 255, 255])));
        assert!(samples.contains(&(40, [0, 128, 0, 255])));
        assert!(samples.contains(&(120, [255, 0, 0, 255])));
        assert!(samples.contains(&(200, [0, 128, 0, 255])));
        assert!(samples.contains(&(360, [0, 0, 255, 255])));
    }

    #[test]
    fn cancellation_interrupts_animation_before_the_next_frame() {
        let source = br#"<svg width="10" height="10"><rect width="3" height="3">
          <animate attributeName="x" values="0;5" dur="320ms"/>
        </rect></svg>"#;
        let count = std::cell::Cell::new(0);
        assert!(
            render_animation(source, None, &|| count.get() < 2, |_, _, _, _| {
                count.set(count.get() + 1);
                true
            })
            .is_none()
        );
        assert_eq!(count.get(), 2);
    }

    #[test]
    fn animates_along_a_local_motion_path() {
        let source = br##"<svg width="20" height="12"><defs><path id="track" d="M3,3 L13,3 L13,9"/></defs>
          <rect width="2" height="2" fill="red" transform="scale(.5)">
            <animateMotion rotate="auto" dur="160ms" fill="freeze"><mpath href="#track"/></animateMotion>
          </rect></svg>"##;
        let mut time = 0;
        assert!(
            render_animation(source, None, &|| true, |canvas, delay, _, pixels| {
                let alpha = |x: u32, y: u32| pixels[((y * canvas.width + x) * 4 + 3) as usize];
                if time == 0 {
                    assert_eq!(alpha(3, 3), 255);
                    assert_eq!(alpha(4, 3), 0);
                } else if time == 80 {
                    assert_eq!(alpha(11, 3), 255);
                } else if time == 160 {
                    assert_eq!(alpha(12, 9), 255);
                    assert_eq!(alpha(13, 9), 0);
                }
                time += delay;
                true
            })
            .is_some()
        );
    }
}
