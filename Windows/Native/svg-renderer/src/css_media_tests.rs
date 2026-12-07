use super::*;

#[test]
fn viewport_rendering_keeps_root_attribute_selectors_unchanged() {
    let source = br#"<svg width='80' height='40' viewBox='0 0 80 40'>
        <style>@media (max-width: 50px) { svg[width='80'][height='40'] rect { fill: blue; } }</style>
        <rect width='80' height='40' fill='red'/>
    </svg>"#;
    let media = image_media(0, 30.0, 15.0).unwrap();
    let drawing = parse_drawing(source, None, &|| true, false, media).unwrap();
    let mut pixels = vec![0; 30 * 15 * 4];
    assert!(render_pixels(&drawing, &mut pixels));
    assert_eq!(pixel(&drawing.canvas, &pixels, 1), BLUE);
}

type Pixel = [u8; 4];

const RED: Pixel = [0, 0, 255, 255];
const BLUE: Pixel = [255, 0, 0, 255];
const GREEN: Pixel = [0, 255, 0, 255];
const WHITE: Pixel = [255, 255, 255, 255];

fn pixel(canvas: &Canvas, bytes: &[u8], x: u32) -> Pixel {
    pixel_at(canvas, bytes, x, 1)
}

fn pixel_at(canvas: &Canvas, bytes: &[u8], x: u32, y: u32) -> Pixel {
    let offset = ((canvas.width * y + x) * 4) as usize;
    bytes[offset..offset + 4].try_into().unwrap()
}

fn rendered(drawing: &Drawing, x: u32) -> Pixel {
    rendered_at(drawing, x, 1)
}

fn rendered_at(drawing: &Drawing, x: u32, y: u32) -> Pixel {
    let mut pixels = vec![0; (drawing.canvas.width * drawing.canvas.height * 4) as usize];
    assert!(render_pixels(drawing, &mut pixels));
    pixel_at(&drawing.canvas, &pixels, x, y)
}

#[test]
fn default_media_matches_light_and_preserves_the_stylesheet_cascade() {
    let source = br#"<svg width='8' height='6'>
      <style><![CDATA[
        .paint { fill: red !important; }
        @media print, screen and (prefers-color-scheme: LIGHT) {
          .paint { fill: lime !important; }
          @media (prefers-reduced-motion: no-preference) {
            #last { fill: yellow !important; }
          }
        }
        @media (prefers-color-scheme: dark) { .paint { fill: blue !important; } }
        @media (min-device-width: 1px) { .paint { fill: black !important; } }
      ]]></style>
      <style media='print'>.paint { fill: black !important; }</style>
      <style media='not print'>#last { fill: aqua !important; }</style>
      <rect class='paint' width='4' height='6'/>
      <rect id='last' class='paint' x='4' width='4' height='6'/>
    </svg>"#;
    let drawing = parse(source, None, &|| true).expect("conditional SVG renders");
    assert_eq!(rendered(&drawing, 2), GREEN);
    assert_eq!(rendered(&drawing, 6), [255, 255, 0, 255]);
    let dark = parse_drawing(
        source,
        None,
        &|| true,
        false,
        MediaPreferences::from_flags(1),
    )
    .expect("the same SVG renders in dark mode");
    assert_eq!(rendered(&dark, 2), BLUE);
    assert!(dark.canvas == drawing.canvas);
}

#[test]
fn conditional_keyframes_and_static_poster_use_the_same_media() {
    let source = br#"<svg width='8' height='6'>
      <style>
        rect { animation: paint 80ms linear both !important; }
        @keyframes paint { from { fill: red; } to { fill: lime; } }
        @media (prefers-color-scheme: light) {
          &#64;keyfram&#x65;s paint { from { fill: blue; } to { fill: white; } }
        }
        @media (prefers-reduced-motion: reduce) { rect { animation: none !important; } }
      </style>
      <style media='(prefers-reduced-motion) and (prefers-color-scheme: dark)'>
        rect { fill: red !important; }
      </style>
      <rect width='8' height='6' fill='white'/>
    </svg>"#;
    for (flags, first, last) in [
        (0, BLUE, Some(WHITE)),
        (1, RED, Some(GREEN)),
        (2, WHITE, None),
        (3, RED, None),
    ] {
        let media = MediaPreferences::from_flags(flags);
        let mut frames = Vec::new();
        let animation =
            render_animation_with_preferences(source, None, &|| true, media, |canvas, _, _, pixels| {
                frames.push(pixel(canvas, pixels, 2));
                true
            });
        assert_eq!(animation.is_some(), last.is_some());
        assert_eq!(frames.first(), last.map(|_| first).as_ref());
        assert_eq!(frames.last(), last.as_ref());
        let drawing = parse_drawing(source, None, &|| true, false, media)
            .expect("conditional poster renders");
        assert_eq!(rendered(&drawing, 2), first);
    }
}

#[test]
fn inactive_media_still_enforces_external_resource_restrictions() {
    for css in [
        "<style>@media (prefers-color-scheme: dark) { rect { fill: url(https://example.invalid/a); } }</style>",
        "<style media='print'>rect { fill: ur/**/l(file:///temporary/a.svg); }</style>",
        "<style>@media print { @keyframes a { to { filter: url(../../a.svg#effect); } } }</style>",
        "<style>@media print { @import 'https://example.invalid/paint.css'; }</style>",
        "<style>@media (max-width: 2px) { rect { fill: url(file:///temporary/a.svg); } }</style>",
    ] {
        let source = format!("<svg width='8' height='6'>{css}<rect width='8' height='6'/></svg>");
        assert!(parse(source.as_bytes(), None, &|| true).is_none(), "{css}");
    }
}

#[test]
fn media_logic_and_xml_entities_survive_vector_round_trip() {
    let svg = br#"<svg width='6' height='4'>
      <style data-sample='>'>
        [data-value='a&amp;b'] { fill: red; }
        &#64;MeDiA only screen and ((prefers-color-scheme: dark) or (prefers-reduced-motion: reduce)) {
          [data-value='a&amp;b'] { fill: blue; }
        }
        @media not (min-device-width: 200px) { rect { fill: black !important; } }
        @media not (prefers-color-scheme: dark) { rect { stroke: transparent; } }
      </style>
      <rect data-value='a&amp;b' width='6' height='4'/>
    </svg>"#;
    for (flags, expected) in [(0, RED), (1, BLUE), (2, BLUE)] {
        let drawing = parse_drawing(svg, None, &|| true, true, MediaPreferences::from_flags(flags))
            .expect("original SVG is prepared");
        let markup = drawing.tree.to_string(&usvg::WriteOptions::default());
        assert!(!markup.contains("@media"));
        let xml = input::parse_xml(&markup).unwrap();
        let vector = convert(&xml, &usvg::Options::default(), false, &input::DocumentFeatures::default()).unwrap();
        assert_eq!(rendered(&vector, 2), expected);
    }
}

#[test]
fn canvas_remains_available_when_media_hides_all_geometry() {
    let svg = br#"<svg width='6' height='4'>
      <style media='(prefers-color-scheme: dark)'>rect { display: none; }</style>
      <rect width='6' height='4' fill='red'/>
    </svg>"#;
    let light = parse(svg, None, &|| true).unwrap();
    let dark = parse_drawing(svg, None, &|| true, false, MediaPreferences::from_flags(1)).unwrap();
    assert!(dark.canvas == light.canvas);
    assert_eq!(rendered(&light, 2), RED);
    assert_eq!(rendered(&dark, 2), [0, 0, 0, 0]);
}

#[test]
fn media_normalization_keeps_embedded_raster_source_ranges() {
    let gif = [
        b'G', b'I', b'F', b'8', b'9', b'a', 1, 0, 1, 0, 0x80, 0, 0, 255, 0, 0, 0, 0, 0,
        0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 0x01, 0, 0x3b,
    ];
    let encoded = gif
        .iter()
        .map(|byte| format!("%{byte:02X}"))
        .collect::<String>();
    let svg = format!(
        "<svg width='6' height='4'><image width='4' height='4' href='data:image/gif,{encoded}'/>
         <style>@media(prefers-color-scheme: dark) {{ rect {{ fill: blue; }} }}</style>
         <rect x='4' width='2' height='4' fill='lime'/></svg>"
    );
    let dark = parse_drawing(
        svg.as_bytes(),
        None,
        &|| true,
        false,
        MediaPreferences::from_flags(1),
    )
    .unwrap();
    assert_eq!(rendered(&dark, 2), RED);
    assert_eq!(rendered(&dark, 5), BLUE);
}

#[test]
fn nesting_and_selector_budgets_include_inactive_queries() {
    let source = format!(
        "<svg width='6' height='4'><style>{}rect{{fill:red}}{}</style><rect width='6' height='4'/></svg>",
        "@media print {".repeat(css_media::MAX_DEPTH + 1),
        "}".repeat(css_media::MAX_DEPTH + 1),
    );
    assert!(parse(source.as_bytes(), None, &|| true).is_none());
    let source = format!(
        "<svg width='6' height='4'><style>{}</style><rect width='6' height='4'/></svg>",
        "@media print { rect { fill: red; } }".repeat(65),
    );
    assert!(parse(source.as_bytes(), None, &|| true).is_none());
}

#[test]
fn viewport_conditions_use_the_natural_size_until_a_layout_size_is_available() {
    let source = br#"<svg width='120' height='60' viewBox='0 0 12 6'>
      <style>@media (60px &lt; width &lt;= 7.5em) and (aspect-ratio &gt; 1/1) {
        rect { fill: lime; }
      }</style>
      <style media='(orientation: portrait), (min-height: 80px)'>rect { fill: blue; }</style>
      <rect width='12' height='6' fill='red'/>
    </svg>"#;
    let drawing = parse(source, None, &|| true).unwrap();
    assert_eq!((drawing.canvas.source_width, drawing.canvas.source_height), (120, 60));
    assert_eq!(rendered(&drawing, 60), GREEN);
}

#[test]
fn viewport_conditions_select_the_poster_and_the_animation_together() {
    let source = br#"<svg width='24' height='12'>
      <style>
        @keyframes pulse { from { fill: blue; } to { fill: lime; } }
        @media (min-width: 24px) and (orientation: landscape) {
          rect { animation: pulse 80ms linear both; }
        }
      </style>
      <rect width='100%' height='100%' fill='red'/>
    </svg>"#;
    for (size, first, last) in [
        (None, BLUE, Some(GREEN)),
        (Some((48.0, 18.0)), BLUE, Some(GREEN)),
        (Some((24.0, 48.0)), RED, None),
    ] {
        let viewport = size.and_then(|(width, height)| Viewport::new(width, height));
        let media = MediaPreferences::default().with_viewport(viewport);
        let mut frames = Vec::new();
        let drawn = render_animation_at_viewport(source, None, &|| true, media, |canvas, responsive, _, _, pixels| {
            assert!(responsive);
            assert_eq!((canvas.source_width, canvas.source_height), (24, 12));
            if let Some((width, height)) = size {
                assert_eq!((canvas.width, canvas.height), (width as u32, height as u32));
            }
            frames.push(pixel(canvas, pixels, 2));
            true
        });
        assert_eq!(drawn.is_some(), last.is_some());
        let drawing = parse_drawing(source, None, &|| true, false, media).unwrap();
        assert_eq!(rendered(&drawing, 2), first);
        assert_eq!(frames.first(), last.map(|_| first).as_ref());
        assert_eq!(frames.last(), last.as_ref());
    }
}

#[test]
fn the_same_svg_follows_each_viewport_without_changing_its_natural_size() {
    let source = br#"<svg xmlns='http://www.w3.org/2000/svg' viewBox='-6 -3 12 6' style='width:180px!important;height:90px'>
      <style>@media (orientation: portrait) { svg { width: 999px!important; height: 999px!important; } rect { fill: blue; } }</style>
      <rect x='-6' y='-3' width='12' height='6' fill='red'/>
    </svg>"#;
    let render = |width, height| {
        parse_drawing(source, None, &|| true, false, image_media(0, width, height).unwrap()).unwrap()
    };
    let natural = render(0.0, 0.0);
    let landscape = render(120.0, 60.0);
    let portrait = render(80.0, 160.0);
    for drawing in [&natural, &landscape, &portrait] {
        assert!(drawing.viewport_dependent);
        assert_eq!((drawing.canvas.source_width, drawing.canvas.source_height), (180, 90));
    }
    assert_eq!((natural.canvas.width, natural.canvas.height), (180, 90));
    assert_eq!((landscape.canvas.width, landscape.canvas.height), (120, 60));
    assert_eq!((portrait.canvas.width, portrait.canvas.height), (80, 160));
    assert_eq!(rendered_at(&landscape, 60, 30), RED);
    assert_eq!(rendered_at(&portrait, 40, 80), BLUE);
    assert_eq!(rendered_at(&portrait, 40, 15), [0; 4]);
}

#[test]
fn media_ranges_resolve_units_and_direction_in_css_pixels() {
    let viewport = MediaPreferences::default().with_viewport(Viewport::new(96.0, 96.0));
    for query in [
        "(width: 1in)",
        "(width = 6rem)",
        "(min-height: 2.54cm) and (max-height: 25.4mm)",
        "(width >= 72pt) and (width <= 6pc)",
        "(6em <= width <= 101.6q)",
        "(97px > width >= 96px)",
        "(orientation: portrait) and (aspect-ratio: 1 / 1)",
        "(min-aspect-ratio: 1) and (aspect-ratio <= 2/2)",
        "not (orientation: landscape)",
    ] {
        assert!(viewport.matches(query), "expected {query}");
    }
    for query in [
        "(width > 96px)",
        "(max-height: 95px)",
        "(orientation: landscape)",
        "(95px < width > 97px)",
        "(width: 96)",
        "(aspect-ratio: 1/0)",
        "not (device-width: 96px)",
    ] {
        assert!(!viewport.matches(query), "unexpected {query}");
    }
}

#[test]
fn resized_viewport_metadata_is_separate_from_other_media_preferences() {
    let source = br#"<svg viewBox='0 0 12 6'>
      <style media='(prefers-color-scheme: dark)'>rect { fill: blue; }</style>
      <rect width='12' height='6' fill='red'/>
    </svg>"#;
    let drawing = parse_drawing(source, None, &|| true, false, image_media(1, 2_560.0, 1_280.0).unwrap()).unwrap();
    assert!(!drawing.viewport_dependent);
    assert_eq!((drawing.canvas.source_width, drawing.canvas.source_height), (300, 150));
    assert_eq!((drawing.canvas.width, drawing.canvas.height), (1_280, 640));
    assert_eq!(rendered(&drawing, 4), BLUE);
    assert!(image_media(0, f32::NAN, 10.0).is_none());
    assert!(image_media(0, 10.0, 0.0).is_none());
    assert!(image_media(0, 16_384.0, 16_384.0).is_none());
}

fn probe_size(source: &[u8], flags: u32, active: Option<KeepGoing>) -> (bool, (f32, f32)) {
    let (mut width, mut height) = (-1.0, -1.0);
    let admitted = unsafe {
        easymarkdown_svg_responsive_size(
            source.as_ptr(),
            source.len(),
            active,
            ptr::null(),
            flags,
            &mut width,
            &mut height,
        )
    };
    (admitted, (width, height))
}

#[test]
fn responsive_size_probe_uses_the_appearance_cascade_before_viewport_rules() {
    let source = br#"<s:svg xmlns:s='http://www.w3.org/2000/svg' height='59.5' viewBox='0 0 12 6'>
      <s:style>
        @media (prefers-color-scheme: dark) { svg { width: 199.5px; height: 99.5px; } }
        @media (min-width: 1px) { svg { width: 900px; height: 500px; } }
      </s:style>
      <s:rect width='12' height='6' fill='red'/>
    </s:svg>"#;
    for (flags, size) in [(0, (119.0_f32, 59.5_f32)), (1, (199.5, 99.5))] {
        assert_eq!(probe_size(source, flags, None), (true, size));
        let media = image_media(flags, 80.5, 40.25).unwrap();
        let drawing = parse_drawing(source, None, &|| true, false, media).unwrap();
        assert!(drawing.viewport_dependent);
        assert_eq!(
            (drawing.canvas.source_width, drawing.canvas.source_height),
            (size.0.ceil() as u32, size.1.ceil() as u32),
        );
        assert_eq!((drawing.canvas.width, drawing.canvas.height), (81, 40));
        assert_eq!(rendered_at(&drawing, 40, 20), RED);
    }
}

#[test]
fn missing_and_percentage_dimensions_use_the_default_image_rectangle() {
    let cases = [
        ("viewBox='10 20 800 200'", (300.0, 75.0)),
        ("viewBox='10 20 800 200' width='25%' height='80%'", (300.0, 75.0)),
        ("viewBox='10 20 200 400'", (75.0, 150.0)),
        ("viewBox='10 20 800 200' width='50%' height='90'", (360.0, 90.0)),
        ("width='25%' height='80%'", (300.0, 150.0)),
    ];
    for (attributes, (width, height)) in cases {
        let source = format!("<svg {attributes}><style>@media (min-width: 1px) {{rect {{fill: blue}}}}\
            </style><rect x='10' y='20' width='800' height='400'/></svg>");
        let (admitted, size) = probe_size(source.as_bytes(), 0, None);
        assert!(admitted, "{attributes}");
        assert_eq!(size, (width, height), "{attributes}");
        let drawing = parse(source.as_bytes(), None, &|| true).unwrap();
        assert_eq!((drawing.canvas.width, drawing.canvas.height), (width as u32, height as u32));
        assert_eq!(rendered_at(&drawing, 30, 30), BLUE, "{attributes}");
    }
}

#[test]
fn font_relative_root_dimensions_use_the_cascaded_font_size() {
    let source = br#"<svg width='10ex' height='3em' font-size='10'>
        <style>svg { font-size: 150%; }
            @media (min-width: 100px) { svg { font-size: 200px; } rect { fill: blue; } }
        </style><rect width='100%' height='100%' fill='red'/></svg>"#;
    assert_eq!(probe_size(source, 0, None), (true, (120.0, 72.0)));
    let drawing = parse(source, None, &|| true).unwrap();
    assert_eq!((drawing.canvas.width, drawing.canvas.height), (120, 72));
    assert_eq!(rendered(&drawing, 3), BLUE);
}

#[test]
fn responsive_size_probe_leaves_other_images_to_the_regular_decoder() {
    for source in [
        &b"not XML"[..],
        b"<svg width='10' height='5'><rect width='10' height='5'/></svg>",
        b"<svg width='10' height='5'><style media='(prefers-color-scheme: dark)'>rect { fill: blue; }</style></svg>",
        b"<svg width='10' height='5'><style>@media (width: 1px) { rect { fill: url(file:///image.svg); } }</style></svg>",
    ] {
        assert_eq!(probe_size(source, 0, None), (false, (-1.0, -1.0)));
    }

    unsafe extern "C" fn cancelled(_: *const c_void) -> bool {
        false
    }
    let source = b"<svg width='10' height='5'><style media='(width: 10px)'>rect { fill: red; }</style></svg>";
    assert_eq!(probe_size(source, 0, None), (true, (10.0, 5.0)));
    assert_eq!(probe_size(source, 0, Some(cancelled)), (false, (-1.0, -1.0)));
}
