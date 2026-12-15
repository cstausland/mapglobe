#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_drape.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace mapglobe::globe_drape {

namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gm = globe_math;
namespace gt = globe_tiles;

namespace {

/// A longitude difference taken the short way, in -180..180.
double wrapped(double d) {
    return d - 360.0 * std::round(d / 360.0);
}

constexpr double POLE_LATITUDE = 90.0 - 1e-9;
constexpr double TINY_STEP = 1e-12; // of a segment's length: cuts closer than this are one

Box box_of(std::span<const double> lons, std::span<const double> lats) {
    Box b{lons[0], lons[0], lats[0], lats[0]};
    for (std::size_t i = 1; i < lons.size(); ++i) {
        b.west = std::min(b.west, lons[i]);
        b.east = std::max(b.east, lons[i]);
        b.south = std::min(b.south, lats[i]);
        b.north = std::max(b.north, lats[i]);
    }
    return b;
}

bool overlaps(const Box& a, double shift, const Box& b) {
    return a.west + shift <= b.east && a.east + shift >= b.west && a.south <= b.north &&
           a.north >= b.south;
}

/// Liang and Barsky: the part of the segment from p0 to p1 inside the box, as [t0, t1].
bool clip_segment(double x0, double y0, double x1, double y1, const Box& box, double& t0,
                  double& t1) {
    t0 = 0.0;
    t1 = 1.0;
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {x0 - box.west, box.east - x0, y0 - box.south, box.north - y0};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0) {
                return false;
            }
        } else {
            const double r = q[i] / p[i];
            if (p[i] < 0.0) {
                t0 = std::max(t0, r);
            } else {
                t1 = std::min(t1, r);
            }
        }
    }
    return t0 <= t1;
}

void push_row(std::vector<float>& rows, float value) {
    rows.insert(rows.end(), gd::LINE_INSTANCE_FLOATS, value);
}

void push_piece(std::vector<float>& rows, const Vec3& a, const Vec3& b, double da, double db,
                double ma, double mb) {
    float row[gd::LINE_INSTANCE_FLOATS];
    for (int k = 0; k < 3; ++k) {
        const float ha = static_cast<float>(a[k]);
        const float hb = static_cast<float>(b[k]);
        row[k] = ha;
        row[3 + k] = static_cast<float>(a[k] - static_cast<double>(ha));
        row[6 + k] = hb;
        row[9 + k] = static_cast<float>(b[k] - static_cast<double>(hb));
    }
    row[12] = static_cast<float>(da);
    row[13] = static_cast<float>(db);
    const std::array<float, 2> ha = gc::split_value(ma);
    const std::array<float, 2> hb = gc::split_value(mb);
    row[14] = ha[0];
    row[15] = ha[1];
    row[16] = hb[0];
    row[17] = hb[1];
    rows.insert(rows.end(), row, row + gd::LINE_INSTANCE_FLOATS);
}

/// The grid cell and half that a point inside a piece lies in.
struct Cell {
    int c;
    int r;
    bool north_west;
};

Cell cell_at(const gt::TerrainGrid& grid, double x, double y) {
    const int c = std::clamp(static_cast<int>(std::floor(x)), 0, grid.n - 2);
    const int r = std::clamp(static_cast<int>(std::floor(y)), 0, grid.n - 2);
    return {c, r, (x - c) + (y - r) <= 1.0};
}

using Point2 = std::array<double, 2>;

// How near the tile's edge (in grid cells) a clipped corner counts as on it
constexpr double EDGE_TOLERANCE = 1e-9;

/// Inside a convex polygon of either orientation (its edges included, within eps).
bool inside_convex(std::span<const Point2> polygon, Point2 p) {
    constexpr double eps = 1e-12;
    bool any_positive = false;
    bool any_negative = false;
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Point2& a = polygon[i];
        const Point2& b = polygon[(i + 1) % polygon.size()];
        const double side = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
        any_positive = any_positive || side > eps;
        any_negative = any_negative || side < -eps;
    }
    return !(any_positive && any_negative);
}

/// Sutherland and Hodgman: the polygon's part where a x + b y <= c, into out.
void clip_half_plane(const std::vector<Point2>& polygon, double a, double b, double c,
                     std::vector<Point2>& out) {
    out.clear();
    const std::size_t m = polygon.size();
    for (std::size_t i = 0; i < m; ++i) {
        const Point2& p = polygon[i];
        const Point2& q = polygon[(i + 1) % m];
        const double fp = a * p[0] + b * p[1] - c;
        const double fq = a * q[0] + b * q[1] - c;
        if (fp <= 0.0) {
            out.push_back(p);
        }
        if ((fp < 0.0 && fq > 0.0) || (fp > 0.0 && fq < 0.0)) {
            const double t = fp / (fp - fq);
            out.push_back({p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])});
        }
    }
}

double area_of(const std::vector<Point2>& polygon) {
    double twice = 0.0;
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Point2& p = polygon[i];
        const Point2& q = polygon[(i + 1) % polygon.size()];
        twice += p[0] * q[1] - q[0] * p[1];
    }
    return 0.5 * std::abs(twice);
}

} // namespace

std::vector<std::pair<std::size_t, double>> groups_in(std::span<const Box> boxes, const Box& tile) {
    std::vector<std::pair<std::size_t, double>> out;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        for (const double shift : {0.0, -360.0, 360.0}) {
            if (overlaps(boxes[i], shift, tile)) {
                out.emplace_back(i, shift);
            }
        }
    }
    return out;
}

// ----------------------------------------------------------------- lines

GroundLines ground_lines(std::span<const double> lons, std::span<const double> lats,
                         std::span<const std::size_t> first, std::span<const double> dist_a,
                         std::span<const double> dist_b, std::span<const double> measures) {
    GroundLines g;
    const std::size_t count = first.size();
    g.lon_a.resize(count);
    g.lat_a.resize(count);
    g.lon_b.resize(count);
    g.lat_b.resize(count);
    g.dist_a.assign(dist_a.begin(), dist_a.end());
    g.dist_b.assign(dist_b.begin(), dist_b.end());
    g.joined.resize(count);
    for (std::size_t k = 0; k < count; ++k) {
        const std::size_t i = first[k];
        g.lon_a[k] = lons[i];
        g.lat_a[k] = lats[i];
        g.lon_b[k] = lons[i] + wrapped(lons[i + 1] - lons[i]);
        g.lat_b[k] = lats[i + 1];
        g.joined[k] = k > 0 && first[k - 1] + 1 == i ? 1 : 0;
        if (!measures.empty()) {
            g.measure_a.push_back(measures[i]);
            g.measure_b.push_back(measures[i + 1]);
        }
    }
    for (const auto& group : gc::cell_groups(g.lon_a, g.lat_a, GROUP_ITEMS)) {
        std::vector<std::uint32_t> segments;
        for (const std::size_t k : group) {
            segments.push_back(static_cast<std::uint32_t>(k));
        }
        std::sort(segments.begin(), segments.end());
        Box b{g.lon_a[segments[0]], g.lon_a[segments[0]], g.lat_a[segments[0]],
              g.lat_a[segments[0]]};
        for (const std::uint32_t k : segments) {
            b.west = std::min({b.west, g.lon_a[k], g.lon_b[k]});
            b.east = std::max({b.east, g.lon_a[k], g.lon_b[k]});
            b.south = std::min({b.south, g.lat_a[k], g.lat_b[k]});
            b.north = std::max({b.north, g.lat_a[k], g.lat_b[k]});
        }
        g.groups.push_back(std::move(segments));
        g.boxes.push_back(b);
    }
    return g;
}

DrapedLines drape_lines(const gt::TerrainGrid& grid, const GroundLines& lines) {
    DrapedLines out;
    const Box tile{grid.west, grid.east, grid.south, grid.north};
    // The segments that may lie in the tile, in line order
    std::vector<std::pair<std::uint32_t, double>> candidates;
    for (const auto& [g, shift] : groups_in(lines.boxes, tile)) {
        for (const std::uint32_t k : lines.groups[g]) {
            const double lons[2] = {lines.lon_a[k] + shift, lines.lon_b[k] + shift};
            const double lats[2] = {lines.lat_a[k], lines.lat_b[k]};
            if (overlaps(box_of(lons, lats), 0.0, tile)) {
                candidates.emplace_back(k, shift);
            }
        }
    }
    if (candidates.empty()) {
        return out;
    }
    std::sort(candidates.begin(), candidates.end());
    push_row(out.rows, BLANK_ROW);
    const std::size_t count = lines.size();
    const auto part_ends = [&](std::size_t k) {
        return k + 1 >= count || !lines.joined[k + 1];
    };
    bool open = false;      // a run of pieces goes on
    std::size_t last_k = 0; // its last segment,
    double last_shift = 0.0;
    bool last_whole = false; // which it reached the end of
    Vec3 last_point;         // there
    const auto close = [&] {
        push_row(out.rows, last_whole && part_ends(last_k) ? BLANK_ROW : SEAM_ROW);
        open = false;
    };
    std::vector<double> cuts;
    for (const auto& [k, shift] : candidates) {
        const double x0 = grid.grid_x(lines.lon_a[k] + shift);
        const double y0 = grid.grid_y(lines.lat_a[k]);
        const double x1 = grid.grid_x(lines.lon_b[k] + shift);
        const double y1 = grid.grid_y(lines.lat_b[k]);
        double t0 = 0.0;
        double t1 = 1.0;
        if (!clip_segment(lines.lon_a[k] + shift, lines.lat_a[k], lines.lon_b[k] + shift,
                          lines.lat_b[k], tile, t0, t1)) {
            continue;
        }
        const bool goes_on =
            open && lines.joined[k] && last_k + 1 == k && last_whole && last_shift == shift;
        if (t1 - t0 <= 0.0) {
            // A point: no piece, but a run through it goes on
            if (goes_on && t0 == 0.0 && t1 == 1.0) {
                last_k = k;
            }
            continue;
        }
        const bool continues = goes_on && t0 == 0.0;
        if (!continues) {
            if (open) {
                close();
            }
            // From the line's own start, or from a tile edge (the piece before is elsewhere)
            push_row(out.rows, t0 == 0.0 && !lines.joined[k] ? BLANK_ROW : SEAM_ROW);
        }
        // Where the segment crosses the grid's lines and the cells' diagonals
        cuts.clear();
        const auto add_cuts = [&](double v0, double v1) {
            const double dv = v1 - v0;
            if (dv == 0.0) {
                return;
            }
            const double va = v0 + t0 * dv;
            const double vb = v0 + t1 * dv;
            const double hi = std::max(va, vb);
            for (double m = std::floor(std::min(va, vb)) + 1.0; m < hi; m += 1.0) {
                const double t = (m - v0) / dv;
                if (t > t0 + TINY_STEP && t < t1 - TINY_STEP) {
                    cuts.push_back(t);
                }
            }
        };
        add_cuts(x0, x1);
        add_cuts(y0, y1);
        add_cuts(x0 + y0, x1 + y1);
        std::sort(cuts.begin(), cuts.end());
        std::vector<double> ts = {t0};
        for (const double t : cuts) {
            if (t - ts.back() > TINY_STEP) {
                ts.push_back(t);
            }
        }
        if (t1 - ts.back() > TINY_STEP || ts.size() == 1) {
            ts.push_back(t1);
        } else {
            ts.back() = t1;
        }
        const auto x_at = [&](double t) {
            return x0 + t * (x1 - x0);
        };
        const auto y_at = [&](double t) {
            return y0 + t * (y1 - y0);
        };
        const auto dist_at = [&](double t) {
            return lines.dist_a[k] + t * (lines.dist_b[k] - lines.dist_a[k]);
        };
        const auto measure_at = [&](double t) {
            if (lines.measure_a.empty()) {
                return 0.0;
            }
            // The segment's own measures at its ends, exactly: a join tells by them
            return t >= 1.0 ? lines.measure_b[k]
                            : lines.measure_a[k] + t * (lines.measure_b[k] - lines.measure_a[k]);
        };
        Vec3 start = last_point;
        for (std::size_t j = 0; j + 1 < ts.size(); ++j) {
            const double tm = 0.5 * (ts[j] + ts[j + 1]);
            const Cell cell = cell_at(grid, x_at(tm), y_at(tm));
            if (j == 0 && !continues) {
                start = grid.on_triangle(x_at(ts[0]), y_at(ts[0]), cell.c, cell.r, cell.north_west)
                            .point;
            }
            const Vec3 end =
                grid.on_triangle(x_at(ts[j + 1]), y_at(ts[j + 1]), cell.c, cell.r, cell.north_west)
                    .point;
            push_piece(out.rows, start, end, dist_at(ts[j]), dist_at(ts[j + 1]), measure_at(ts[j]),
                       measure_at(ts[j + 1]));
            start = end;
        }
        open = true;
        last_k = k;
        last_shift = shift;
        last_whole = t1 == 1.0;
        last_point = start;
        if (!last_whole) {
            close(); // it leaves the tile
        }
    }
    if (open) {
        close();
    }
    const std::size_t rows = out.rows.size() / gd::LINE_INSTANCE_FLOATS;
    if (rows < 3) {
        out.rows.clear();
        return out;
    }
    out.count = static_cast<int>(rows - 2);
    return out;
}

// ----------------------------------------------------------------- fills

GroundFill ground_fill(std::span<const Vec3> points,
                       std::span<const std::array<std::uint32_t, 3>> triangles) {
    GroundFill f;
    const std::vector<gm::Geodetic> geo = gm::ecef_to_geodetic(points);
    std::vector<double> first_lons;
    std::vector<double> first_lats;
    const auto add_polygon = [&](std::span<const Point2> corners) {
        f.starts.push_back(static_cast<std::uint32_t>(f.lons.size()));
        std::vector<double> lons;
        std::vector<double> lats;
        for (const Point2& p : corners) {
            lons.push_back(p[0]);
            lats.push_back(p[1]);
        }
        f.lons.insert(f.lons.end(), lons.begin(), lons.end());
        f.lats.insert(f.lats.end(), lats.begin(), lats.end());
        f.polygon_boxes.push_back(box_of(lons, lats));
        first_lons.push_back(gm::wrap_lon(lons[0]));
        first_lats.push_back(lats[0]);
    };
    // A triangle with one pole corner: in longitude and latitude it reaches the pole along
    // the meridians of its other two corners.
    const auto add_with_pole = [&](Point2 a, Point2 b, double pole) {
        const double b_lon = a[0] + wrapped(b[0] - a[0]);
        const Point2 corners[4] = {a, {b_lon, b[1]}, {b_lon, pole}, {a[0], pole}};
        add_polygon(corners);
    };
    for (const auto& t : triangles) {
        Point2 c[3];
        int poles = 0;
        int pole_at = 0;
        for (int k = 0; k < 3; ++k) {
            const gm::Geodetic& g = geo[t[static_cast<std::size_t>(k)]];
            c[k] = {g.lon, g.lat};
            if (std::abs(g.lat) >= POLE_LATITUDE) {
                ++poles;
                pole_at = k;
            }
        }
        if (poles >= 2) {
            continue; // along a pole: no area in it
        }
        if (poles == 1) {
            const Point2 a = c[(pole_at + 1) % 3];
            const Point2 b = c[(pole_at + 2) % 3];
            add_with_pole(a, b, c[pole_at][1] > 0.0 ? 90.0 : -90.0);
            continue;
        }
        const double lon_b = c[0][0] + wrapped(c[1][0] - c[0][0]);
        const double lon_c = lon_b + wrapped(c[2][0] - c[1][0]);
        const double winding = lon_c + wrapped(c[0][0] - c[2][0]) - c[0][0];
        if (std::abs(winding) > 180.0) {
            // Round a pole: three triangles, each with the pole as a corner
            const double pole = c[0][1] + c[1][1] + c[2][1] > 0.0 ? 90.0 : -90.0;
            for (int k = 0; k < 3; ++k) {
                add_with_pole(c[k], c[(k + 1) % 3], pole);
            }
            continue;
        }
        const Point2 corners[3] = {c[0], {lon_b, c[1][1]}, {lon_c, c[2][1]}};
        add_polygon(corners);
    }
    if (f.starts.empty()) {
        return f;
    }
    for (const auto& group : gc::cell_groups(first_lons, first_lats, GROUP_ITEMS)) {
        std::vector<std::uint32_t> polygons;
        for (const std::size_t p : group) {
            polygons.push_back(static_cast<std::uint32_t>(p));
        }
        Box b = f.polygon_boxes[polygons[0]];
        for (const std::uint32_t p : polygons) {
            const Box& pb = f.polygon_boxes[p];
            // The polygon's own longitudes, unwrapped from its first corner, which the group's
            // cell holds: shifted to where that corner is in -180..180
            const double shift = first_lons[p] - f.lons[f.starts[p]];
            b.west = std::min(b.west, pb.west + shift);
            b.east = std::max(b.east, pb.east + shift);
            b.south = std::min(b.south, pb.south);
            b.north = std::max(b.north, pb.north);
        }
        f.groups.push_back(std::move(polygons));
        f.boxes.push_back(b);
    }
    // Polygons in a group's box: their first corners in -180..180, as the box has them
    for (std::size_t p = 0; p < f.starts.size(); ++p) {
        const std::size_t begin = f.starts[p];
        const std::size_t end = p + 1 < f.starts.size() ? f.starts[p + 1] : f.lons.size();
        const double shift = first_lons[p] - f.lons[begin];
        if (shift != 0.0) {
            for (std::size_t i = begin; i < end; ++i) {
                f.lons[i] += shift;
            }
            f.polygon_boxes[p].west += shift;
            f.polygon_boxes[p].east += shift;
        }
    }
    return f;
}

DrapedMesh drape_fill(const gt::TerrainGrid& grid, const GroundFill& fill) {
    DrapedMesh out;
    const Box tile{grid.west, grid.east, grid.south, grid.north};
    const int n = grid.n;
    std::vector<std::int64_t> shared(static_cast<std::size_t>(n) * n, -1);
    const auto grid_vertex = [&](std::size_t i) {
        if (shared[i] < 0) {
            shared[i] = static_cast<std::int64_t>(out.points.size());
            out.points.push_back(grid.vertex(i));
            const std::array<float, 3>& v = grid.normals[i];
            out.normals.push_back({v[0], v[1], v[2]});
        }
        return static_cast<std::uint32_t>(shared[i]);
    };
    // Edges on the tile's sides (grid coordinates): the side, or -1. Their skirts are
    // added last.
    const double last = n - 1.0;
    const auto side_of = [last](const Point2& a, const Point2& b) {
        const auto at = [](double u, double v) {
            return std::abs(u - v) <= EDGE_TOLERANCE;
        };
        if (at(a[1], 0.0) && at(b[1], 0.0)) {
            return gt::SIDE_NORTH;
        }
        if (at(a[1], last) && at(b[1], last)) {
            return gt::SIDE_SOUTH;
        }
        if (at(a[0], 0.0) && at(b[0], 0.0)) {
            return gt::SIDE_WEST;
        }
        if (at(a[0], last) && at(b[0], last)) {
            return gt::SIDE_EAST;
        }
        return -1;
    };
    struct SideEdge {
        int side;
        std::uint32_t a;
        std::uint32_t b;
    };
    std::vector<SideEdge> edges;
    std::vector<Point2> polygon;
    std::vector<Point2> piece;
    std::vector<Point2> scratch;
    for (const auto& [g, shift] : groups_in(fill.boxes, tile)) {
        for (const std::uint32_t p : fill.groups[g]) {
            if (!overlaps(fill.polygon_boxes[p], shift, tile)) {
                continue;
            }
            const std::size_t begin = fill.starts[p];
            const std::size_t end = p + 1 < fill.size() ? fill.starts[p + 1] : fill.lons.size();
            polygon.clear();
            double x_lo = std::numeric_limits<double>::infinity();
            double x_hi = -x_lo;
            double y_lo = x_lo;
            double y_hi = -x_lo;
            for (std::size_t i = begin; i < end; ++i) {
                const Point2 q = {grid.grid_x(fill.lons[i] + shift), grid.grid_y(fill.lats[i])};
                polygon.push_back(q);
                x_lo = std::min(x_lo, q[0]);
                x_hi = std::max(x_hi, q[0]);
                y_lo = std::min(y_lo, q[1]);
                y_hi = std::max(y_hi, q[1]);
            }
            const int c0 = std::max(0, static_cast<int>(std::floor(x_lo)));
            const int c1 = std::min(n - 2, static_cast<int>(std::floor(x_hi)));
            const int r0 = std::max(0, static_cast<int>(std::floor(y_lo)));
            const int r1 = std::min(n - 2, static_cast<int>(std::floor(y_hi)));
            for (int r = r0; r <= r1; ++r) {
                // The cells of the row that the polygon reaches
                clip_half_plane(polygon, 0.0, -1.0, -static_cast<double>(r), scratch);
                clip_half_plane(scratch, 0.0, 1.0, r + 1.0, piece);
                if (piece.empty()) {
                    continue;
                }
                double row_lo = std::numeric_limits<double>::infinity();
                double row_hi = -row_lo;
                for (const Point2& q : piece) {
                    row_lo = std::min(row_lo, q[0]);
                    row_hi = std::max(row_hi, q[0]);
                }
                const int row_c0 = std::max(c0, static_cast<int>(std::floor(row_lo)));
                const int row_c1 = std::min(c1, static_cast<int>(std::floor(row_hi)));
                for (int c = row_c0; c <= row_c1; ++c) {
                    for (const bool north_west : {true, false}) {
                        const double fc = c;
                        const double fr = r;
                        // The tile triangle's corners, as build_indices orders them
                        Point2 tri[3];
                        if (north_west) {
                            tri[0] = {fc, fr};
                            tri[1] = {fc, fr + 1.0};
                            tri[2] = {fc + 1.0, fr};
                        } else {
                            tri[0] = {fc + 1.0, fr};
                            tri[1] = {fc, fr + 1.0};
                            tri[2] = {fc + 1.0, fr + 1.0};
                        }
                        if (inside_convex(polygon, tri[0]) && inside_convex(polygon, tri[1]) &&
                            inside_convex(polygon, tri[2])) {
                            std::array<std::uint32_t, 3> t{};
                            for (int k = 0; k < 3; ++k) {
                                const std::size_t i = static_cast<std::size_t>(tri[k][1]) * n +
                                                      static_cast<std::size_t>(tri[k][0]);
                                t[static_cast<std::size_t>(k)] = grid_vertex(i);
                            }
                            out.triangles.push_back(t);
                            for (std::size_t k = 0; k < 3; ++k) {
                                const int side = side_of(tri[k], tri[(k + 1) % 3]);
                                if (side >= 0) {
                                    edges.push_back({side, t[k], t[(k + 1) % 3]});
                                }
                            }
                            continue;
                        }
                        // The triangle's half-planes: x >= c, y >= r, x + y <= c + r + 1 in
                        // the north-west half; x <= c + 1, y <= r + 1, x + y >= c + r + 1
                        // in the other
                        const double sum = fc + fr + 1.0;
                        if (north_west) {
                            clip_half_plane(polygon, -1.0, 0.0, -fc, piece);
                            clip_half_plane(piece, 0.0, -1.0, -fr, scratch);
                            clip_half_plane(scratch, 1.0, 1.0, sum, piece);
                        } else {
                            clip_half_plane(polygon, 1.0, 0.0, fc + 1.0, piece);
                            clip_half_plane(piece, 0.0, 1.0, fr + 1.0, scratch);
                            clip_half_plane(scratch, -1.0, -1.0, -sum, piece);
                        }
                        if (piece.size() < 3 || area_of(piece) < 1e-12) {
                            continue;
                        }
                        const auto first = static_cast<std::uint32_t>(out.points.size());
                        for (const Point2& q : piece) {
                            const gt::GroundPoint gp =
                                grid.on_triangle(q[0], q[1], c, r, north_west);
                            out.points.push_back(gp.point);
                            out.normals.push_back(gp.normal);
                        }
                        for (std::uint32_t i = 1; i + 1 < piece.size(); ++i) {
                            out.triangles.push_back({first, first + i, first + i + 1});
                        }
                        const auto m = static_cast<std::uint32_t>(piece.size());
                        for (std::uint32_t k = 0; k < m; ++k) {
                            const int side = side_of(piece[k], piece[(k + 1) % m]);
                            if (side >= 0) {
                                edges.push_back({side, first + k, first + (k + 1) % m});
                            }
                        }
                    }
                }
            }
        }
    }
    // The skirts hang straight down (the ellipsoid's normal), lit as the edge above
    for (const auto& [side, a, b] : edges) {
        const auto below = static_cast<std::uint32_t>(out.points.size());
        for (const std::uint32_t i : {a, b}) {
            const Vec3 q = out.points[i];
            const Vec3 lit = out.normals[i];
            const Vec3 up = gm::normalize(Vec3{q.x / (gm::WGS84_A * gm::WGS84_A),
                                               q.y / (gm::WGS84_A * gm::WGS84_A),
                                               q.z / (gm::WGS84_B * gm::WGS84_B)});
            out.points.push_back(q - up * grid.skirt);
            out.normals.push_back(lit);
        }
        auto& skirt = out.skirts[static_cast<std::size_t>(side)];
        skirt.push_back({a, b, below + 1});
        skirt.push_back({a, below + 1, below});
    }
    return out;
}

} // namespace mapglobe::globe_drape
