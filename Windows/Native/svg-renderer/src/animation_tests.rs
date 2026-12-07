use super::*;

type Pixel = [u8; 4];

fn pixel(canvas: &Canvas, bytes: &[u8], x: u32, y: u32) -> Pixel {
    let index = ((y * canvas.width + x) * 4) as usize;
    bytes[index..index + 4].try_into().unwrap()
}

#[test]
fn svg_animates_its_view_box_without_resizing_the_image() {
    let source = br#"<svg width='40' height='20' viewBox='0 0 40 20'>
        <rect width='20' height='20' fill='red'/>
        <rect x='20' width='20' height='20' fill='blue'/>
        <rect x='40' width='40' height='20' fill='lime'/>
        <animate attributeName='viewBox' from='0 0 40 20' to='40 0 40 20' dur='160ms' fill='freeze'/>
    </svg>"#;
    let mut time = 0;
    let mut samples = Vec::new();
    assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
        assert_eq!((canvas.width, canvas.height), (40, 20));
        if matches!(time, 0 | 80 | 160) {
            samples.push(pixel(canvas, pixels, 5, 10));
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(samples, [[0, 0, 255, 255], [255, 0, 0, 255], [0, 255, 0, 255]]);
}

#[test]
fn svg_changes_the_view_box_ratio_without_changing_its_intrinsic_size() {
    let source = br#"<svg viewBox='0 0 120 60' preserveAspectRatio='none'>
        <rect width='60' height='60' fill='red'/>
        <rect x='60' width='60' height='60' fill='blue'/>
        <animate attributeName='viewBox' from='0 0 120 60' to='0 0 60 60' dur='160ms' fill='freeze'/>
    </svg>"#;
    let mut time = 0;
    let mut samples = Vec::new();
    assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
        assert_eq!((canvas.source_width, canvas.source_height), (300, 150));
        assert_eq!((canvas.width, canvas.height), (300, 150));
        if matches!(time, 0 | 80 | 160) {
            samples.push(pixel(canvas, pixels, 180, 20));
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(samples, [[255, 0, 0, 255], [0, 0, 255, 255], [0, 0, 255, 255]]);
}

#[test]
fn animated_dash_patterns_repeat_to_a_common_length() {
    let css = br#"<svg width='30' height='10'>
        <style>
            @keyframes dash { from { stroke-dasharray: 4 4 } to { stroke-dasharray: 12 4 12 4 } }
            path { animation: dash 160ms linear both; }
        </style><path d='M0 4H30' stroke='red' stroke-width='2'/></svg>"#;
    let svg = br#"<svg width='30' height='10'>
        <path d='M0 4H30' stroke='red' stroke-width='2' stroke-dasharray='4 4'>
            <animate attributeName='stroke-dasharray' from='4 4' to='12 4 12 4' dur='160ms' fill='freeze'/>
        </path></svg>"#;
    for source in [css.as_slice(), svg.as_slice()] {
        let mut time = 0;
        let mut samples = Vec::new();
        assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            if matches!(time, 0 | 80 | 160) {
                samples.push([pixel(canvas, pixels, 5, 4), pixel(canvas, pixels, 10, 4)]);
            }
            time += duration;
            true
        }).is_some());
        let red = [0, 0, 255, 255];
        let clear = [0; 4];
        assert_eq!(samples, [[clear, red], [red, clear], [red, red]]);
    }
}

#[test]
fn a_late_animation_keeps_its_delay_and_uses_few_samples() {
    let source = br#"<svg width='12' height='6'>
        <rect width='12' height='6' fill='red'>
            <animate attributeName='fill' from='red' to='blue' begin='30s' dur='160ms' fill='freeze'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut frames = Vec::new();
    assert!(render_animation(source, None, &|| true, |canvas, duration, loops, pixels| {
        assert_eq!(loops, None);
        frames.push((time, pixel(canvas, pixels, 3, 3)));
        time += duration;
        true
    }).is_some());
    assert_eq!(frames, [
        (0, [0, 0, 255, 255]),
        (30_000, [0, 0, 255, 255]),
        (30_040, [64, 0, 191, 255]),
        (30_080, [128, 0, 128, 255]),
        (30_120, [191, 0, 64, 255]),
        (30_160, [255, 0, 0, 255]),
    ]);
}

#[test]
fn a_long_repeating_animation_preserves_its_period_within_the_frame_budget() {
    let source = br#"<svg width='12' height='6'>
        <rect width='12' height='6' fill='red'>
            <animate attributeName='fill' from='red' to='blue' dur='24s' repeatCount='indefinite'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut count = 0;
    let mut middle = None;
    assert!(render_animation(source, None, &|| true, |canvas, duration, loops, pixels| {
        assert_eq!(loops, Some(0));
        if time == 12_000 {
            middle = Some(pixel(canvas, pixels, 3, 3));
        }
        time += duration;
        count += 1;
        true
    }).is_some());
    assert_eq!(time, 24_000);
    assert!((10..=300).contains(&count));
    assert_eq!(middle, Some([128, 0, 128, 255]));
}

#[test]
fn discrete_svg_values_and_motion_keep_short_intervals_between_regular_samples() {
    let source = br#"<svg width='24' height='8'>
        <rect width='24' height='8' fill='red'>
            <animate attributeName='fill' begin='10ms' dur='100ms' repeatCount='2' calcMode='discrete'
                values='red;blue;red' keyTimes='0;.12;.17'/>
        </rect>
        <rect y='4' width='2' height='3' fill='lime'>
            <animateMotion path='M0 0H10' begin='10ms' dur='100ms' repeatCount='2' calcMode='discrete'
                keyPoints='0;1;0' keyTimes='0;.12;.17'/>
        </rect>
    </svg>"#;
    let mut time = 0;
    let mut frames = Vec::new();
    assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
        frames.push((time, pixel(canvas, pixels, 5, 2), pixel(canvas, pixels, 11, 5)));
        time += duration;
        true
    }).is_some());
    let red = [0, 0, 255, 255];
    for (begin, end) in [(22, 27), (122, 127)] {
        assert!(frames.contains(&(begin, [255, 0, 0, 255], [0, 255, 0, 255])), "{frames:?}");
        assert!(frames.contains(&(end, red, red)), "{frames:?}");
    }
}

#[test]
fn stepped_css_keeps_its_jump_times_in_both_directions() {
    let source = br#"<svg width='8' height='6'>
        <style>
            @keyframes paint { from { fill: red; } to { fill: blue; } }
            rect { animation: paint 100ms steps(4, end) 7ms 2 alternate both; }
        </style><rect width='8' height='6'/>
    </svg>"#;
    let mut time = 0;
    let mut frames = Vec::new();
    assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
        frames.push((time, pixel(canvas, pixels, 3, 3)));
        time += duration;
        true
    }).is_some());
    for expected in [
        (32, [64, 0, 191, 255]), (57, [128, 0, 128, 255]), (82, [191, 0, 64, 255]),
        (107, [255, 0, 0, 255]), (108, [191, 0, 64, 255]), (133, [128, 0, 128, 255]),
    ] {
        assert!(frames.contains(&expected), "{expected:?}: {frames:?}");
    }
}

#[test]
fn stepped_css_keeps_integer_thresholds_and_fill_phases() {
    for (timing, checks) in [
        ("100ms steps(100, end) both", &[(29, 74), (100, 255)][..]),
        ("100ms steps(10, end) -90ms reverse both", &[(0, 26), (1, 0)][..]),
        ("100ms step-start 40ms both", &[(0, 0), (40, 255)][..]),
        ("100ms step-start reverse both", &[(0, 255), (100, 0)][..]),
    ] {
        let source = format!("<svg width='8' height='6'><style>
            @keyframes paint {{ from {{ fill: red; }} to {{ fill: blue; }} }}
            rect {{ animation: paint {timing}; }}
            </style><rect width='8' height='6'/></svg>");
        let mut time = 0;
        let mut frames = Vec::new();
        assert!(render_animation(source.as_bytes(), None, &|| true, |canvas, duration, _, pixels| {
            frames.push((time, pixel(canvas, pixels, 3, 3)[0]));
            time += duration;
            true
        }).is_some());
        for check in checks {
            assert!(frames.contains(check), "{timing}: missing {check:?} in {frames:?}");
        }
    }
}

#[test]
fn alternating_step_end_does_not_charge_unchanged_iteration_boundaries() {
    let source = br#"<svg width='8' height='6'>
        <style>@keyframes paint { from { fill: red; } to { fill: blue; } }
        rect { animation: paint 100ms step-end 200 alternate both; }</style>
        <rect width='8' height='6'/></svg>"#;
    let mut time = 0;
    let mut blue = 0;
    let mut count = 0;
    assert!(render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
        if pixel(canvas, pixels, 3, 3) == [255, 0, 0, 255] {
            assert_eq!((time % 200, duration), (100, 1));
            blue += 1;
        }
        time += duration;
        count += 1;
        true
    }).is_some());
    assert_eq!(blue, 100);
    assert_eq!(time, 20_040);
    assert!(count <= 300);
}

#[test]
fn exact_transitions_still_obey_the_frame_limit() {
    let source = br#"<svg width='8' height='6'>
        <rect width='8' height='6' fill='red'>
            <animate attributeName='fill' dur='4ms' repeatCount='200' calcMode='discrete' values='red;blue'/>
        </rect></svg>"#;
    let mut count = 0;
    assert!(render_animation(source, None, &|| true, |_, _, _, _| {
        count += 1;
        true
    }).is_none());
    assert_eq!(count, 0);
    let drawing = parse(source, None, &|| true).unwrap();
    let mut pixels = vec![0; 8 * 6 * 4];
    assert!(render_pixels(&drawing, &mut pixels));
    assert_eq!(pixel(&drawing.canvas, &pixels, 3, 3), [0, 0, 255, 255]);
}

#[test]
fn css_keyframes_animate_multiple_properties_over_inline_style() {
    let source = br#"<svg width='16' height='8'>
      <style><![CDATA[
        .paint { animation: slide 160ms linear both; }
        @keyframes slide {
          from { transform: translateX(2px); fill: red; opacity: .5; }
          50%  { transform: translateX(6px); fill: yellow; opacity: 1; }
          to   { transform: translateX(10px); fill: blue; opacity: 1; }
        }
      ]]></style>
      <rect class='paint' y='2' width='3' height='4' style='fill: green'/>
    </svg>"#;
    let mut ticks = 0;
    let mut checked = 0;
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, loops, pixels| {
            assert!(loops.is_none());
            let expected = match ticks {
                0 => Some((3, [0, 0, 128, 128])),
                80 => Some((7, [0, 255, 255, 255])),
                160 => Some((11, [255, 0, 0, 255])),
                _ => None,
            };
            if let Some((x, color)) = expected {
                checked += 1;
                assert_eq!(pixel(canvas, pixels, x, 3), color);
            }
            ticks += duration;
            true
        })
        .is_some()
    );
    assert_eq!(checked, 3);
    let poster = parse(source, None, &|| true).unwrap();
    let mut pixels = vec![0; 16 * 8 * 4];
    assert!(render_pixels(&poster, &mut pixels));
    assert_eq!(pixel(&poster.canvas, &pixels, 3, 3), [0, 0, 128, 128]);
}

#[test]
fn css_longhands_respect_delay_direction_and_important() {
    let source = br#"<svg width='8' height='6'>
      <style>
        @keyframes fade { from { opacity: 0; fill: red; } to { opacity: 1; fill: blue; } }
        rect { animation-name: fade; animation-duration: .16s; animation-delay: 40ms;
               animation-direction: reverse; animation-fill-mode: both; animation-timing-function: linear;
               fill: red !important; }
        #winner { fill: lime !important; }
        rect#winner { fill: black; }
      </style>
      <rect id='winner' width='8' height='6'/>
    </svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((time, pixel(canvas, pixels, 3, 3)));
            time += duration;
            true
        })
        .is_some()
    );
    assert!(seen.contains(&(0, [0, 255, 0, 255])));
    assert!(seen.contains(&(120, [0, 128, 0, 128])));
    assert!(seen.contains(&(200, [0, 0, 0, 0])));
}

#[test]
fn static_important_styles_follow_order_and_inline_precedence() {
    let source = br#"<svg width='8' height='6'>
      <style>
        .paint { fill: red !important; }
        .paint { fill: lime !important; }
      </style>
      <g opacity='.5' style='mix-blend-mode: multiply'>
        <rect class='paint' width='4' height='6'/>
        <rect class='paint' x='4' width='4' height='6' style='fill: blue !important; fill: yellow'/>
      </g>
    </svg>"#;
    let drawing = parse(source, None, &|| true).unwrap();
    let mut pixels = vec![0; 8 * 6 * 4];
    assert!(render_pixels(&drawing, &mut pixels));
    assert_eq!(pixel(&drawing.canvas, &pixels, 2, 3), [0, 128, 0, 128]);
    assert_eq!(pixel(&drawing.canvas, &pixels, 6, 3), [128, 0, 0, 128]);
}

#[test]
fn missing_css_keyframe_endpoint_uses_the_inherited_fill() {
    let source = br#"<svg width='8' height='6'>
      <style>.palette { fill: lime; } @keyframes paint { to { fill: red; } }</style>
      <g class='palette'><g><rect width='8' height='6' style='animation: paint 80ms linear both'/></g></g>
    </svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((time, pixel(canvas, pixels, 3, 3)));
            time += duration;
            true
        })
        .is_some()
    );
    assert_eq!(seen.first(), Some(&(0, [0, 255, 0, 255])));
    assert_eq!(seen.last(), Some(&(80, [0, 0, 255, 255])));
}

#[test]
fn svg_can_start_after_another_animation_and_stop_with_it() {
    let source = br#"<svg width='8' height='6'>
      <rect width='4' height='6' fill='red'>
        <animate attributeName='fill' begin='intro.end + 40ms' end='release.begin' dur='80ms'
                 values='lime;blue' repeatCount='indefinite'/>
      </rect>
      <rect x='4' width='4' height='6' fill='red'>
        <animate id='intro' attributeName='opacity' from='1' to='0.5' begin='00:00.040' dur='80ms'/>
        <set id='release' attributeName='fill' to='lime' begin='intro.end+160ms'/>
      </rect>
    </svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((
                time,
                pixel(canvas, pixels, 2, 3),
                pixel(canvas, pixels, 6, 3),
            ));
            time += duration;
            true
        })
        .is_some()
    );
    assert!(seen.contains(&(120, [0, 0, 255, 255], [0, 0, 255, 255])));
    assert!(seen.contains(&(160, [0, 255, 0, 255], [0, 0, 255, 255])));
    assert!(seen.contains(&(240, [0, 255, 0, 255], [0, 0, 255, 255])));
    assert!(seen.iter().any(|&(time, left, right)| time == 280
        && left == [0, 0, 255, 255]
        && right == [0, 255, 0, 255]));
}

#[test]
fn svg_restart_list_and_repeat_duration_are_sampled_at_exact_boundaries() {
    let source = br#"<svg width='8' height='6'><rect width='8' height='6' fill='red'>
        <animate attributeName='fill' begin='20ms;100ms' dur='40ms' repeatDur='70ms'
                 values='lime;blue' calcMode='discrete'/>
      </rect></svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((time, pixel(canvas, pixels, 2, 3)));
            time += duration;
            true
        })
        .is_some()
    );
    for (time, pixel) in [
        (0, [0, 0, 255, 255]),
        (20, [0, 255, 0, 255]),
        (90, [0, 0, 255, 255]),
        (100, [0, 255, 0, 255]),
        (170, [0, 0, 255, 255]),
    ] {
        assert!(seen.contains(&(time, pixel)), "{time}: {seen:?}");
    }
}

#[test]
fn svg_later_start_wins_until_it_ends_with_document_order_breaking_ties() {
    let source = br#"<svg width='8' height='6'><rect width='8' height='6' fill='red'>
        <animate attributeName='fill' begin='80ms;240ms' dur='80ms' values='lime;lime'/>
        <animate attributeName='fill' begin='0s;240ms' dur='320ms' values='blue;blue'/>
      </rect></svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((time, pixel(canvas, pixels, 2, 3)));
            time += duration;
            true
        })
        .is_some()
    );
    for expected in [
        (0, [255, 0, 0, 255]),
        (80, [0, 255, 0, 255]),
        (160, [255, 0, 0, 255]),
        (240, [255, 0, 0, 255]),
        (560, [0, 0, 255, 255]),
    ] {
        assert!(seen.contains(&expected), "{expected:?}: {seen:?}");
    }
}

#[test]
fn svg_by_uses_the_underlying_animation_and_from_by_can_replace_it() {
    let source = br#"<svg width='24' height='8'>
        <rect x='2' width='2' height='4' fill='red'>
          <animate attributeName='x' from='2' to='10' dur='160ms' fill='freeze'/>
          <animate attributeName='x' by='8' begin='40ms' dur='80ms'/>
        </rect>
        <rect y='4' x='2' width='2' height='4' fill='blue'>
          <animate attributeName='x' from='4px' by='8' dur='80ms' fill='freeze'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut checked = false;
    assert!(
        render_animation(source, None, &|| true, |size, duration, _, pixels| {
            if time == 80 {
                assert_eq!(pixel(size, pixels, 10, 1), [0, 0, 255, 255]);
                assert_eq!(pixel(size, pixels, 6, 1), [0, 0, 0, 0]);
                assert_eq!(pixel(size, pixels, 12, 5), [255, 0, 0, 255]);
                checked = true;
            }
            time += duration;
            true
        })
        .is_some()
    );
    assert!(checked);
}

#[test]
fn svg_additive_transform_retains_the_base_and_accumulates_by_iteration() {
    let source = br#"<svg width='36' height='4'>
        <rect width='2' height='4' fill='lime' transform='translate(4 0) scale(2 1)'>
          <animateTransform attributeName='transform' type='translate' from='1 0' by='3 0'
                  additive='sum' accumulate='sum' dur='80ms' repeatCount='2' fill='freeze'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |size, duration, _, pixels| {
            let left = (0..size.width).find(|&x| pixel(size, pixels, x, 1) == [0, 255, 0, 255]);
            seen.push((time, left));
            time += duration;
            true
        })
        .is_some()
    );
    for (time, left) in [(0, 6), (80, 14), (160, 20)] {
        assert!(seen.contains(&(time, Some(left))), "{time}: {seen:?}");
    }
}

#[test]
fn svg_paced_segments_use_value_distance_and_ignore_explicit_key_times() {
    let source = br#"<svg width='30' height='8'>
        <rect width='2' height='4' fill='lime'>
          <animate attributeName='x' values='0;4;24' dur='240ms' fill='freeze'
                   calcMode='paced' keyTimes='0;0.9;1'/>
        </rect>
        <rect y='4' width='2' height='4' fill='blue'>
          <animateTransform attributeName='transform' type='translate' values='0 0;4 0;24 0'
                            dur='240ms' fill='freeze' calcMode='paced'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut checked = 0;
    assert!(render_animation(source, None, &|| true, |size, duration, _, bytes| {
        if let Some(x) = match time { 40 => Some(4), 120 => Some(12), 240 => Some(24), _ => None } {
            assert_eq!(pixel(size, bytes, x, 1), [0, 255, 0, 255]);
            assert_eq!(pixel(size, bytes, x, 5), [255, 0, 0, 255]);
            checked += 1;
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(checked, 3);
}

#[test]
fn svg_gradient_stop_color_and_alpha_animate_together() {
    let source = br##"<svg width='8' height='6'><defs><linearGradient id='fade'>
        <stop offset='0' stop-color='red'><animate attributeName='stop-opacity' from='1' to='0' dur='80ms' fill='freeze'/>
        <animate attributeName='stop-color' from='red' to='blue' dur='80ms' fill='freeze'/></stop>
        <stop offset='1' stop-color='red'><animate attributeName='stop-opacity' from='1' to='0' dur='80ms' fill='freeze'/>
        <animate attributeName='stop-color' from='red' to='blue' dur='80ms' fill='freeze'/></stop>
        </linearGradient></defs><rect width='8' height='6' fill='url(#fade)'/></svg>"##;
    let mut time = 0;
    let mut verified = 0;
    assert!(render_animation(source, None, &|| true, |size, duration, _, bytes| {
        let center = pixel(size, bytes, 4, 3);
        match time {
            0 => { assert_eq!(center, [0, 0, 255, 255]); verified += 1; }
            40 => { assert!((63..=65).contains(&center[0]) && (63..=65).contains(&center[2]) && (127..=129).contains(&center[3])); verified += 1; }
            80 => { assert_eq!(center, [0, 0, 0, 0]); verified += 1; }
            _ => {}
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(verified, 3);
}

#[test]
fn svg_filter_offsets_and_blur_pairs_follow_animation() {
    let source = br##"<svg width='28' height='16'>
      <defs>
        <filter id='move' x='0' y='0' width='28' height='16' filterUnits='userSpaceOnUse'>
          <feOffset dx='0' dy='0'>
            <animate attributeName='dx' from='0' to='16' dur='80ms' fill='freeze'/>
          </feOffset>
        </filter>
        <filter id='blur' x='0' y='0' width='28' height='16' filterUnits='userSpaceOnUse'>
          <feGaussianBlur stdDeviation='0'>
            <animate attributeName='stdDeviation' values='0;2 1' dur='80ms' fill='freeze'/>
          </feGaussianBlur>
        </filter>
      </defs>
      <rect x='2' y='1' width='2' height='3' fill='red' filter='url(#move)'/>
      <rect x='7' y='10' width='3' height='3' fill='blue' filter='url(#blur)'/>
    </svg>"##;
    let mut time = 0;
    let mut checked = 0;
    assert!(render_animation(source, None, &|| true, |size, duration, _, pixels| {
        match time {
            0 => {
                assert_eq!(pixel(size, pixels, 2, 2), [0, 0, 255, 255]);
                assert_eq!(pixel(size, pixels, 6, 11), [0, 0, 0, 0]);
                checked += 1;
            }
            40 => {
                assert_eq!(pixel(size, pixels, 10, 2), [0, 0, 255, 255]);
                assert_eq!(pixel(size, pixels, 2, 2), [0, 0, 0, 0]);
                checked += 1;
            }
            80 => {
                assert_eq!(pixel(size, pixels, 18, 2), [0, 0, 255, 255]);
                assert!(pixel(size, pixels, 6, 11)[3] > 4);
                checked += 1;
            }
            _ => {}
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(checked, 3);
}

#[test]
fn css_filter_functions_interpolate_from_their_identity_values() {
    let source = br#"<svg width='10' height='10'>
      <style>
        @keyframes fade { from { filter: none; } to { filter: opacity(20%) brightness(0.5); } }
        rect { animation: fade 80ms linear both; }
      </style>
      <rect width='10' height='10' fill='red'/>
    </svg>"#;
    let mut time = 0;
    let mut checked = 0;
    assert!(render_animation(source, None, &|| true, |size, duration, _, pixels| {
        let [blue, green, red, alpha] = pixel(size, pixels, 5, 5);
        match time {
            0 => { assert_eq!((blue, green, red, alpha), (0, 0, 255, 255)); checked += 1; }
            40 => { assert!((150..=156).contains(&alpha) && red < 153 && red > 100); checked += 1; }
            80 => { assert!((49..=53).contains(&alpha) && red < 51 && red > 18); checked += 1; }
            _ => {}
        }
        time += duration;
        true
    }).is_some());
    assert_eq!(checked, 3);
}

#[test]
fn svg_motion_accepts_coordinates_and_timed_path_positions() {
    let source = br#"<svg width='30' height='10'>
        <rect width='2' height='4' fill='lime'>
          <animateMotion values='2 0;6 0;18 0' dur='160ms' fill='freeze'/>
        </rect>
        <rect y='5' width='2' height='4' fill='blue'>
          <animateMotion path='M 2 0 H 26' dur='160ms' calcMode='linear'
                         keyTimes='0;0.5;1' keyPoints='0;0.25;1' fill='freeze'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut seen = false;
    assert!(render_animation(source, None, &|| true, |size, duration, _, bytes| {
        if time == 80 {
            assert_eq!(pixel(size, bytes, 10, 1), [0, 255, 0, 255]);
            assert_eq!(pixel(size, bytes, 8, 6), [255, 0, 0, 255]);
            assert_eq!(pixel(size, bytes, 14, 6), [0, 0, 0, 0]);
            seen = true;
        }
        time += duration;
        true
    }).is_some());
    assert!(seen);
}

#[test]
fn svg_unbounded_accumulation_samples_a_prefix_instead_of_repeating_it() {
    let source = br#"<svg width='12' height='4'>
        <rect width='1' height='4' fill='blue'>
          <animate attributeName='x' values='0;2' dur='80ms' repeatCount='indefinite' accumulate='sum'/>
        </rect></svg>"#;
    let mut time = 0;
    let mut sampled_second_cycle = false;
    assert!(
        render_animation(source, None, &|| true, |size, duration, loop_at, pixels| {
            assert_eq!(loop_at, None);
            if time == 160 {
                assert_eq!(pixel(size, pixels, 4, 1), [255, 0, 0, 255]);
                sampled_second_cycle = true;
            }
            time += duration;
            true
        })
        .is_some()
    );
    assert!(sampled_second_cycle && time <= 8040);
}

#[test]
fn svg_morphs_path_commands_and_polygon_points() {
    let svg = br#"<svg width='22' height='12'>
        <path fill='red' d='M2 1h3v4h-3z'>
          <animate attributeName='d' to='M14 1h3v4h-3z' dur='80ms' fill='freeze'/>
        </path>
        <polygon fill='blue' points='2,7 5,7 5,11 2,11'>
          <animate attributeName='points' to='14,7 17,7 17,11 14,11' dur='80ms' fill='freeze'/>
        </polygon>
      </svg>"#;
    let mut time = 0;
    let mut verified = 0;
    assert!(
        render_animation(svg, None, &|| true, |size, duration, _, pixels| {
            if let Some(x) = match time {
                0 => Some(3),
                40 => Some(9),
                80 => Some(15),
                _ => None,
            } {
                assert_eq!(pixel(size, pixels, x, 2), [0, 0, 255, 255]);
                assert_eq!(pixel(size, pixels, x, 8), [255, 0, 0, 255]);
                verified += 1;
            }
            time += duration;
            true
        })
        .is_some()
    );
    assert_eq!(verified, 3);
}

#[test]
fn svg_uses_repeat_events_at_the_actual_repeat_boundary() {
    let svg = br#"<svg width='8' height='4'>
        <rect width='4' height='4' fill='red'>
          <set id='clock' attributeName='opacity' to='1' begin='20ms' dur='100ms' repeatCount='3'/>
          <set attributeName='fill' to='lime' begin='clock.repeat(2) + 10ms' dur='50ms'/>
        </rect>
        <rect x='4' width='4' height='4' fill='red'>
          <set attributeName='fill' to='blue' begin='clock.repeat(3)' dur='30ms' fill='freeze'/>
        </rect>
      </svg>"#;
    let mut time = 0;
    let mut verified = 0;
    assert!(
        render_animation(svg, None, &|| true, |size, duration, _, pixels| {
            let left = match time {
                200 | 280 => Some([0, 0, 255, 255]),
                230 => Some([0, 255, 0, 255]),
                _ => None,
            };
            if let Some(left) = left {
                assert_eq!(pixel(size, pixels, 2, 2), left);
                verified += 1;
            }
            assert_eq!(pixel(size, pixels, 6, 2), [0, 0, 255, 255]);
            time += duration;
            true
        })
        .is_some()
    );
    assert_eq!(verified, 3);
}

#[test]
fn css_overlapping_animations_preserve_list_order_despite_different_delays() {
    let source = br#"<svg width='8' height='6'><style>
        @keyframes secondStart { from, to { fill: lime; } }
        @keyframes firstStart { from, to { fill: blue; } }
        rect { animation: secondStart 160ms 40ms, firstStart 120ms; }
      </style><rect width='8' height='6'/></svg>"#;
    let mut time = 0;
    let mut seen = Vec::new();
    assert!(
        render_animation(source, None, &|| true, |canvas, duration, _, pixels| {
            seen.push((time, pixel(canvas, pixels, 2, 3)));
            time += duration;
            true
        })
        .is_some()
    );
    assert!(seen.contains(&(80, [255, 0, 0, 255])));
    assert!(seen.contains(&(120, [0, 255, 0, 255])));
}

#[test]
fn indefinite_repeat_duration_loops_and_respects_explicit_limits() {
    for (limit, expected_loop, after_one_cycle) in [
        ("", Some(0), None),
        ("end='160ms'", None, Some([0, 255, 0, 255])),
        ("repeatCount='1'", None, Some([0, 0, 255, 255])),
    ] {
        let source = format!(
            "<svg width='8' height='6'><rect width='8' height='6' fill='red'>\
             <animate attributeName='fill' dur='80ms' repeatDur='indefinite' {limit} \
             calcMode='discrete' values='lime;blue'/></rect></svg>"
        );
        let mut time = 0;
        let mut seen = Vec::new();
        assert!(
            render_animation(
                source.as_bytes(),
                None,
                &|| true,
                |canvas, length, loop_at, pixels| {
                    assert_eq!(loop_at, expected_loop, "{limit}");
                    seen.push((time, pixel(canvas, pixels, 2, 3)));
                    time += length;
                    true
                }
            )
            .is_some()
        );
        assert_eq!(seen[0], (0, [0, 255, 0, 255]));
        assert_eq!(seen[1], (40, [255, 0, 0, 255]));
        if let Some(color) = after_one_cycle {
            assert!(seen.contains(&(80, color)), "{limit}: {seen:?}");
            assert_eq!(seen.last().unwrap().1, [0, 0, 255, 255]);
        } else {
            assert_eq!(time, 80);
        }
    }
}

#[test]
fn svg_timing_cycles_leave_the_base_drawing_intact() {
    let source = br#"<svg width='6' height='4'><rect width='6' height='4' fill='red'>
        <set id='first' attributeName='fill' to='lime' begin='second.begin'/>
        <set id='second' attributeName='fill' to='blue' begin='first.begin'/>
      </rect></svg>"#;
    assert!(
        render_animation(source, None, &|| true, |_, _, _, _| panic!(
            "cycle produced a frame"
        ))
        .is_none()
    );
    let drawing = parse(source, None, &|| true).unwrap();
    let mut pixels = vec![0; 6 * 4 * 4];
    assert!(render_pixels(&drawing, &mut pixels));
    assert_eq!(pixel(&drawing.canvas, &pixels, 2, 2), [0, 0, 255, 255]);
}

#[test]
fn embedded_gif_poster_uses_the_logical_canvas_and_frame_offset() {
    let gif = [
        b'G', b'I', b'F', b'8', b'9', b'a', 3, 0, 2, 0, 0x80, 0, 0, 255, 0, 0, 0, 0, 0, 0x21, 0xf9,
        4, 1, 10, 0, 1, 0, 0x2c, 1, 0, 1, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 0x01, 0, 0x3b,
    ];
    let encoded = gif
        .iter()
        .map(|byte| format!("%{byte:02X}"))
        .collect::<String>();
    let svg = format!(
        "<svg width='3' height='2'><image width='3' height='2' href='data:image/gif,{encoded}'/></svg>"
    );
    let drawing = parse(svg.as_bytes(), None, &|| true).unwrap();
    let mut pixels = vec![0; 3 * 2 * 4];
    assert!(render_pixels(&drawing, &mut pixels));
    assert_eq!(pixel(&drawing.canvas, &pixels, 1, 1), [0, 0, 255, 255]);
    assert_eq!(pixel(&drawing.canvas, &pixels, 0, 0), [0, 0, 0, 0]);
}

#[test]
fn css_keyframes_preserve_external_resource_restrictions() {
    for css in [
        "@keyframes a { to { fill: url(https://example.invalid/a); } }",
        "@keyframes a { to { opacity: 1; } } @import 'https://example.invalid/a.css';",
        "@keyframes a { to { fill: ur/**/l(file:///temporary/a.svg); } }",
        "@keyframes a { to { filter: url(../../a.svg#filter); } }",
    ] {
        let svg = format!(
            "<svg width='8' height='8'><style>{css}</style><rect width='8' height='8' style='animation: a 1s'/></svg>"
        );
        assert!(parse(svg.as_bytes(), None, &|| true).is_none(), "{css}");
    }
}

const RED_BLUE_GIF: &str = concat!(
    "R0lGODlhAwACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAAwACAAAIBgABCBwYEAAh",
    "+QQBDgABACwAAAAAAwACAIEAAP8AAAAAAAAAAAAIBgABCBwYEAA7"
);
const RED_BLUE_WEBP: &str = concat!(
    "UklGRoQAAABXRUJQVlA4WAoAAAACAAAAAgAAAQAAQU5JTQYAAAAAAAAAAABBTk1GKAAAAAAAAAAAAAIAAAEAAGQAAAJWUDhMDwAAAC8CQAAABxD9",
    "j/4HIqL/AQBBTk1GKAAAAAAAAAAAAAIAAAEAAIwAAABWUDhMDwAAAC8CQAAABxDR//4HIqL/AQA="
);
const RED_BLUE_PNG: &str = concat!(
    "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAACGFjVEwAAAACAAAAAPONk3AAAAAaZmNUTAAAAAAAAAADAAAAAgAAAAAAAAAAAAEACgAA",
    "P7ZcWAAAABRJREFUeJxj/M/A8J8BCphgDBANAC8fAgK0KqlqAAAAGmZjVEwAAAABAAAAAwAAAAIAAAAAAAAAAAAHADIAAAH99wQAAAAYZmRBVAAAAAJ4nGNkYPj/nwEKmGAMEA0ALSECAjYzbHUAAAAASUVORK5CYII="
);

#[test]
fn embedded_raster_formats_keep_their_frame_delays() {
    for (format, payload) in [
        ("gif", RED_BLUE_GIF),
        ("webp", RED_BLUE_WEBP),
        ("png", RED_BLUE_PNG),
    ] {
        let svg = format!(
            "<svg width='12' height='8'><image width='12' height='8' href='data:image/{format};base64,{payload}'/></svg>"
        );
        let mut frames = Vec::new();
        assert!(
            render_animation(
                svg.as_bytes(),
                None,
                &|| true,
                |canvas, duration, loops, pixels| {
                    assert_eq!(loops, Some(0));
                    frames.push((duration, pixel(canvas, pixels, 6, 4)));
                    true
                }
            )
            .is_some(),
            "{format}"
        );
        assert_eq!(
            frames,
            [(100, [0, 0, 255, 255]), (140, [255, 0, 0, 255])],
            "{format}"
        );
    }
}

#[test]
fn embedded_apng_blends_alpha_and_restores_the_previous_frame() {
    // An opaque red background, a half-transparent blue mark disposed to the
    // previous frame, then an opaque green mark elsewhere on the restored red.
    let data = concat!(
        "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAACGFjVEwAAAADAAAAAbnqilYAAAAaZmNUTAAAAAAAAAADAAAAAgAAAAAAAAAAAAMAMgAAbw67EAAAABRJREFUeJxj/M/A8J8BCphgDBANAC8fAgK0KqlqAAAAGmZjVEwAAAABAAAAAwAAAAIAAAAAAAAAAAACABkCAbg0g2EAAAAVZmRBVAAAAAJ4nGNgAIP/DRAaCQAAHAcBgBswrQk",
        "AAAAaZmNUTAAAAAMAAAADAAAAAgAAAAAAAAAAAAMAGQABWvQbugAAABNmZEFUAAAABHicY2DACv4z/AcABBYB/8GQi2MAAAAASUVORK5CYII=",
    );
    let svg = format!(
        "<svg width='3' height='2'><image width='3' height='2' href='data:image/png;base64,{data}'/></svg>"
    );
    let mut samples = Vec::new();
    let mut clock = 0;
    assert!(
        render_animation(
            svg.as_bytes(),
            None,
            &|| true,
            |canvas, duration, restart, bytes| {
                assert!(restart.is_none());
                samples.push((
                    clock,
                    pixel(canvas, bytes, 1, 0),
                    pixel(canvas, bytes, 2, 1),
                ));
                clock += duration;
                true
            }
        )
        .is_some()
    );
    assert_eq!(samples[0], (0, [0, 0, 255, 255], [0, 0, 255, 255]));
    let (time, blue, red) = samples[1];
    assert_eq!((time, red), (60, [0, 0, 255, 255]));
    assert_eq!(blue[3], 255);
    assert!((126..=129).contains(&blue[0]) && (126..=129).contains(&blue[2]));
    assert_eq!(samples[2], (140, [0, 0, 255, 255], [0, 255, 0, 255]));
    assert_eq!(samples[3], (260, [0, 0, 255, 255], [0, 255, 0, 255]));
}

#[test]
fn standalone_apng_uses_animation_frames_and_preserves_finite_plays_when_scaled() {
    let mut bytes = Vec::new();
    let mut encoder = png::Encoder::new(&mut bytes, 1600, 4);
    encoder.set_color(png::ColorType::Rgb);
    encoder.set_animated(2, 4).unwrap();
    encoder.set_sep_def_img(true).unwrap();
    encoder.set_frame_delay(5, 100).unwrap();
    let mut writer = encoder.write_header().unwrap();
    for color in [[0, 255, 0], [255, 0, 0], [0, 0, 255]] {
        writer.write_image_data(&color.repeat(1600 * 4)).unwrap();
    }
    writer.finish().unwrap();

    let mut colors = Vec::new();
    assert!(
        render_png_animation(&bytes, &|| true, |size, delay, plays, pixels| {
            assert_eq!((size.source_width, size.source_height), (1600, 4));
            assert_eq!((size.width, size.height, delay, plays), (1280, 3, 50, 4));
            colors.push(pixel(size, pixels, 640, 1));
            true
        })
        .is_some()
    );
    assert_eq!(colors, [[0, 0, 255, 255], [255, 0, 0, 255]]);
    assert!(
        render_png_animation(&bytes, &|| false, |_, _, _, _| panic!(
            "frame after cancellation"
        ))
        .is_none()
    );
    bytes.truncate(bytes.len() - 25);
    assert!(render_png_animation(&bytes, &|| true, |_, _, _, _| true).is_none());
}

#[test]
fn standalone_apng_rejects_more_than_300_frames_before_emitting_pixels() {
    let mut bytes = Vec::new();
    let mut encoder = png::Encoder::new(&mut bytes, 1, 1);
    encoder.set_color(png::ColorType::Grayscale);
    encoder.set_animated(301, 0).unwrap();
    let mut writer = encoder.write_header().unwrap();
    for _ in 0..301 {
        writer.write_image_data(&[0]).unwrap();
    }
    writer.finish().unwrap();
    assert!(
        render_png_animation(&bytes, &|| true, |_, _, _, _| panic!(
            "frame outside budget"
        ))
        .is_none()
    );
}
