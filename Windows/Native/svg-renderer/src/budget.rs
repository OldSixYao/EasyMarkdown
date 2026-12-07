use resvg::{tiny_skia::Transform, usvg};

const MAX_RASTER_WORK: u64 = 32_000_000;
const MAX_LAYER_PIXELS: u64 = crate::raster::MAX_IMAGE_PIXELS;
const MAX_RENDER_NODES: usize = 65_536;
const MAX_FILTER_PRIMITIVES: usize = 16;
const MAX_DEPTH: usize = 64;
const MAX_RASTER_REFERENCES_BYTES: usize = 8 * 1024 * 1024;
const MAX_RASTER_DRAWS: usize = 128;

pub(crate) struct RenderWork {
    pub(crate) pixels: u64,
    pub(crate) nodes: usize,
}

pub(crate) fn render_work(
    tree: &usvg::Tree,
    transform: Transform,
    width: u32,
    height: u32,
) -> Option<RenderWork> {
    let pixels = u64::from(width) * u64::from(height);
    let mut budget = Budget {
        pixels: MAX_RASTER_WORK,
        nodes: MAX_RENDER_NODES,
        raster_bytes: MAX_RASTER_REFERENCES_BYTES,
        raster_draws: MAX_RASTER_DRAWS,
    };
    (budget.charge(pixels) && budget.children(tree.root(), transform, MAX_DEPTH)).then_some(
        RenderWork {
            pixels: MAX_RASTER_WORK - budget.pixels,
            nodes: MAX_RENDER_NODES - budget.nodes,
        },
    )
}

struct Budget {
    pixels: u64,
    nodes: usize,
    raster_bytes: usize,
    raster_draws: usize,
}

impl Budget {
    fn charge(&mut self, pixels: u64) -> bool {
        let Some(remaining) = self.pixels.checked_sub(pixels) else {
            return false;
        };
        self.pixels = remaining;
        true
    }

    fn children(&mut self, group: &usvg::Group, transform: Transform, depth: usize) -> bool {
        if depth == 0 || !transform.is_finite() {
            return false;
        }
        group.children().iter().all(|node| {
            let Some(remaining) = self.nodes.checked_sub(1) else {
                return false;
            };
            self.nodes = remaining;
            match node {
                usvg::Node::Group(child) => self.group(child, transform, depth - 1),
                usvg::Node::Path(path) => self.path(path, transform, depth - 1),
                usvg::Node::Text(text) => self.group(text.flattened(), transform, depth - 1),
                usvg::Node::Image(image) => self.image(image, transform),
            }
        })
    }

    fn image(&mut self, image: &usvg::Image, transform: Transform) -> bool {
        let Some(draws) = self.raster_draws.checked_sub(1) else {
            return false;
        };
        self.raster_draws = draws;
        let data = match image.kind() {
            usvg::ImageKind::PNG(data)
            | usvg::ImageKind::JPEG(data)
            | usvg::ImageKind::GIF(data)
            | usvg::ImageKind::WEBP(data) => data,
            usvg::ImageKind::SVG(_) => return false,
        };
        let Some(bytes) = self.raster_bytes.checked_sub(data.len()) else {
            return false;
        };
        self.raster_bytes = bytes;
        let source = image.size();
        let Some(decoded) = area(source.width(), source.height()) else {
            return false;
        };
        let Some(bounds) = image.bounding_box().transform(transform) else {
            return false;
        };
        area(bounds.width(), bounds.height()).is_some_and(|painted| self.charge(decoded + painted))
    }

    fn group(&mut self, group: &usvg::Group, transform: Transform, depth: usize) -> bool {
        let transform = transform.pre_concat(group.transform());
        if !group.should_isolate() {
            return self.children(group, transform, depth);
        }
        let Some(bounds) = group.layer_bounding_box() else {
            return true;
        };
        let pixels = if group.filters().is_empty() {
            let Some(device) = bounds.transform(transform) else {
                return false;
            };
            area(device.width() + 4.0, device.height() + 4.0)
        } else {
            let (x, y) = transform.get_scale();
            area(bounds.width() * x + 1.0, bounds.height() * y + 1.0)
        };
        let Some(pixels) = pixels else { return false };
        if !self.charge(pixels) || !self.children(group, transform, depth) {
            return false;
        }
        if !self.filters(group, transform, pixels, depth) {
            return false;
        }
        if let Some(mask) = group.mask() {
            if !self.mask(mask, transform, pixels, depth) {
                return false;
            }
        }
        if let Some(clip) = group.clip_path() {
            if !self.clip(clip, transform, pixels, depth) {
                return false;
            }
        }
        true
    }

    fn filters(
        &mut self,
        group: &usvg::Group,
        transform: Transform,
        pixels: u64,
        depth: usize,
    ) -> bool {
        let (scale_x, scale_y) = transform.get_scale();
        let mut count = 0;
        for filter in group.filters() {
            for primitive in filter.primitives() {
                use usvg::filter::Kind;
                count += 1;
                let kernel = match primitive.kind() {
                    Kind::GaussianBlur(blur)
                        if blur.std_dev_x().get() * scale_x > 512.0
                            || blur.std_dev_y().get() * scale_y > 512.0 =>
                    {
                        return false;
                    }
                    Kind::DropShadow(shadow)
                        if shadow.std_dev_x().get() * scale_x > 512.0
                            || shadow.std_dev_y().get() * scale_y > 512.0 =>
                    {
                        return false;
                    }
                    Kind::Morphology(morphology) => {
                        let x = morphology.radius_x().get() * scale_x;
                        let y = morphology.radius_y().get() * scale_y;
                        if !x.is_finite() || !y.is_finite() || x > 32.0 || y > 32.0 {
                            return false;
                        }
                        (1 + 2 * x.ceil() as u64) * (1 + 2 * y.ceil() as u64)
                    }
                    Kind::ConvolveMatrix(convolve) => {
                        u64::from(convolve.matrix().columns()) * u64::from(convolve.matrix().rows())
                    }
                    Kind::Image(image) if !self.children(image.root(), transform, depth) => {
                        return false;
                    }
                    Kind::Turbulence(_) => 12,
                    _ => 2,
                };
                if count > MAX_FILTER_PRIMITIVES || !self.charge(pixels * kernel.max(2)) {
                    return false;
                }
            }
        }
        true
    }

    fn path(&mut self, path: &usvg::Path, transform: Transform, depth: usize) -> bool {
        let points = path.data().points().len() as u64;
        if !self.charge(points * 8) {
            return false;
        }
        let paints = [
            path.fill().map(usvg::Fill::paint),
            path.stroke().map(usvg::Stroke::paint),
        ];
        paints.into_iter().flatten().all(|paint| {
            let usvg::Paint::Pattern(pattern) = paint else {
                return true;
            };
            let dimensions = pattern.rect();
            let effective = transform.pre_concat(pattern.transform());
            let (x, y) = effective.get_scale();
            let Some(pixels) = area(dimensions.width() * x, dimensions.height() * y) else {
                return false;
            };
            self.charge(pixels) && self.children(pattern.root(), Transform::from_scale(x, y), depth)
        })
    }

    fn mask(&mut self, mask: &usvg::Mask, transform: Transform, pixels: u64, depth: usize) -> bool {
        depth > 0
            && self.charge(pixels * 2)
            && self.children(mask.root(), transform, depth)
            && mask
                .mask()
                .is_none_or(|nested| self.mask(nested, transform, pixels, depth - 1))
    }

    fn clip(
        &mut self,
        clip: &usvg::ClipPath,
        transform: Transform,
        pixels: u64,
        depth: usize,
    ) -> bool {
        depth > 0
            && self.charge(pixels)
            && self.children(clip.root(), transform.pre_concat(clip.transform()), depth)
            && clip
                .clip_path()
                .is_none_or(|nested| self.clip(nested, transform, pixels, depth - 1))
    }
}

fn area(width: f32, height: f32) -> Option<u64> {
    if !width.is_finite() || !height.is_finite() || width < 0.0 || height < 0.0 {
        return None;
    }
    let area = f64::from(width.ceil().max(1.0)) * f64::from(height.ceil().max(1.0));
    (area <= MAX_LAYER_PIXELS as f64).then_some(area as u64)
}
