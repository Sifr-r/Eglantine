// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::HashMap;
use std::sync::Arc;

use gpui::{
    App, Canvas, Corners, Global, Image, ImageAssetLoader, ImageFormat, ImageId, ImageSource,
    Pixels, RenderImage, Size, Window, canvas, px,
};

const MAX_CROPPED_IMAGES: usize = 128;

#[derive(Clone, Copy, Debug, Eq, PartialEq, Hash)]
pub(super) struct CropRect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

pub(super) fn inner_radius(outer_radius: f32, inset: f32) -> f32 {
    if !outer_radius.is_finite() || !inset.is_finite() {
        return 0.0;
    }
    (outer_radius - inset).max(0.0)
}

pub(super) fn compute_cover_crop(src_w: u32, src_h: u32, dst_w: f32, dst_h: f32) -> Option<CropRect> {
    if src_w == 0 || src_h == 0 || !dst_w.is_finite() || !dst_h.is_finite() || dst_w <= 0.0 || dst_h <= 0.0 {
        return None;
    }
    let target_aspect = ((dst_w / dst_h) * 100.0).round().max(1.0) / 100.0;
    let src_aspect = src_w as f32 / src_h as f32;
    if (src_aspect - target_aspect).abs() / target_aspect < 0.005 {
        return Some(CropRect {
            x: 0,
            y: 0,
            width: src_w,
            height: src_h,
        });
    }
    if src_aspect > target_aspect {
        let width = ((src_h as f32 * target_aspect).round() as u32).clamp(1, src_w);
        let x = (src_w - width) / 2;
        Some(CropRect {
            x,
            y: 0,
            width,
            height: src_h,
        })
    } else {
        let height = ((src_w as f32 / target_aspect).round() as u32).clamp(1, src_h);
        let y = (src_h - height) / 2;
        Some(CropRect {
            x: 0,
            y,
            width: src_w,
            height,
        })
    }
}

pub(super) fn crop_bgra_bytes(
    src: &[u8],
    src_w: u32,
    src_h: u32,
    crop: CropRect,
) -> Option<Vec<u8>> {
    if crop.width == 0 || crop.height == 0 {
        return None;
    }
    if crop.x.checked_add(crop.width)? > src_w || crop.y.checked_add(crop.height)? > src_h {
        return None;
    }
    let required = (src_w as usize).checked_mul(src_h as usize)?.checked_mul(4)?;
    if src.len() < required {
        return None;
    }

    let src_stride = (src_w as usize) * 4;
    let dst_stride = (crop.width as usize) * 4;
    let mut out = Vec::with_capacity(dst_stride.checked_mul(crop.height as usize)?);
    let x_offset = (crop.x as usize) * 4;
    for row in crop.y..(crop.y + crop.height) {
        let start = (row as usize) * src_stride + x_offset;
        let end = start + dst_stride;
        out.extend_from_slice(&src[start..end]);
    }
    Some(out)
}

struct CachedEntry {
    image: Arc<RenderImage>,
    last_used: u64,
}

#[derive(Default)]
struct CroppedCoverCache {
    entries: HashMap<(ImageId, CropRect), CachedEntry>,
    tick: u64,
}

impl Global for CroppedCoverCache {}

fn cropped_cover_image(
    image: Arc<RenderImage>,
    dst_size: Size<Pixels>,
    window: &mut Window,
    cx: &mut App,
) -> Option<Arc<RenderImage>> {
    if image.frame_count() == 0 {
        return None;
    }
    let size = image.size(0);
    let src_w = i32::from(size.width);
    let src_h = i32::from(size.height);
    if src_w <= 0 || src_h <= 0 {
        return None;
    }
    let src_w = src_w as u32;
    let src_h = src_h as u32;
    let crop = compute_cover_crop(src_w, src_h, f32::from(dst_size.width), f32::from(dst_size.height))?;
    if crop.x == 0 && crop.y == 0 && crop.width == src_w && crop.height == src_h {
        return Some(image);
    }

    let key = (image.id, crop);
    {
        let cache = cx.default_global::<CroppedCoverCache>();
        cache.tick = cache.tick.wrapping_add(1);
        let tick = cache.tick;
        if let Some(entry) = cache.entries.get_mut(&key) {
            entry.last_used = tick;
            return Some(entry.image.clone());
        }
    }

    let src_bytes = image.as_bytes(0)?;
    let cropped_bytes = crop_bgra_bytes(src_bytes, src_w, src_h, crop)?;
    let rgba = image::RgbaImage::from_raw(crop.width, crop.height, cropped_bytes)?;
    let frame = image::Frame::new(rgba);
    let cropped = Arc::new(RenderImage::new(vec![frame]));

    let evicted = {
        let cache = cx.default_global::<CroppedCoverCache>();
        cache.tick = cache.tick.wrapping_add(1);
        let tick = cache.tick;
        cache.entries.insert(
            key,
            CachedEntry {
                image: cropped.clone(),
                last_used: tick,
            },
        );
        if cache.entries.len() > MAX_CROPPED_IMAGES {
            cache
                .entries
                .iter()
                .min_by_key(|(_, entry)| entry.last_used)
                .map(|(k, _)| *k)
                .and_then(|oldest_key| cache.entries.remove(&oldest_key))
                .map(|entry| entry.image)
        } else {
            None
        }
    };
    if let Some(evicted) = evicted {
        cx.drop_image(evicted, Some(window));
    }

    Some(cropped)
}

#[derive(Default)]
struct DecodedImageCache {
    entries: HashMap<u64, Arc<RenderImage>>,
}

impl Global for DecodedImageCache {}

fn decode_gpui_image(image: &Image, cx: &mut App) -> Option<Arc<RenderImage>> {
    let id = image.id();
    if let Some(cached) = cx.default_global::<DecodedImageCache>().entries.get(&id) {
        return Some(cached.clone());
    }
    let format = match image.format {
        ImageFormat::Png => image::ImageFormat::Png,
        ImageFormat::Jpeg => image::ImageFormat::Jpeg,
        ImageFormat::Webp => image::ImageFormat::WebP,
        ImageFormat::Gif => image::ImageFormat::Gif,
        ImageFormat::Bmp => image::ImageFormat::Bmp,
        ImageFormat::Tiff => image::ImageFormat::Tiff,
        _ => return None,
    };
    let mut rgba = image::load_from_memory_with_format(&image.bytes, format)
        .ok()?
        .into_rgba8();
    for pixel in rgba.as_chunks_mut::<4>().0 {
        pixel.swap(0, 2);
    }
    let frame = image::Frame::new(rgba);
    let render_image = Arc::new(RenderImage::new(vec![frame]));
    cx.default_global::<DecodedImageCache>()
        .entries
        .insert(id, render_image.clone());
    Some(render_image)
}

fn resolve_image_source(
    source: &ImageSource,
    window: &mut Window,
    cx: &mut App,
) -> Option<Arc<RenderImage>> {
    match source {
        ImageSource::Resource(resource) => {
            window.use_asset::<ImageAssetLoader>(resource, cx).and_then(Result::ok)
        }
        ImageSource::Render(render_image) => Some(render_image.clone()),
        ImageSource::Image(image) => decode_gpui_image(image, cx),
        ImageSource::Custom(custom) => custom(window, cx).and_then(Result::ok),
    }
}

pub(super) fn rounded_cover_img(
    source: impl Into<ImageSource>,
    radius: Pixels,
) -> Canvas<Option<Arc<RenderImage>>> {
    let source = source.into();
    canvas(
        move |_bounds, window, cx| resolve_image_source(&source, window, cx),
        move |bounds, image, window, cx| {
            let Some(image) = image else {
                return;
            };
            let w = f32::from(bounds.size.width);
            let h = f32::from(bounds.size.height);
            if !w.is_finite() || !h.is_finite() || w <= 0.0 || h <= 0.0 {
                return;
            }
            let Some(painted) = cropped_cover_image(image, bounds.size, window, cx) else {
                return;
            };
            let max_r = (w.min(h) * 0.5).max(0.0);
            let r = f32::from(radius);
            let clamped_r = if r.is_finite() { r.clamp(0.0, max_r) } else { 0.0 };
            let corner_radii = Corners::all(px(clamped_r));
            let _ = window.paint_image(bounds, corner_radii, painted, 0, false);
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn matching_aspect_ratio_returns_full_crop() {
        assert_eq!(
            compute_cover_crop(256, 256, 180.0, 180.0),
            Some(CropRect {
                x: 0,
                y: 0,
                width: 256,
                height: 256,
            })
        );
    }

    #[test]
    fn wide_and_portrait_images_in_square_bounds_center_crop() {
        assert_eq!(
            compute_cover_crop(1600, 900, 200.0, 200.0),
            Some(CropRect {
                x: 350,
                y: 0,
                width: 900,
                height: 900,
            })
        );
        assert_eq!(
            compute_cover_crop(600, 900, 200.0, 200.0),
            Some(CropRect {
                x: 0,
                y: 150,
                width: 600,
                height: 600,
            })
        );
    }

    #[test]
    fn square_icon_in_wide_thumbnail_and_preview_crops_vertically_centered() {
        let thumb_crop = compute_cover_crop(256, 256, 76.0, 41.0).unwrap();
        assert_eq!(thumb_crop.x, 0);
        assert_eq!(thumb_crop.width, 256);
        assert!(thumb_crop.height < 256);
        assert_eq!(thumb_crop.y, (256 - thumb_crop.height) / 2);

        let preview_crop = compute_cover_crop(256, 256, 300.0, 200.0).unwrap();
        assert_eq!(preview_crop.x, 0);
        assert_eq!(preview_crop.width, 256);
        assert_eq!(preview_crop.height, 171);
        assert_eq!(preview_crop.y, 42);
    }

    #[test]
    fn invalid_dimensions_return_none() {
        assert_eq!(compute_cover_crop(0, 100, 100.0, 100.0), None);
        assert_eq!(compute_cover_crop(100, 0, 100.0, 100.0), None);
        assert_eq!(compute_cover_crop(100, 100, 0.0, 100.0), None);
        assert_eq!(compute_cover_crop(100, 100, 100.0, -5.0), None);
        assert_eq!(compute_cover_crop(100, 100, f32::NAN, 100.0), None);
        assert_eq!(compute_cover_crop(100, 100, 100.0, f32::INFINITY), None);
    }

    #[test]
    fn crop_bgra_bytes_preserves_pixels_and_rejects_invalid_inputs() {
        // 4x3 BGRA image where each pixel encodes [x, y, 0xaa, 0xff]
        let mut src = Vec::with_capacity(4 * 3 * 4);
        for y in 0..3u8 {
            for x in 0..4u8 {
                src.extend_from_slice(&[x, y, 0xaa, 0xff]);
            }
        }
        let cropped = crop_bgra_bytes(
            &src,
            4,
            3,
            CropRect {
                x: 1,
                y: 1,
                width: 2,
                height: 2,
            },
        )
        .unwrap();
        assert_eq!(
            cropped,
            vec![
                1, 1, 0xaa, 0xff, 2, 1, 0xaa, 0xff, // row 1
                1, 2, 0xaa, 0xff, 2, 2, 0xaa, 0xff, // row 2
            ]
        );

        assert_eq!(
            crop_bgra_bytes(
                &src,
                4,
                3,
                CropRect {
                    x: 3,
                    y: 0,
                    width: 2,
                    height: 1,
                }
            ),
            None
        );
        assert_eq!(
            crop_bgra_bytes(
                &src[..src.len() - 1],
                4,
                3,
                CropRect {
                    x: 0,
                    y: 0,
                    width: 4,
                    height: 3,
                }
            ),
            None
        );
    }

    #[test]
    fn inner_radius_clamps_non_positive_and_non_finite() {
        assert_eq!(inner_radius(10.0, 2.0), 8.0);
        assert_eq!(inner_radius(2.0, 5.0), 0.0);
        assert_eq!(inner_radius(f32::NAN, 2.0), 0.0);
        assert_eq!(inner_radius(10.0, f32::INFINITY), 0.0);
    }
}
