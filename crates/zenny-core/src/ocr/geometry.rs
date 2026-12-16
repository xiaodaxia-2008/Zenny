//! OCR text-region geometry, ported from `src/core/ocr_geometry.cpp`.
//!
//! The C++ version leans on Leptonica (border tracing, polygon fill) and
//! Clipper2 (polygon inflation). This port implements the same pipeline in
//! safe Rust: 8-connected components, Moore contour tracing, convex hull,
//! rotating-calipers minimum-area rectangle and even-odd polygon filling.
//! Inflation is applied to the resulting rectangle's half extents, which is
//! exact for the convex regions OCR detection produces and avoids a full
//! polygon-offset implementation.

/// A point in the detector's pixel space.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct OcrPoint {
    pub x: f32,
    pub y: f32,
}

/// One detected text region: its rotated rectangle and mean probability.
#[derive(Debug, Clone, PartialEq)]
pub struct OcrDetection {
    pub quad: [OcrPoint; 4],
    pub score: f32,
}

/// Minimum probability for a pixel to belong to a region.
const PIXEL_THRESHOLD: f32 = 0.3;
/// Regions whose mean probability is below this are dropped.
const SCORE_THRESHOLD: f32 = 0.6;
/// Regions with a minimum rectangle side below this are dropped.
const MIN_SIDE: f64 = 3.0;
/// Regions with a polygon area below this are dropped.
const MIN_AREA: f64 = 100.0;

/// Finds and expands text regions in a detector probability map
/// (`width * height` values).
pub fn detect_ocr_regions(
    probability: &[f32],
    width: i32,
    height: i32,
) -> Result<Vec<OcrDetection>, String> {
    if width <= 0 || height <= 0 || probability.len() != width as usize * height as usize {
        return Err("invalid OCR probability map".to_owned());
    }
    let (width, height) = (width as usize, height as usize);
    let mut mask = vec![false; width * height];
    let mut any = false;
    for (index, value) in probability.iter().enumerate() {
        if *value > PIXEL_THRESHOLD {
            mask[index] = true;
            any = true;
        }
    }
    if !any {
        return Ok(Vec::new());
    }

    let mut output = Vec::new();
    for component in components(&mask, width, height) {
        let contour = trace_outer_contour(&mask, width, height, component);
        let path = dedupe(contour);
        if path.len() < 3 || polygon_area(&path) < MIN_AREA {
            continue;
        }
        let Some(rect) = minimum_rect(&path) else {
            continue;
        };
        if rect.min_side < MIN_SIDE {
            continue;
        }
        let score = mean_probability(&path, probability, width, height);
        if score < SCORE_THRESHOLD {
            continue;
        }
        let perimeter = polygon_perimeter(&path);
        if perimeter <= 0.0 {
            continue;
        }
        let delta = 1.4 * polygon_area(&path) / perimeter;
        output.push(OcrDetection {
            quad: expand_quad(rect.corners, delta as f32),
            score,
        });
    }
    Ok(output)
}

/// 8-connected components of the binary mask, as pixel coordinates.
fn components(mask: &[bool], width: usize, height: usize) -> Vec<(usize, usize)> {
    let mut visited = vec![false; mask.len()];
    let mut starts = Vec::new();
    for y in 0..height {
        for x in 0..width {
            let index = y * width + x;
            if !mask[index] || visited[index] {
                continue;
            }
            starts.push((x, y));
            let mut stack = vec![(x, y)];
            visited[index] = true;
            while let Some((cx, cy)) = stack.pop() {
                for dy in -1i32..=1 {
                    for dx in -1i32..=1 {
                        let nx = cx as i32 + dx;
                        let ny = cy as i32 + dy;
                        if nx < 0 || ny < 0 || nx >= width as i32 || ny >= height as i32 {
                            continue;
                        }
                        let neighbour = ny as usize * width + nx as usize;
                        if mask[neighbour] && !visited[neighbour] {
                            visited[neighbour] = true;
                            stack.push((nx as usize, ny as usize));
                        }
                    }
                }
            }
        }
    }
    starts
}

/// Moore-neighbour boundary tracing of the component containing `start`.
fn trace_outer_contour(
    mask: &[bool],
    width: usize,
    height: usize,
    start: (usize, usize),
) -> Vec<(i32, i32)> {
    // Clockwise from east.
    const NEIGHBOURS: [(i32, i32); 8] = [
        (1, 0),
        (1, 1),
        (0, 1),
        (-1, 1),
        (-1, 0),
        (-1, -1),
        (0, -1),
        (1, -1),
    ];
    let foreground = |x: i32, y: i32| {
        x >= 0
            && y >= 0
            && (x as usize) < width
            && (y as usize) < height
            && mask[y as usize * width + x as usize]
    };
    let (sx, sy) = (start.0 as i32, start.1 as i32);
    let mut current = (sx, sy);
    // We enter the start pixel from the west (background by construction).
    let mut backtrack = (sx - 1, sy);
    let mut contour = vec![current];
    let limit = width * height * 8;
    for _ in 0..limit {
        let Some(position) = NEIGHBOURS
            .iter()
            .position(|&(dx, dy)| (current.0 + dx, current.1 + dy) == backtrack)
        else {
            break;
        };
        let mut found = None;
        for step in 1..=8 {
            let index = (position + step) % 8;
            let (dx, dy) = NEIGHBOURS[index];
            let candidate = (current.0 + dx, current.1 + dy);
            if foreground(candidate.0, candidate.1) {
                let (pdx, pdy) = NEIGHBOURS[(position + step + 7) % 8];
                found = Some((candidate, (current.0 + pdx, current.1 + pdy)));
                break;
            }
        }
        let Some((next, next_backtrack)) = found else {
            break;
        };
        current = next;
        backtrack = next_backtrack;
        if current == (sx, sy) {
            break;
        }
        contour.push(current);
    }
    contour
}

/// Removes consecutive duplicates and the closing point.
fn dedupe(contour: Vec<(i32, i32)>) -> Vec<(f64, f64)> {
    let mut path: Vec<(f64, f64)> = Vec::with_capacity(contour.len());
    for (x, y) in contour {
        let point = (f64::from(x), f64::from(y));
        if path.last() != Some(&point) {
            path.push(point);
        }
    }
    if path.len() > 1 && path.first() == path.last() {
        path.pop();
    }
    path
}

fn cross(a: (f64, f64), b: (f64, f64), c: (f64, f64)) -> f64 {
    (b.0 - a.0) * (c.1 - a.1) - (b.1 - a.1) * (c.0 - a.0)
}

/// Andrew's monotone chain, removing collinear points like the C++ version.
fn convex_hull(mut points: Vec<(f64, f64)>) -> Vec<(f64, f64)> {
    points.sort_by(|a, b| {
        a.0.partial_cmp(&b.0)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then(a.1.partial_cmp(&b.1).unwrap_or(std::cmp::Ordering::Equal))
    });
    points.dedup();
    if points.len() < 3 {
        return Vec::new();
    }
    let mut hull: Vec<(f64, f64)> = Vec::with_capacity(points.len() * 2);
    for &point in &points {
        while hull.len() >= 2 && cross(hull[hull.len() - 2], hull[hull.len() - 1], point) <= 0.0 {
            hull.pop();
        }
        hull.push(point);
    }
    let lower = hull.len();
    for &point in points.iter().rev().skip(1) {
        while hull.len() > lower && cross(hull[hull.len() - 2], hull[hull.len() - 1], point) <= 0.0
        {
            hull.pop();
        }
        hull.push(point);
    }
    hull.pop();
    hull
}

struct MinimumRect {
    corners: [OcrPoint; 4],
    min_side: f64,
}

fn minimum_rect(points: &[(f64, f64)]) -> Option<MinimumRect> {
    let hull = convex_hull(points.to_vec());
    if hull.len() < 3 {
        return None;
    }
    let mut best_area = f64::INFINITY;
    let mut best = MinimumRect {
        corners: [OcrPoint { x: 0.0, y: 0.0 }; 4],
        min_side: 0.0,
    };
    for index in 0..hull.len() {
        let a = hull[index];
        let b = hull[(index + 1) % hull.len()];
        let (dx, dy) = (b.0 - a.0, b.1 - a.1);
        let length = dx.hypot(dy);
        if length == 0.0 {
            continue;
        }
        let (ux, uy) = (dx / length, dy / length);
        let mut min_u = f64::INFINITY;
        let mut max_u = f64::NEG_INFINITY;
        let mut min_v = f64::INFINITY;
        let mut max_v = f64::NEG_INFINITY;
        for point in &hull {
            let u = point.0 * ux + point.1 * uy;
            let v = -point.0 * uy + point.1 * ux;
            min_u = min_u.min(u);
            max_u = max_u.max(u);
            min_v = min_v.min(v);
            max_v = max_v.max(v);
        }
        let area = (max_u - min_u) * (max_v - min_v);
        if area >= best_area {
            continue;
        }
        best_area = area;
        best.min_side = (max_u - min_u).min(max_v - min_v);
        let coordinates = [
            (min_u, min_v),
            (max_u, min_v),
            (max_u, max_v),
            (min_u, max_v),
        ];
        for (slot, (u, v)) in coordinates.into_iter().enumerate() {
            best.corners[slot] = OcrPoint {
                x: (u * ux - v * uy) as f32,
                y: (u * uy + v * ux) as f32,
            };
        }
    }
    if !best_area.is_finite() {
        return None;
    }
    // Order the corners top-left, top-right, bottom-right, bottom-left.
    let corners = best.corners;
    let sum = |point: &OcrPoint| point.x + point.y;
    let diff = |point: &OcrPoint| point.x - point.y;
    let min_by = |compare: &dyn Fn(&OcrPoint, &OcrPoint) -> bool| {
        corners
            .iter()
            .copied()
            .reduce(|a, b| if compare(&a, &b) { a } else { b })
            .unwrap()
    };
    best.corners = [
        min_by(&|a, b| sum(a) < sum(b)),
        min_by(&|a, b| diff(a) > diff(b)),
        min_by(&|a, b| sum(a) > sum(b)),
        min_by(&|a, b| diff(a) < diff(b)),
    ];
    Some(best)
}

fn polygon_area(path: &[(f64, f64)]) -> f64 {
    let mut sum = 0.0;
    for index in 0..path.len() {
        let a = path[index];
        let b = path[(index + 1) % path.len()];
        sum += a.0 * b.1 - b.0 * a.1;
    }
    sum.abs() * 0.5
}

fn polygon_perimeter(path: &[(f64, f64)]) -> f64 {
    let mut perimeter = 0.0;
    for index in 0..path.len() {
        let a = path[index];
        let b = path[(index + 1) % path.len()];
        perimeter += (a.0 - b.0).hypot(a.1 - b.1);
    }
    perimeter
}

/// Mean probability over pixels whose centre lies inside the polygon
/// (even-odd rule), the equivalent of Leptonica's filled polygon.
fn mean_probability(path: &[(f64, f64)], probability: &[f32], width: usize, height: usize) -> f32 {
    let mut min_x = f64::INFINITY;
    let mut max_x = f64::NEG_INFINITY;
    let mut min_y = f64::INFINITY;
    let mut max_y = f64::NEG_INFINITY;
    for point in path {
        min_x = min_x.min(point.0);
        max_x = max_x.max(point.0);
        min_y = min_y.min(point.1);
        max_y = max_y.max(point.1);
    }
    let start_x = min_x.floor().max(0.0) as usize;
    let end_x = (max_x.ceil() as usize).min(width);
    let start_y = min_y.floor().max(0.0) as usize;
    let end_y = (max_y.ceil() as usize).min(height);
    let mut sum = 0.0;
    let mut count = 0usize;
    for y in start_y..end_y {
        for x in start_x..end_x {
            if point_in_polygon(x as f64 + 0.5, y as f64 + 0.5, path) {
                sum += f64::from(probability[y * width + x]);
                count += 1;
            }
        }
    }
    if count == 0 {
        0.0
    } else {
        (sum / count as f64) as f32
    }
}

fn point_in_polygon(x: f64, y: f64, path: &[(f64, f64)]) -> bool {
    let mut inside = false;
    let mut previous = path.len() - 1;
    for current in 0..path.len() {
        let (xi, yi) = path[current];
        let (xj, yj) = path[previous];
        if (yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi {
            inside = !inside;
        }
        previous = current;
    }
    inside
}

/// Moves each rectangle corner outward by `delta` along both edge directions.
fn expand_quad(quad: [OcrPoint; 4], delta: f32) -> [OcrPoint; 4] {
    let center = OcrPoint {
        x: quad.iter().map(|point| point.x).sum::<f32>() / 4.0,
        y: quad.iter().map(|point| point.y).sum::<f32>() / 4.0,
    };
    let edge = |a: OcrPoint, b: OcrPoint| {
        let (dx, dy) = (b.x - a.x, b.y - a.y);
        let length = (dx * dx + dy * dy).sqrt().max(f32::EPSILON);
        (dx / length, dy / length)
    };
    let u = edge(quad[0], quad[1]);
    let v = edge(quad[1], quad[2]);
    let mut expanded = quad;
    for corner in &mut expanded {
        let offset = (corner.x - center.x, corner.y - center.y);
        let along_u = offset.0 * u.0 + offset.1 * u.1;
        let along_v = offset.0 * v.0 + offset.1 * v.1;
        let signed = |value: f32| {
            if value < 0.0 {
                -(value.abs() + delta)
            } else {
                value.abs() + delta
            }
        };
        let (along_u, along_v) = (signed(along_u), signed(along_v));
        corner.x = center.x + u.0 * along_u + v.0 * along_v;
        corner.y = center.y + u.1 * along_u + v.1 * along_v;
    }
    expanded
}

#[cfg(test)]
mod tests {
    use super::detect_ocr_regions;

    #[test]
    fn returns_nothing_for_an_empty_map() {
        let regions = detect_ocr_regions(&vec![0.0; 240 * 160], 240, 160).unwrap();
        assert!(regions.is_empty());
    }

    #[test]
    fn rejects_an_invalid_map() {
        assert_eq!(
            detect_ocr_regions(&[0.0; 3], 2, 2).unwrap_err(),
            "invalid OCR probability map"
        );
        assert_eq!(
            detect_ocr_regions(&[], 0, 10).unwrap_err(),
            "invalid OCR probability map"
        );
    }

    /// The C++ `tests/ocr_geometry_test.cpp` regression: a tilted text region
    /// plus a separate region below the confidence limit.
    #[test]
    fn detects_a_tilted_region_and_drops_a_low_confidence_one() {
        let (width, height) = (240, 160);
        let mut map = vec![0.0f32; width * height];
        for y in 0..height {
            for x in 0..width {
                let (dx, dy) = (x as f32 - 100.0, y as f32 - 60.0);
                let u = dx * 0.94 + dy * 0.342;
                let v = -dx * 0.342 + dy * 0.94;
                if u.abs() < 45.0 && v.abs() < 10.0 {
                    map[y * width + x] = 0.9;
                }
                if (160..210).contains(&x) && (115..135).contains(&y) {
                    map[y * width + x] = 0.4;
                }
            }
        }
        let regions = detect_ocr_regions(&map, width as i32, height as i32).unwrap();
        assert_eq!(regions.len(), 1);
        let region = &regions[0];
        assert!(region.score > 0.8, "score: {}", region.score);
        let (mut min_x, mut max_x) = (f32::INFINITY, 0.0f32);
        let (mut min_y, mut max_y) = (f32::INFINITY, 0.0f32);
        for point in region.quad {
            assert!(point.x.is_finite() && point.y.is_finite());
            min_x = min_x.min(point.x);
            max_x = max_x.max(point.x);
            min_y = min_y.min(point.y);
            max_y = max_y.max(point.y);
        }
        assert!(min_x < 60.0 && max_x > 140.0, "x: {min_x}..{max_x}");
        assert!(min_y < 40.0 && max_y > 80.0, "y: {min_y}..{max_y}");
    }
}
