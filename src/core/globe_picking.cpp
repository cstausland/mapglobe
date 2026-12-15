#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_picking.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace mapglobe::globe_picking {

namespace gd = globe_device;
namespace gm = globe_math;
namespace go = globe_objects;

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr float MARKER_ROW = 1e29f; // a drape's blank and seam rows are above it

/// A set's segments against the pixel: the nearest within tolerance, nearer to the eye on
/// a tie, into best (key: the pixel distance, rounded, and the depth).
void pick_segments(const globe_camera::GlobeCamera& camera, const globe_lines::Segments& seg,
                   const std::string& owner, double tolerance, double x, double y,
                   const globe_tiles::SurfaceTiles* terrain, std::optional<PickResult>& best,
                   std::pair<double, double>& best_key) {
    const Projected a = project(camera, seg.starts);
    const Projected b = project(camera, seg.ends);
    const std::size_t n = seg.starts.size();
    std::vector<double> t(n);
    std::vector<double> distance(n);
    std::vector<bool> hit(n);
    bool any = false;
    for (std::size_t k = 0; k < n; ++k) {
        const double dx = b.x[k] - a.x[k];
        const double dy = b.y[k] - a.y[k];
        const double length2 = std::max(dx * dx + dy * dy, 1e-12);
        t[k] = std::clamp(((x - a.x[k]) * dx + (y - a.y[k]) * dy) / length2, 0.0, 1.0);
        distance[k] = std::hypot(a.x[k] + t[k] * dx - x, a.y[k] + t[k] * dy - y);
        hit[k] = a.in_front[k] && b.in_front[k] && distance[k] <= tolerance;
        any = any || hit[k];
    }
    if (!any) {
        return;
    }
    std::vector<Vec3> nearest(n);
    for (std::size_t k = 0; k < n; ++k) {
        nearest[k] = seg.starts[k] + (seg.ends[k] - seg.starts[k]) * t[k];
    }
    const std::vector<bool> behind = behind_the_earth(camera, nearest);
    const Vec3 eye = camera.eye();
    for (std::size_t k = 0; k < n; ++k) {
        if (!hit[k] || behind[k]) {
            continue;
        }
        const double depth = a.depth[k] + (b.depth[k] - a.depth[k]) * t[k];
        const std::pair<double, double> key = {py::round(distance[k], 1), depth};
        if (key < best_key && !hidden_by_terrain(terrain, eye, nearest[k])) {
            best_key = key;
            best = PickResult{owner, -1, go::PartKind::lines, nearest[k]};
        }
    }
}

/// The segments of a drape's rows, without its blank and seam rows.
globe_lines::Segments drape_segments(std::span<const float> rows) {
    std::vector<float> kept;
    for (std::size_t r = 0; r + gd::LINE_INSTANCE_FLOATS <= rows.size();
         r += gd::LINE_INSTANCE_FLOATS) {
        if (std::abs(rows[r]) < MARKER_ROW) {
            kept.insert(kept.end(), rows.begin() + static_cast<std::ptrdiff_t>(r),
                        rows.begin() + static_cast<std::ptrdiff_t>(r + gd::LINE_INSTANCE_FLOATS));
        }
    }
    return globe_lines::segment_points(kept);
}

} // namespace

bool hidden_by_terrain(const globe_tiles::SurfaceTiles* terrain, Vec3 eye, Vec3 point) {
    if (terrain == nullptr) {
        return false;
    }
    const Vec3 to = point - eye;
    const double distance = norm(to);
    if (distance < 1e-9) {
        return false;
    }
    const std::optional<double> t = terrain->ray_ground(eye, to / distance);
    return t && *t < distance - std::max(1.0, distance * HIDDEN_MARGIN);
}

Projected project(const globe_camera::GlobeCamera& camera, std::span<const Vec3> points) {
    const Vec3 eye = camera.eye();
    const Mat3 rotation = camera.view_rotation();
    const double th = camera.tan_half_fov();
    const double aspect = camera.aspect();
    Projected out;
    for (const Vec3& p : points) {
        const Vec3 v = rotation * (p - eye);
        const double depth = -v.z;
        const bool in_front = depth > globe_depth::MIN_NEAR;
        const double safe = in_front ? depth : 1.0;
        const double nx = v.x / safe / (th * aspect);
        const double ny = v.y / safe / th;
        out.x.push_back((nx + 1.0) * 0.5 * camera.view_width);
        out.y.push_back((1.0 - ny) * 0.5 * camera.view_height);
        out.depth.push_back(depth);
        out.in_front.push_back(in_front);
    }
    return out;
}

std::vector<bool> behind_the_earth(const globe_camera::GlobeCamera& camera,
                                   std::span<const Vec3> points) {
    const Vec3 eye = camera.eye();
    const Vec3 scaled = {eye.x / gm::WGS84_A, eye.y / gm::WGS84_A, eye.z / gm::WGS84_B};
    const double vh2 = dot(scaled, scaled) - 1.0;
    return gm::scaled_points_occluded(scaled.x, scaled.y, scaled.z, vh2, points);
}

std::optional<PickResult> pick_points(const globe_camera::GlobeCamera& camera,
                                      std::span<const globe_chunks::Culled> point_sets, double x,
                                      double y, const globe_tiles::SurfaceTiles* terrain) {
    const Vec3 eye = camera.eye();
    std::optional<PickResult> best;
    double best_depth = INF;
    const double ratio = camera.pixel_ratio;
    for (const globe_chunks::Culled& c : point_sets) {
        const auto* point_set = static_cast<const globe_points::PointSet*>(c.set);
        if (point_set->owner.empty() || !point_set->image ||
            point_set->image->state != globe_atlas::STATE_READY) {
            continue;
        }
        const std::optional<globe_points::Quad> quad = point_set->quad(ratio);
        if (!quad) {
            continue;
        }
        const double width = quad->width / ratio;
        const double height = quad->height / ratio;
        const double cx = quad->cx / ratio;
        const double cy = quad->cy / ratio;
        for (std::size_t i : c.index) {
            const globe_chunks::Chunk& chunk = *point_set->chunks[i];
            std::vector<Vec3> points = globe_points::point_positions(chunk.instances);
            point_set->place(points);
            const Projected s = project(camera, points);
            const std::vector<bool> behind = behind_the_earth(camera, points);
            for (std::size_t k = 0; k < points.size(); ++k) {
                const bool hit =
                    s.in_front[k] && std::abs(x - (s.x[k] + cx)) <= width * 0.5 + TOLERANCE &&
                    std::abs(y - (s.y[k] - cy)) <= height * 0.5 + TOLERANCE && !behind[k];
                if (hit && s.depth[k] < best_depth &&
                    !hidden_by_terrain(terrain, eye, points[k])) {
                    best_depth = s.depth[k];
                    best =
                        PickResult{point_set->owner, static_cast<long long>(chunk.point_index[k]),
                                   go::PartKind::points, points[k]};
                }
            }
        }
    }
    return best;
}

std::optional<PickResult> pick_lines(const globe_camera::GlobeCamera& camera,
                                     std::span<const globe_chunks::Culled> line_sets, double x,
                                     double y, const globe_tiles::SurfaceTiles* terrain,
                                     std::span<globe_chunks::ChunkedSet* const> ground_sets) {
    std::optional<PickResult> best;
    std::pair<double, double> best_key = {INF, INF};
    for (const globe_chunks::Culled& c : line_sets) {
        const auto* line_set = static_cast<const globe_lines::LineSet*>(c.set);
        if (line_set->owner.empty() || (terrain != nullptr && line_set->ground)) {
            continue;
        }
        const double tolerance = line_set->style.width * 0.5 + TOLERANCE;
        for (std::size_t i : c.index) {
            const std::vector<float>& instances = line_set->chunks[i]->instances;
            const std::size_t rows = instances.size() / globe_device::LINE_INSTANCE_FLOATS;
            if (rows < 2) {
                continue;
            }
            // Without the blank instances at both ends.
            globe_lines::Segments seg =
                globe_lines::segment_points(std::span<const float>(instances).subspan(
                    globe_device::LINE_INSTANCE_FLOATS,
                    (rows - 2) * globe_device::LINE_INSTANCE_FLOATS));
            line_set->place(seg.starts);
            line_set->place(seg.ends);
            if (line_set->range) {
                globe_lines::cut_segments(seg, *line_set->range); // as drawn
            }
            pick_segments(camera, seg, line_set->owner, tolerance, x, y, terrain, best, best_key);
        }
    }
    if (terrain == nullptr) {
        return best;
    }
    // On terrain: the lines on the ground as draped on the tiles drawn near the pixel's ray
    const globe_camera::Ray ray = camera.pixel_ray(x, y);
    const double focal = camera.view_height / (2.0 * camera.tan_half_fov()); // px per radian
    for (globe_chunks::ChunkedSet* s : ground_sets) {
        const auto* line_set = static_cast<const globe_lines::LineSet*>(s);
        if (line_set->owner.empty() || !line_set->ground) {
            continue;
        }
        const double tolerance = line_set->style.width * 0.5 + TOLERANCE;
        for (const globe_tiles::SurfaceTile* tile : terrain->drawn) {
            if (!tile->grid) {
                continue;
            }
            const Vec3 to_centre = Vec3{tile->cx, tile->cy, tile->cz} - ray.origin;
            const double along = dot(to_centre, ray.direction);
            if (along + tile->radius < 0.0) {
                continue;
            }
            const double miss = norm(to_centre - ray.direction * along);
            const double reach = tolerance * std::max(along + tile->radius, 0.0) / focal;
            if (miss > tile->radius + reach) {
                continue;
            }
            for (const globe_tiles::Drape& drape : tile->drapes) {
                if (drape.set == line_set->serial && !drape.rows.empty()) {
                    globe_lines::Segments seg = drape_segments(drape.rows);
                    if (line_set->range) {
                        globe_lines::cut_segments(seg, *line_set->range);
                    }
                    pick_segments(camera, seg, line_set->owner, tolerance, x, y, terrain, best,
                                  best_key);
                }
            }
        }
    }
    return best;
}

std::vector<double> ray_triangles(Vec3 origin, Vec3 direction, std::span<const Vec3> a,
                                  std::span<const Vec3> b, std::span<const Vec3> c) {
    std::vector<double> out(a.size(), INF);
    for (std::size_t i = 0; i < a.size(); ++i) {
        const Vec3 e1 = b[i] - a[i];
        const Vec3 e2 = c[i] - a[i];
        const Vec3 p = cross(direction, e2);
        const double det = dot(e1, p);
        const bool ok = std::abs(det) > 1e-12;
        const double inverse = ok ? 1.0 / det : 0.0;
        const Vec3 s = origin - a[i];
        const double u = dot(s, p) * inverse;
        const Vec3 q = cross(s, e1);
        const double v = dot(q, direction) * inverse;
        const double t = dot(e2, q) * inverse;
        if (ok && u >= 0.0 && v >= 0.0 && u + v <= 1.0 && t > 0.0) {
            out[i] = t;
        }
    }
    return out;
}

std::optional<PickResult> pick_meshes(const globe_camera::GlobeCamera& camera,
                                      std::span<const globe_chunks::Culled> parts, double x,
                                      double y, const globe_tiles::SurfaceTiles* terrain) {
    const globe_camera::Ray ray = camera.pixel_ray(x, y);
    double ground = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
    if (terrain != nullptr) {
        if (const std::optional<double> t = terrain->ray_ground(ray.origin, ray.direction)) {
            ground = *t;
        }
    }
    std::optional<PickResult> best;
    double best_t = ground > 0.0 ? ground : INF;
    // On terrain, a fill on the ground is draped on it: it is hit where the ground under the
    // pixel is in it (in longitude and latitude), looking straight down on its triangles
    std::optional<Vec3> ground_point;
    Vec3 above;
    Vec3 down;
    if (terrain != nullptr && ground > 0.0) {
        ground_point = ray.origin + ray.direction * ground;
        const gm::Geodetic g = gm::point_to_geodetic(*ground_point);
        above = gm::geodetic_to_ecef_scalar(g.lon, g.lat, 1e5);
        down = -gm::enu_axes(g.lon, g.lat).up;
    }
    for (const globe_chunks::Culled& c : parts) {
        const auto* part = static_cast<const globe_meshes::MeshPart*>(c.set);
        if (part->owner.empty()) {
            continue;
        }
        const bool draped = terrain != nullptr && part->ground;
        if (draped && !ground_point) {
            continue;
        }
        for (std::size_t i : c.index) {
            const globe_meshes::MeshChunk& chunk = part->mesh_chunk(i);
            std::vector<Vec3> points = chunk.positions();
            part->place(points);
            std::vector<Vec3> pa;
            std::vector<Vec3> pb;
            std::vector<Vec3> pc;
            for (std::size_t k = 0; k + 2 < chunk.indices.size(); k += 3) {
                pa.push_back(points[chunk.indices[k]]);
                pb.push_back(points[chunk.indices[k + 1]]);
                pc.push_back(points[chunk.indices[k + 2]]);
            }
            if (draped) {
                const std::vector<double> t = ray_triangles(above, down, pa, pb, pc);
                if (std::any_of(t.begin(), t.end(), [](double v) { return std::isfinite(v); })) {
                    best_t = std::min(best_t, ground);
                    best = PickResult{part->owner, -1, go::PartKind::meshes, *ground_point};
                }
                continue;
            }
            std::vector<double> t = ray_triangles(ray.origin, ray.direction, pa, pb, pc);
            if (t.empty()) {
                continue;
            }
            if (part->range && !part->chunk_measures.empty()) {
                // A measured part is hit only where it is drawn: its measure there in range
                const std::vector<float> measures = chunk.measures();
                for (std::size_t k = 0; k < t.size(); ++k) {
                    if (!std::isfinite(t[k])) {
                        continue;
                    }
                    const Vec3 p = ray.origin + ray.direction * t[k];
                    const Vec3 n = cross(pb[k] - pa[k], pc[k] - pa[k]);
                    const double area = dot(n, n);
                    const double wb =
                        area > 0.0 ? dot(cross(p - pa[k], pc[k] - pa[k]), n) / area : 0.0;
                    const double wc =
                        area > 0.0 ? dot(cross(pb[k] - pa[k], p - pa[k]), n) / area : 0.0;
                    const auto m = [&](std::size_t corner) {
                        return static_cast<double>(measures[chunk.indices[3 * k + corner]]);
                    };
                    const double measure =
                        part->measure_origin + (1.0 - wb - wc) * m(0) + wb * m(1) + wc * m(2);
                    if (!(measure >= part->range->from && measure <= part->range->to)) {
                        t[k] = INF;
                    }
                }
            }
            const auto k =
                static_cast<std::size_t>(std::min_element(t.begin(), t.end()) - t.begin());
            // A ground fill lies on the ground: it is hit where the ground is.
            if (t[k] < best_t || (part->ground && std::isfinite(t[k]))) {
                best_t = std::min(best_t, t[k]);
                best = PickResult{part->owner, -1, go::PartKind::meshes,
                                  ray.origin + ray.direction * t[k]};
            }
        }
    }
    return best;
}

std::optional<PickResult> pick_images(const globe_camera::GlobeCamera& camera,
                                      const globe_images::ImageSets& images, double x, double y,
                                      const globe_tiles::SurfaceTiles* terrain) {
    const globe_camera::Ray ray = camera.pixel_ray(x, y);
    double ground = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
    if (terrain != nullptr) {
        if (const std::optional<double> t = terrain->ray_ground(ray.origin, ray.direction)) {
            ground = *t;
        }
    }
    const bool on_ground = ground > 0.0 && std::isfinite(ground);
    const auto drawn = [&](const globe_chunks::ChunkedSet& set) {
        return !set.owner.empty() && images.texture_of(images.part(set)) != 0;
    };
    const auto kind_of = [](const globe_images::SurfacePart& part) {
        return part.path.empty() ? go::PartKind::grids : go::PartKind::images;
    };
    std::optional<PickResult> best;
    double best_t = on_ground ? ground : INF;
    // At an altitude: the ray against the mesh's triangles, the nearest where something is
    // drawn (a grid's cell with a level) at the s, t there
    for (const globe_chunks::Culled& c : images.culled) {
        if (c.set->ground || !drawn(*c.set)) {
            continue;
        }
        const globe_images::SurfacePart& part = images.part(*c.set);
        const std::size_t count = part.indices.size() / 3;
        std::vector<Vec3> pa(count);
        std::vector<Vec3> pb(count);
        std::vector<Vec3> pc(count);
        for (std::size_t k = 0; k < count; ++k) {
            pa[k] = part.grid[part.indices[3 * k]];
            pb[k] = part.grid[part.indices[3 * k + 1]];
            pc[k] = part.grid[part.indices[3 * k + 2]];
        }
        const std::vector<double> t = ray_triangles(ray.origin, ray.direction, pa, pb, pc);
        std::vector<std::size_t> hits;
        for (std::size_t k = 0; k < count; ++k) {
            if (t[k] < best_t) {
                hits.push_back(k);
            }
        }
        std::sort(hits.begin(), hits.end(),
                  [&](std::size_t a, std::size_t b) { return t[a] < t[b]; });
        for (const std::size_t k : hits) {
            // The draw's s, t at the hit: the corners' weighted by where it is in the triangle
            const Vec3 p = ray.origin + ray.direction * t[k];
            const Vec3 n = cross(pb[k] - pa[k], pc[k] - pa[k]);
            const double area = dot(n, n);
            if (!(area > 0.0)) {
                continue;
            }
            const double wb = dot(cross(p - pa[k], pc[k] - pa[k]), n) / area;
            const double wc = dot(cross(pb[k] - pa[k], p - pa[k]), n) / area;
            const double wa = 1.0 - wb - wc;
            const auto st = [&](std::size_t corner, int which) {
                return static_cast<double>(
                    part.vertices[part.indices[3 * k + corner] * gd::SURFACE_VERTEX_FLOATS + 6 +
                                  static_cast<std::size_t>(which)]);
            };
            const double s = wa * st(0, 0) + wb * st(1, 0) + wc * st(2, 0);
            const double tt = wa * st(0, 1) + wb * st(1, 1) + wc * st(2, 1);
            if (const std::optional<long long> index = part.hit_air(s, tt)) {
                best_t = t[k];
                best = PickResult{part.owner, *index, kind_of(part), p};
                break;
            }
        }
    }
    // On the ground: where the ground under the pixel is in one, the last drawn first
    if (!best && on_ground) {
        const Vec3 point = ray.origin + ray.direction * ground;
        const gm::Geodetic g = gm::point_to_geodetic(point);
        for (auto it = images.shown.rbegin(); it != images.shown.rend(); ++it) {
            if (!(*it)->ground || !drawn(**it)) {
                continue;
            }
            const globe_images::SurfacePart& part = images.part(**it);
            if (const std::optional<long long> index = part.hit_ground(g.lon, g.lat)) {
                best = PickResult{part.owner, *index, kind_of(part), point};
                break;
            }
        }
    }
    return best;
}

std::optional<PickResult> pick_models(const globe_camera::GlobeCamera& camera,
                                      const globe_models::ModelSets& models, double x, double y,
                                      const globe_tiles::SurfaceTiles* terrain) {
    const globe_camera::Ray ray = camera.pixel_ray(x, y);
    double ground = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
    if (terrain != nullptr) {
        if (const std::optional<double> t = terrain->ray_ground(ray.origin, ray.direction)) {
            ground = *t;
        }
    }
    std::optional<PickResult> best;
    double best_t = ground > 0.0 ? ground : INF;
    for (const globe_chunks::Culled& c : models.culled) {
        const auto* part = static_cast<const globe_models::ModelPart*>(c.set);
        if (part->owner.empty() || !part->asset || part->chunks.empty()) {
            continue;
        }
        // Its bounding sphere first
        const Vec3 to_centre = part->centres[0] - ray.origin;
        const double along = dot(to_centre, ray.direction);
        const double r = part->radii[0];
        const double miss = dot(to_centre, to_centre) - along * along;
        if (miss > r * r || along + r < 0.0 || along - r > best_t) {
            continue;
        }
        const globe_models::ModelAsset& asset = *part->asset;
        for (const int n : part->drawing) {
            const auto node = static_cast<std::size_t>(n);
            // Into the node's space: a point there is origin + factor x (M p + t), ECEF; the
            // ray keeps its parameter (distance along it)
            const Mat4& g = part->transforms[node];
            Mat3 linear;
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    linear.m[i][j] = g.m[i][j];
                }
            }
            const Mat3 m = part->axes * linear;
            const Vec3 t = part->axes * Vec3{g.m[0][3], g.m[1][3], g.m[2][3]};
            const Vec3 c0 = {m.m[0][0], m.m[1][0], m.m[2][0]};
            const Vec3 c1 = {m.m[0][1], m.m[1][1], m.m[2][1]};
            const Vec3 c2 = {m.m[0][2], m.m[1][2], m.m[2][2]};
            const double det = dot(c0, cross(c1, c2));
            if (!(std::abs(det) > 0.0) || !std::isfinite(det)) {
                continue;
            }
            // The inverse: the cofactors' rows over the determinant
            const Mat3 inverse =
                Mat3::rows(cross(c1, c2) / det, cross(c2, c0) / det, cross(c0, c1) / det);
            const Vec3 origin = inverse * ((ray.origin - part->origin) / part->factor - t);
            const Vec3 direction = inverse * (ray.direction / part->factor);
            for (const int p : asset.nodes[node].primitives) {
                const globe_models::ModelPrimitive& primitive =
                    asset.primitives[static_cast<std::size_t>(p)];
                // Its box, then its triangles
                double enter = 0.0;
                double leave = best_t;
                for (int k = 0; k < 3; ++k) {
                    if (std::abs(direction[k]) < 1e-300) {
                        if (origin[k] < primitive.low[static_cast<std::size_t>(k)] ||
                            origin[k] > primitive.high[static_cast<std::size_t>(k)]) {
                            leave = -1.0;
                        }
                        continue;
                    }
                    double t0 =
                        (primitive.low[static_cast<std::size_t>(k)] - origin[k]) / direction[k];
                    double t1 =
                        (primitive.high[static_cast<std::size_t>(k)] - origin[k]) / direction[k];
                    if (t0 > t1) {
                        std::swap(t0, t1);
                    }
                    enter = std::max(enter, t0);
                    leave = std::min(leave, t1);
                }
                if (enter > leave) {
                    continue;
                }
                const auto corner = [&](std::uint32_t i) {
                    const std::array<float, 3>& q = primitive.positions[i];
                    return Vec3{q[0], q[1], q[2]};
                };
                // A single-sided material's back faces are not drawn, so not hit. d is above
                // 0 where the ray sees the triangle anticlockwise in the node's space: its
                // front, also where the node is mirrored (glTF: the winding then turns, so
                // the same side stays the front)
                const bool both_sides =
                    asset.materials[static_cast<std::size_t>(primitive.material)].double_sided;
                for (std::size_t k = 0; k + 2 < primitive.indices.size(); k += 3) {
                    const Vec3 a = corner(primitive.indices[k]);
                    const Vec3 e1 = corner(primitive.indices[k + 1]) - a;
                    const Vec3 e2 = corner(primitive.indices[k + 2]) - a;
                    const Vec3 q = cross(direction, e2);
                    const double d = dot(e1, q);
                    if (d == 0.0 || (!both_sides && d < 0.0)) {
                        continue;
                    }
                    const Vec3 s = origin - a;
                    const double u = dot(s, q) / d;
                    const Vec3 w = cross(s, e1);
                    const double v = dot(w, direction) / d;
                    const double hit = dot(e2, w) / d;
                    if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && hit > 0.0 && hit < best_t) {
                        best_t = hit;
                        best = PickResult{part->owner, asset.nodes[node].index,
                                          go::PartKind::models, ray.origin + ray.direction * hit};
                    }
                }
            }
        }
    }
    return best;
}

std::optional<PickResult> pick_volumes(const globe_camera::GlobeCamera& camera,
                                       const globe_grids3d::VolumeSet& volumes, double x, double y,
                                       const globe_tiles::SurfaceTiles* terrain) {
    if (volumes.empty()) {
        return std::nullopt;
    }
    const globe_camera::Ray ray = camera.pixel_ray(x, y);
    double ground = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
    if (terrain != nullptr) {
        if (const std::optional<double> t = terrain->ray_ground(ray.origin, ray.direction)) {
            ground = *t;
        }
    }
    const double limit = ground > 0.0 && std::isfinite(ground) ? ground : INF;
    const auto found = volumes.hit(ray.origin, ray.direction, limit);
    if (!found) {
        return std::nullopt;
    }
    return PickResult{found->first, found->second.index, go::PartKind::grids3d,
                      ray.origin + ray.direction * found->second.distance};
}

namespace {

/// The image or the mesh (or model) under the pixel, as pick weighs them.
std::optional<PickResult> nearest_surface(const globe_camera::GlobeCamera& camera,
                                          const globe_meshes::MeshSets& meshes, double x, double y,
                                          const globe_tiles::SurfaceTiles* terrain,
                                          const globe_images::ImageSets* images,
                                          const globe_models::ModelSets* models) {
    std::optional<PickResult> mesh = pick_meshes(camera, meshes.culled, x, y, terrain);
    if (models != nullptr) {
        // A model and a mesh: the nearer
        if (std::optional<PickResult> model = pick_models(camera, *models, x, y, terrain)) {
            const Vec3 eye = camera.pixel_ray(x, y).origin;
            if (!mesh || norm(model->point - eye) < norm(mesh->point - eye)) {
                mesh = model;
            }
        }
    }
    std::optional<PickResult> image =
        images != nullptr ? pick_images(camera, *images, x, y, terrain) : std::nullopt;
    if (!image || !mesh) {
        return image ? image : mesh;
    }
    const Vec3 eye = camera.pixel_ray(x, y).origin;
    const double to_mesh = norm(mesh->point - eye);
    return norm(image->point - eye) < to_mesh - std::max(1.0, to_mesh * HIDDEN_MARGIN) ? image
                                                                                       : mesh;
}

} // namespace

std::optional<PickResult>
pick(const globe_camera::GlobeCamera& camera, const globe_points::PointSets& points,
     const globe_lines::LineSets& lines, const globe_meshes::MeshSets& meshes, double x, double y,
     const globe_tiles::SurfaceTiles* terrain, const globe_images::ImageSets* images,
     const globe_models::ModelSets* models, const globe_grids3d::VolumeSet* volumes) {
    if (auto found = pick_points(camera, points.culled, x, y, terrain)) {
        return found;
    }
    std::vector<globe_chunks::ChunkedSet*> ground_lines;
    if (terrain != nullptr) {
        for (globe_chunks::ChunkedSet* s : lines.shown) {
            if (s->ground) {
                ground_lines.push_back(s);
            }
        }
    }
    if (auto found = pick_lines(camera, lines.culled, x, y, terrain, ground_lines)) {
        return found;
    }
    std::optional<PickResult> surface =
        nearest_surface(camera, meshes, x, y, terrain, images, models);
    if (volumes != nullptr) {
        // A 3D grid where it gathers half its opacity before the mesh, model or image
        if (std::optional<PickResult> volume = pick_volumes(camera, *volumes, x, y, terrain)) {
            const Vec3 eye = camera.pixel_ray(x, y).origin;
            if (!surface || norm(volume->point - eye) < norm(surface->point - eye)) {
                return volume;
            }
        }
    }
    return surface;
}

} // namespace mapglobe::globe_picking
