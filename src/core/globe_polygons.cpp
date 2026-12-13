#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_polygons.hpp>
#include <mapglobe/core/py.hpp>

#include <mapbox/earcut.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mapglobe::globe_polygons {

namespace gm = globe_math;
namespace gl = globe_lines;

namespace {

std::size_t at(Index i) {
    return static_cast<std::size_t>(i);
}

/// Python's floor division by 3 for half-edge numbers (-1 stays -1).
Index triangle_of(Index half) {
    return half >= 0 ? half / 3 : -1;
}

std::vector<Index> range_of(std::span<const Index> starts, std::span<const Index> ends,
                            std::span<const Index> rings) {
    std::vector<Index> out;
    for (Index r : rings) {
        for (Index i = starts[at(r)]; i < ends[at(r)]; ++i) {
            out.push_back(i);
        }
    }
    return out;
}

} // namespace

std::vector<Vec3> unit_directions(std::span<const Vec3> points) {
    std::vector<Vec3> out(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        out[i] = points[i] / norm(points[i]);
    }
    return out;
}

std::vector<Vec3> on_ellipsoid(std::span<const Vec3> directions) {
    const double a2 = gm::WGS84_A * gm::WGS84_A;
    const double b2 = gm::WGS84_B * gm::WGS84_B;
    std::vector<Vec3> out(directions.size());
    for (std::size_t i = 0; i < directions.size(); ++i) {
        const Vec3 d = directions[i];
        const double t = 1.0 / std::sqrt((d.x * d.x + d.y * d.y) / a2 + d.z * d.z / b2);
        out[i] = d * t;
    }
    return out;
}

// ----------------------------------------------------------------- the plane

Plane::Plane(std::span<const Vec3> points) {
    const std::vector<Vec3> u = unit_directions(points);
    Vec3 sum = {0.0, 0.0, 0.0};
    for (const Vec3& v : u) {
        sum = sum + v; // numpy's mean over rows: a running sum, then a division
    }
    const Vec3 mean = sum / static_cast<double>(u.size());
    const double length = norm(mean);
    if (length < 1e-9) {
        throw std::invalid_argument(
            "a polygon must not surround the Earth's centre: split it first");
    }
    centre = mean / length;
    const Vec3 helper = std::abs(centre.z) < 0.9 ? Vec3{0.0, 0.0, 1.0} : Vec3{1.0, 0.0, 0.0};
    const Vec3 e = cross(helper, centre);
    east = e / norm(e);
    north = cross(centre, east);
    double lowest = std::numeric_limits<double>::infinity();
    for (const Vec3& v : u) {
        lowest = std::min(lowest, dot(v, centre));
    }
    if (lowest < std::cos(py::radians(MAX_RADIUS))) {
        throw std::invalid_argument("a polygon reaching more than 80 degrees from its centre "
                                    "must be split first");
    }
}

std::vector<XY> Plane::project(std::span<const Vec3> points) const {
    const std::vector<Vec3> u = unit_directions(points);
    std::vector<XY> out(u.size());
    for (std::size_t i = 0; i < u.size(); ++i) {
        const double cos_angle = dot(u[i], centre);
        out[i] = {dot(u[i], east) / cos_angle, dot(u[i], north) / cos_angle};
    }
    return out;
}

std::vector<Vec3> Plane::directions(std::span<const XY> xy) const {
    std::vector<Vec3> out(xy.size());
    for (std::size_t i = 0; i < xy.size(); ++i) {
        out[i] = centre + east * xy[i][0] + north * xy[i][1];
    }
    return out;
}

std::vector<XY> local_plane(std::span<const Vec3> points) {
    return Plane(points).project(points);
}

// ----------------------------------------------------------------- rings

bool point_in_ring(double px, double py, std::span<const XY> ring) {
    const std::size_t n = ring.size();
    std::size_t count = 0;
    for (std::size_t k = 0; k < n; ++k) {
        const double x0 = ring[k][0];
        const double y0 = ring[k][1];
        const double x1 = ring[(k + 1) % n][0];
        const double y1 = ring[(k + 1) % n][1];
        if ((y0 > py) != (y1 > py)) {
            const double x_at = x0 + (py - y0) * (x1 - x0) / (y1 - y0);
            if (px < x_at) {
                ++count;
            }
        }
    }
    return count % 2 == 1;
}

double ring_area(std::span<const XY> ring) {
    const std::size_t n = ring.size();
    double s1 = 0.0;
    double s2 = 0.0;
    for (std::size_t k = 0; k < n; ++k) {
        s1 += ring[k][0] * ring[(k + 1) % n][1];
        s2 += ring[k][1] * ring[(k + 1) % n][0];
    }
    return 0.5 * std::abs(s1 - s2);
}

std::vector<RingGroup> group_rings(std::span<const XY> xy, std::span<const Index> starts,
                                   std::span<const Index> ends) {
    const std::size_t count = starts.size();
    std::vector<std::span<const XY>> rings;
    std::vector<double> areas;
    for (std::size_t k = 0; k < count; ++k) {
        rings.push_back(xy.subspan(at(starts[k]), at(ends[k] - starts[k])));
        areas.push_back(ring_area(rings.back()));
    }
    std::vector<std::uint8_t> inside(count * count, 0); // [i, j]: ring i inside ring j
    std::vector<Index> depth(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        const double px = rings[i][0][0];
        const double py = rings[i][0][1];
        for (std::size_t j = 0; j < count; ++j) {
            if (i != j && areas[j] > areas[i] && point_in_ring(px, py, rings[j])) {
                inside[i * count + j] = 1;
                ++depth[i];
            }
        }
    }
    std::vector<RingGroup> groups;
    std::vector<std::size_t> group_of(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (depth[i] % 2 == 0) {
            group_of[i] = groups.size();
            groups.push_back({static_cast<Index>(i), {}});
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (depth[i] % 2 == 1) {
            std::optional<std::size_t> parent;
            for (std::size_t j = 0; j < count; ++j) {
                if (inside[i * count + j] && depth[j] == depth[i] - 1 &&
                    (!parent || areas[j] < areas[*parent])) {
                    parent = j;
                }
            }
            if (parent) {
                groups[group_of[*parent]].holes.push_back(static_cast<Index>(i));
            }
        }
    }
    return groups;
}

double orientation(const XY& a, const XY& b, const XY& c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

std::vector<double> orientation(std::span<const XY> xy, std::span<const Tri> triangles) {
    std::vector<double> out(triangles.size());
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        out[t] =
            orientation(xy[at(triangles[t][0])], xy[at(triangles[t][1])], xy[at(triangles[t][2])]);
    }
    return out;
}

std::vector<Tri> triangulate(std::span<const XY> xy, std::span<const Index> starts,
                             std::span<const Index> ends) {
    std::vector<Tri> triangles;
    for (const RingGroup& group : group_rings(xy, starts, ends)) {
        std::vector<Index> rings = {group.outer};
        rings.insert(rings.end(), group.holes.begin(), group.holes.end());
        const std::vector<Index> index = range_of(starts, ends, rings);
        std::vector<std::vector<std::array<double, 2>>> polygon;
        for (Index r : rings) {
            polygon.emplace_back(xy.begin() + starts[at(r)], xy.begin() + ends[at(r)]);
        }
        const std::vector<std::uint32_t> local = mapbox::earcut<std::uint32_t>(polygon);
        for (std::size_t k = 0; k + 2 < local.size(); k += 3) {
            triangles.push_back({index[local[k]], index[local[k + 1]], index[local[k + 2]]});
        }
    }
    if (triangles.empty()) {
        return triangles;
    }
    // earcut can leave triangles with no area along a straight run. Without them, the
    // triangle beside is fanned through the run's middle point below.
    std::vector<Tri> kept;
    for (const Tri& t : triangles) {
        double longest = 0.0;
        for (int k = 0; k < 3; ++k) {
            const XY& p = xy[at(t[k])];
            const XY& q = xy[at(t[(k + 1) % 3])];
            const double dx = q[0] - p[0];
            const double dy = q[1] - p[1];
            longest = std::max(longest, dx * dx + dy * dy);
        }
        if (std::abs(orientation(xy[at(t[0])], xy[at(t[1])], xy[at(t[2])])) > 1e-10 * longest) {
            kept.push_back(t);
        }
    }
    std::vector<Index> all(starts.size());
    std::iota(all.begin(), all.end(), 0);
    return split_at_points(xy, std::move(kept), range_of(starts, ends, all));
}

std::vector<Tri> split_at_points(std::span<const XY> xy, std::vector<Tri> triangles,
                                 std::span<const Index> points_in) {
    std::vector<Index> points(points_in.begin(), points_in.end());
    std::stable_sort(points.begin(), points.end(),
                     [&](Index a, Index b) { return xy[at(a)][0] < xy[at(b)][0]; });
    std::vector<double> xs(points.size());
    for (std::size_t k = 0; k < points.size(); ++k) {
        xs[k] = xy[at(points[k])][0];
    }
    const auto n = static_cast<Index>(xy.size());
    for (int round = 0; round < 8; ++round) { // a triangle is fanned once a round
        const std::size_t m = triangles.size();
        if (m == 0) {
            break;
        }
        // Half-edges h: (0, 1) of triangle h, (1, 2) of h - m, (2, 0) of h - 2 m.
        std::vector<std::pair<Index, Index>> half(3 * m);
        std::unordered_map<Index, int> counts;
        std::vector<Index> keys(3 * m);
        for (std::size_t h = 0; h < 3 * m; ++h) {
            const Tri& t = triangles[h % m];
            const std::size_t k = h / m;
            half[h] = {t[k], t[(k + 1) % 3]};
            keys[h] = std::min(half[h].first, half[h].second) * n +
                      std::max(half[h].first, half[h].second);
            ++counts[keys[h]];
        }
        std::vector<std::uint8_t> keep(m, 1);
        std::vector<Tri> fans;
        bool fanned = false;
        for (std::size_t h = 0; h < 3 * m; ++h) {
            if (counts[keys[h]] != 1) {
                continue;
            }
            const std::size_t t = h % m;
            if (!keep[t]) {
                continue;
            }
            const auto [a, b] = half[h];
            const XY pa = xy[at(a)];
            const double dx = xy[at(b)][0] - pa[0];
            const double dy = xy[at(b)][1] - pa[1];
            const double length2 = dx * dx + dy * dy;
            const double slack = 1e-9 * std::sqrt(length2);
            const double lo = std::min(pa[0], pa[0] + dx) - slack;
            const double hi = std::max(pa[0], pa[0] + dx) + slack;
            const auto i0 = std::lower_bound(xs.begin(), xs.end(), lo) - xs.begin();
            const auto i1 = std::upper_bound(xs.begin(), xs.end(), hi) - xs.begin();
            if (i1 - i0 <= 2) {
                continue;
            }
            std::vector<std::pair<double, Index>> on;
            for (auto k = i0; k < i1; ++k) {
                const Index p = points[static_cast<std::size_t>(k)];
                const double rx = xy[at(p)][0] - pa[0];
                const double ry = xy[at(p)][1] - pa[1];
                const double along = (rx * dx + ry * dy) / length2;
                const double across = rx * dy - ry * dx;
                if (along > 1e-9 && along < 1.0 - 1e-9 && std::abs(across) <= 1e-9 * length2) {
                    on.emplace_back(along, p);
                }
            }
            if (on.empty()) {
                continue;
            }
            std::stable_sort(on.begin(), on.end(),
                             [](const auto& x, const auto& y) { return x.first < y.first; });
            std::vector<Index> path = {a};
            for (const auto& [along, p] : on) {
                path.push_back(p);
            }
            path.push_back(b);
            const Index q = triangles[t][(h / m + 2) % 3];
            for (std::size_t k = 0; k + 1 < path.size(); ++k) {
                fans.push_back({path[k], path[k + 1], q});
            }
            keep[t] = 0;
            fanned = true;
        }
        if (!fanned) {
            break;
        }
        std::vector<Tri> next;
        for (std::size_t t = 0; t < m; ++t) {
            if (keep[t]) {
                next.push_back(triangles[t]);
            }
        }
        next.insert(next.end(), fans.begin(), fans.end());
        triangles = std::move(next);
    }
    return triangles;
}

std::vector<Index> following_points(std::size_t count, std::span<const Index> starts,
                                    std::span<const Index> ends) {
    std::vector<Index> following(count);
    std::iota(following.begin(), following.end(), 1);
    for (std::size_t k = 0; k < starts.size(); ++k) {
        following[at(ends[k] - 1)] = starts[k];
    }
    return following;
}

// ----------------------------------------------------------------- the grid

bool Cells::any() const {
    return std::any_of(on.begin(), on.end(), [](std::uint8_t v) { return v != 0; });
}

Index Cells::count() const {
    return static_cast<Index>(
        std::count_if(on.begin(), on.end(), [](std::uint8_t v) { return v != 0; }));
}

Cells inside_cells(std::span<const XY> xy, std::span<const Index> following, double x0, double y0,
                   double cell, Index nx, Index ny) {
    const double span = static_cast<double>(nx + 2) * cell;
    std::vector<double> keys;
    for (std::size_t s = 0; s < xy.size(); ++s) {
        const double ya = xy[s][1];
        const double yb = xy[at(following[s])][1];
        const double xa = xy[s][0];
        const double xb = xy[at(following[s])][0];
        // The rows j whose centre y0 + (j + 1/2) cell is in [lower y, upper y).
        const Index first = std::clamp(
            static_cast<Index>(std::ceil((std::min(ya, yb) - y0) / cell - 0.5)), Index{0}, ny);
        const Index last = std::clamp(
            static_cast<Index>(std::ceil((std::max(ya, yb) - y0) / cell - 0.5)), Index{0}, ny);
        for (Index row = first; row < last; ++row) {
            const double y = y0 + (static_cast<double>(row) + 0.5) * cell;
            const double x = xa + (y - ya) * (xb - xa) / (yb - ya);
            // One sorted key per crossing: its row, then x.
            keys.push_back(static_cast<double>(row) * span + (x - x0 + cell));
        }
    }
    std::sort(keys.begin(), keys.end());
    Cells inside(ny, nx);
    for (Index j = 0; j < ny; ++j) {
        const double row_start = static_cast<double>(j) * span;
        const auto lo = std::lower_bound(keys.begin(), keys.end(), row_start);
        for (Index i = 0; i < nx; ++i) {
            const double centre =
                static_cast<double>(j) * span + (static_cast<double>(i) + 1.5) * cell;
            const auto before = std::lower_bound(keys.begin(), keys.end(), centre) - lo;
            inside.set(j, i, before % 2 == 1);
        }
    }
    return inside;
}

Cells near_ring_cells(std::span<const XY> xy, std::span<const Index> following, double x0,
                      double y0, double cell, Index nx, Index ny) {
    Cells hit(ny + 2, nx + 2);
    const double half_cell = 0.5 * cell;
    for (std::size_t s = 0; s < xy.size(); ++s) {
        const XY a = xy[s];
        const XY b = xy[at(following[s])];
        const double dx = b[0] - a[0];
        const double dy = b[1] - a[1];
        const auto count =
            static_cast<Index>(std::max(std::ceil(std::sqrt(dx * dx + dy * dy) / half_cell), 1.0));
        for (Index r = 0; r < count; ++r) {
            const double t = static_cast<double>(r) / static_cast<double>(count);
            const double px = a[0] + dx * t;
            const double py = a[1] + dy * t;
            const Index i =
                std::clamp(static_cast<Index>(std::floor((px - x0) / cell)), Index{0}, nx - 1);
            const Index j =
                std::clamp(static_cast<Index>(std::floor((py - y0) / cell)), Index{0}, ny - 1);
            hit.set(j + 1, i + 1, true);
        }
    }
    Cells near(ny, nx);
    for (Index j = 0; j < ny; ++j) {
        for (Index i = 0; i < nx; ++i) {
            bool any = false;
            for (Index dj = 0; dj < 3 && !any; ++dj) {
                for (Index di = 0; di < 3 && !any; ++di) {
                    any = hit.at(j + dj, i + di);
                }
            }
            near.set(j, i, any);
        }
    }
    return near;
}

Cells without_pinches(Cells cells) {
    const Index ny = cells.ny;
    const Index nx = cells.nx;
    while (true) {
        std::vector<std::pair<Index, Index>> rising;  // cells[j + 1, i + 1] goes
        std::vector<std::pair<Index, Index>> falling; // cells[j + 1, i] goes
        for (Index j = 0; j + 1 < ny; ++j) {
            for (Index i = 0; i + 1 < nx; ++i) {
                const bool a = cells.at(j, i);
                const bool b = cells.at(j, i + 1);
                const bool c = cells.at(j + 1, i);
                const bool d = cells.at(j + 1, i + 1);
                if (a && d && !b && !c) {
                    rising.emplace_back(j, i);
                }
                if (b && c && !a && !d) {
                    falling.emplace_back(j, i);
                }
            }
        }
        if (rising.empty() && falling.empty()) {
            return cells;
        }
        for (const auto& [j, i] : rising) {
            cells.set(j + 1, i + 1, false);
        }
        for (const auto& [j, i] : falling) {
            cells.set(j + 1, i, false);
        }
    }
}

std::vector<std::vector<Index>> cell_outlines(const Cells& cells) {
    const Index ny = cells.ny;
    const Index nx = cells.nx;
    const Index width = nx + 1;
    auto padded = [&](Index pj, Index pi) {
        return pj >= 1 && pj <= ny && pi >= 1 && pi <= nx && cells.at(pj - 1, pi - 1);
    };
    std::vector<std::pair<Index, Index>> list; // (j, i), row by row
    for (Index j = 0; j < ny; ++j) {
        for (Index i = 0; i < nx; ++i) {
            if (cells.at(j, i)) {
                list.emplace_back(j, i);
            }
        }
    }
    // Each side without a cell beyond it, running with the cell on its left: below,
    // right, above, left, each over all cells. A dict keeps a key's first place.
    std::vector<Index> order;
    std::unordered_map<Index, Index> following;
    auto add = [&](Index from, Index to) {
        if (following.emplace(from, to).second) {
            order.push_back(from);
        } else {
            following[from] = to;
        }
    };
    for (const auto& [j, i] : list) {
        if (!padded(j, i + 1)) {
            add(j * width + i, j * width + i + 1);
        }
    }
    for (const auto& [j, i] : list) {
        if (!padded(j + 1, i + 2)) {
            add(j * width + i + 1, (j + 1) * width + i + 1);
        }
    }
    for (const auto& [j, i] : list) {
        if (!padded(j + 2, i + 1)) {
            add((j + 1) * width + i + 1, (j + 1) * width + i);
        }
    }
    for (const auto& [j, i] : list) {
        if (!padded(j + 1, i)) {
            add((j + 1) * width + i, j * width + i);
        }
    }
    std::vector<std::vector<Index>> loops;
    std::unordered_set<Index> seen;
    for (Index start : order) {
        if (seen.contains(start)) {
            continue;
        }
        std::vector<Index> loop;
        Index corner = start;
        while (!seen.contains(corner)) {
            seen.insert(corner);
            loop.push_back(corner);
            corner = following.at(corner);
        }
        loops.push_back(std::move(loop));
    }
    return loops;
}

GridTriangulation grid_triangulation(std::span<const XY> xy, std::span<const Index> starts,
                                     std::span<const Index> ends, double cell) {
    XY low = xy[0];
    XY high = xy[0];
    for (const XY& p : xy) {
        for (int k = 0; k < 2; ++k) {
            low[k] = std::min(low[k], p[k]);
            high[k] = std::max(high[k], p[k]);
        }
    }
    const XY size = {high[0] - low[0], high[1] - low[1]};
    const double cells = std::ceil(size[0] / cell) * std::ceil(size[1] / cell);
    if (cells > MAX_CELLS) {
        cell *= std::sqrt(cells / MAX_CELLS); // refine() splits what is left
    }
    const auto nx = static_cast<Index>(std::max(std::ceil(size[0] / cell), 1.0));
    const auto ny = static_cast<Index>(std::max(std::ceil(size[1] / cell), 1.0));
    const double x0 = low[0];
    const double y0 = low[1];
    const std::vector<Index> following = following_points(xy.size(), starts, ends);
    Cells inner = inside_cells(xy, following, x0, y0, cell, nx, ny);
    const Cells near = near_ring_cells(xy, following, x0, y0, cell, nx, ny);
    for (std::size_t k = 0; k < inner.on.size(); ++k) {
        inner.on[k] = inner.on[k] && !near.on[k];
    }
    inner = without_pinches(std::move(inner));
    if (!inner.any()) {
        return {{}, triangulate(xy, starts, ends)};
    }
    const std::vector<std::vector<Index>> loops = cell_outlines(inner);
    const Index width = nx + 1;
    std::vector<Index> c00;
    for (Index j = 0; j < ny; ++j) {
        for (Index i = 0; i < nx; ++i) {
            if (inner.at(j, i)) {
                c00.push_back(j * width + i);
            }
        }
    }
    std::vector<Index> corners;
    for (Index c : c00) {
        corners.insert(corners.end(), {c, c + 1, c + width, c + width + 1});
    }
    std::sort(corners.begin(), corners.end());
    corners.erase(std::unique(corners.begin(), corners.end()), corners.end());
    std::vector<Index> order;
    for (const auto& loop : loops) {
        order.insert(order.end(), loop.begin(), loop.end());
    }
    std::vector<Index> on_loops = order;
    std::sort(on_loops.begin(), on_loops.end());
    std::set_difference(corners.begin(), corners.end(), on_loops.begin(), on_loops.end(),
                        std::back_inserter(order));
    const auto n = static_cast<Index>(xy.size());
    std::vector<Index> number(at((nx + 1) * (ny + 1)), -1);
    GridTriangulation out;
    for (std::size_t k = 0; k < order.size(); ++k) {
        number[at(order[k])] = n + static_cast<Index>(k);
        out.grid.push_back({x0 + static_cast<double>(order[k] % width) * cell,
                            y0 + static_cast<double>(order[k] / width) * cell});
    }
    // The band: the rings and the cells' outlines, even-odd.
    std::vector<XY> all(xy.begin(), xy.end());
    all.insert(all.end(), out.grid.begin(), out.grid.end());
    std::vector<Index> all_starts(starts.begin(), starts.end());
    std::vector<Index> all_ends(ends.begin(), ends.end());
    Index loop_start = n;
    for (const auto& loop : loops) {
        all_starts.push_back(loop_start);
        loop_start += static_cast<Index>(loop.size());
        all_ends.push_back(loop_start);
    }
    out.triangles = triangulate(all, all_starts, all_ends);
    for (Index c : c00) {
        out.triangles.push_back({number[at(c)], number[at(c + 1)], number[at(c + width + 1)]});
    }
    for (Index c : c00) {
        out.triangles.push_back({number[at(c)], number[at(c + width + 1)], number[at(c + width)]});
    }
    return out;
}

// ----------------------------------------------------------------- refinement

std::vector<Tri> counter_clockwise(std::span<const XY> xy, std::span<const Tri> triangles) {
    std::vector<Tri> turned(triangles.begin(), triangles.end());
    for (Tri& t : turned) {
        if (orientation(xy[at(t[0])], xy[at(t[1])], xy[at(t[2])]) < 0.0) {
            std::swap(t[1], t[2]);
        }
    }
    return turned;
}

std::vector<Index> half_edge_twins(std::span<const Tri> triangles, std::size_t count) {
    const std::size_t halves = 3 * triangles.size();
    const auto c = static_cast<Index>(count);
    std::vector<Index> key(halves);
    for (std::size_t h = 0; h < halves; ++h) {
        const Tri& t = triangles[h / 3];
        key[h] = t[h % 3] * c + t[(h % 3 + 1) % 3];
    }
    std::vector<Index> order(halves);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&](Index a, Index b) { return key[at(a)] < key[at(b)]; });
    std::vector<Index> sorted_key(halves);
    for (std::size_t k = 0; k < halves; ++k) {
        sorted_key[k] = key[at(order[k])];
    }
    std::vector<Index> twin(halves, -1);
    for (std::size_t h = 0; h < halves; ++h) {
        const Tri& t = triangles[h / 3];
        const Index twin_key = t[(h % 3 + 1) % 3] * c + t[h % 3];
        auto pos = static_cast<std::size_t>(
            std::lower_bound(sorted_key.begin(), sorted_key.end(), twin_key) - sorted_key.begin());
        pos = std::min(pos, halves - 1);
        if (sorted_key[pos] == twin_key) {
            twin[h] = order[pos];
        }
    }
    return twin;
}

std::vector<Tri> delaunay_flips(std::span<const XY> xy, std::vector<Tri> tri, int passes,
                                std::vector<std::uint8_t> dirty) {
    const std::size_t m = tri.size();
    if (m < 2) {
        return tri;
    }
    std::vector<Index> twin = half_edge_twins(tri, xy.size());
    if (dirty.empty()) {
        dirty.assign(m, 1);
    }
    for (int pass = 0; pass < passes; ++pass) {
        // The shared edges of the dirty triangles, each once.
        std::vector<Index> h;
        for (std::size_t t = 0; t < m; ++t) {
            if (dirty[t]) {
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto half = static_cast<Index>(3 * t + k);
                    const Index other = twin[at(half)];
                    if (other >= 0) {
                        h.push_back(std::min(half, other));
                    }
                }
            }
        }
        std::sort(h.begin(), h.end());
        h.erase(std::unique(h.begin(), h.end()), h.end());
        if (h.empty()) {
            break;
        }
        struct Quad {
            Index t1, k1, t2, k2;
            Tri ad, db;
            Index n_bc, n_ca, n_ad, n_db;
        };
        std::vector<std::size_t> candidates;
        std::vector<Quad> quads(h.size());
        for (std::size_t e = 0; e < h.size(); ++e) {
            Quad& q = quads[e];
            const Index g = twin[at(h[e])];
            q.t1 = h[e] / 3;
            q.k1 = h[e] % 3;
            q.t2 = g / 3;
            q.k2 = g % 3;
            const Index a = tri[at(q.t1)][at(q.k1)];
            const Index b = tri[at(q.t1)][at((q.k1 + 1) % 3)];
            const Index c = tri[at(q.t1)][at((q.k1 + 2) % 3)];
            const Index d = tri[at(q.t2)][at((q.k2 + 2) % 3)];
            const XY& xd = xy[at(d)];
            const double pax = xy[at(a)][0] - xd[0];
            const double pay = xy[at(a)][1] - xd[1];
            const double pbx = xy[at(b)][0] - xd[0];
            const double pby = xy[at(b)][1] - xd[1];
            const double pcx = xy[at(c)][0] - xd[0];
            const double pcy = xy[at(c)][1] - xd[1];
            const double det = (pax * pax + pay * pay) * (pbx * pcy - pcx * pby) -
                               (pbx * pbx + pby * pby) * (pax * pcy - pcx * pay) +
                               (pcx * pcx + pcy * pcy) * (pax * pby - pbx * pay);
            const double scale = std::pow(std::max(std::max(std::abs(pax), std::abs(pay)),
                                                   std::max(std::abs(pbx), std::abs(pby))),
                                          4.0);
            // The new triangles (a, d, c) and (d, b, c) must both turn counter-clockwise.
            q.ad = {a, d, c};
            q.db = {d, b, c};
            if (det > 1e-12 * scale && orientation(xy[at(a)], xy[at(d)], xy[at(c)]) > 0.0 &&
                orientation(xy[at(d)], xy[at(b)], xy[at(c)]) > 0.0) {
                candidates.push_back(e);
            }
            q.n_bc = twin[at(3 * q.t1 + (q.k1 + 1) % 3)];
            q.n_ca = twin[at(3 * q.t1 + (q.k1 + 2) % 3)];
            q.n_ad = twin[at(3 * q.t2 + (q.k2 + 1) % 3)];
            q.n_db = twin[at(3 * q.t2 + (q.k2 + 2) % 3)];
        }
        if (candidates.empty()) {
            break;
        }
        // A flip claims its two triangles and their outer neighbours; flips in one pass
        // share none of them. The first candidate wins.
        auto touched = [&](const Quad& q) {
            return std::array<Index, 6>{q.t1,
                                        q.t2,
                                        triangle_of(q.n_bc),
                                        triangle_of(q.n_ca),
                                        triangle_of(q.n_ad),
                                        triangle_of(q.n_db)};
        };
        const auto none = static_cast<Index>(h.size());
        std::vector<Index> claim(m + 1, none);
        for (std::size_t e : candidates) {
            for (Index t : touched(quads[e])) {
                Index& slot = claim[t >= 0 ? at(t) : m];
                slot = std::min(slot, static_cast<Index>(e));
            }
        }
        std::vector<std::size_t> chosen;
        std::vector<Index> waiting_triangles;
        std::vector<std::size_t> waiting;
        for (std::size_t e : candidates) {
            bool own = true;
            for (Index t : touched(quads[e])) {
                own = own && (t < 0 || claim[at(t)] == static_cast<Index>(e));
            }
            (own ? chosen : waiting).push_back(e);
        }
        // Candidates that lost to a neighbouring flip are tested again next pass.
        for (std::size_t e : waiting) {
            waiting_triangles.push_back(quads[e].t1);
        }
        for (std::size_t e : waiting) {
            waiting_triangles.push_back(quads[e].t2);
        }
        for (std::size_t e : chosen) {
            tri[at(quads[e].t1)] = quads[e].ad;
            tri[at(quads[e].t2)] = quads[e].db;
        }
        // (a, d, c): a->d is the old a->d, d->c is new, c->a is the old c->a.
        // (d, b, c): d->b is the old d->b, b->c is the old b->c, c->d is new.
        for (std::size_t e : chosen) {
            const Quad& q = quads[e];
            twin[at(3 * q.t1)] = q.n_ad;
            twin[at(3 * q.t1 + 1)] = 3 * q.t2 + 2;
            twin[at(3 * q.t1 + 2)] = q.n_ca;
            twin[at(3 * q.t2)] = q.n_db;
            twin[at(3 * q.t2 + 1)] = q.n_bc;
            twin[at(3 * q.t2 + 2)] = 3 * q.t1 + 1;
        }
        for (std::size_t e : chosen) {
            const Quad& q = quads[e];
            const std::pair<Index, Index> links[] = {{q.n_ad, 3 * q.t1},
                                                     {q.n_ca, 3 * q.t1 + 2},
                                                     {q.n_db, 3 * q.t2},
                                                     {q.n_bc, 3 * q.t2 + 1}};
            for (const auto& [outer, here] : links) {
                if (outer >= 0) {
                    twin[at(outer)] = here;
                }
            }
        }
        std::fill(dirty.begin(), dirty.end(), 0);
        for (Index t : waiting_triangles) {
            dirty[at(t)] = 1;
        }
        for (std::size_t e : chosen) {
            for (Index t : touched(quads[e])) {
                if (t >= 0) {
                    dirty[at(t)] = 1;
                }
            }
        }
    }
    return tri;
}

Refined split_pass(std::vector<Vec3> flat, std::vector<Level> levels, std::vector<Tri> triangles,
                   double max_length) {
    const std::size_t m = triangles.size();
    const auto n = static_cast<Index>(flat.size());
    // Pairs: (0, 1) of every triangle, then (1, 2), then (2, 0); each sorted.
    std::vector<Index> pair_key(3 * m);
    for (std::size_t k = 0; k < 3; ++k) {
        for (std::size_t t = 0; t < m; ++t) {
            const Index p = triangles[t][k];
            const Index q = triangles[t][(k + 1) % 3];
            pair_key[k * m + t] = std::min(p, q) * n + std::max(p, q);
        }
    }
    std::vector<Index> keys = pair_key;
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    std::vector<std::array<std::size_t, 3>> edge_of(m); // edges ab, bc, ca
    for (std::size_t k = 0; k < 3; ++k) {
        for (std::size_t t = 0; t < m; ++t) {
            edge_of[t][k] = static_cast<std::size_t>(
                std::lower_bound(keys.begin(), keys.end(), pair_key[k * m + t]) - keys.begin());
        }
    }
    std::vector<double> length(keys.size());
    for (std::size_t e = 0; e < keys.size(); ++e) {
        length[e] = norm(flat[at(keys[e] % n)] - flat[at(keys[e] / n)]);
    }
    // Only edges that are the longest of a triangle.
    std::vector<std::uint8_t> long_edge(keys.size(), 0);
    for (std::size_t t = 0; t < m; ++t) {
        std::size_t best = 0;
        for (std::size_t k = 1; k < 3; ++k) {
            if (length[edge_of[t][k]] > length[edge_of[t][best]]) {
                best = k;
            }
        }
        long_edge[edge_of[t][best]] = 1;
    }
    bool any = false;
    for (std::size_t e = 0; e < keys.size(); ++e) {
        long_edge[e] = long_edge[e] && length[e] > max_length;
        any = any || long_edge[e];
    }
    if (!any) {
        return {std::move(flat), std::move(levels), std::move(triangles), m};
    }
    const auto first_new = static_cast<Index>(flat.size());
    std::vector<Index> middle_of(keys.size(), -1);
    std::vector<Vec3> sums;
    for (std::size_t e = 0; e < keys.size(); ++e) {
        if (long_edge[e]) {
            const Index a = keys[e] / n;
            const Index b = keys[e] % n;
            middle_of[e] = first_new + static_cast<Index>(sums.size());
            sums.push_back(flat[at(a)] + flat[at(b)]);
            const Level la = levels[at(a)];
            const Level lb = levels[at(b)];
            levels.push_back({(la[0] + lb[0]) * 0.5, (la[1] + lb[1]) * 0.5});
        }
    }
    for (const Vec3& p : on_ellipsoid(sums)) {
        flat.push_back(p);
    }
    std::vector<Tri> mids(m);
    std::vector<int> count(m, 0);
    for (std::size_t t = 0; t < m; ++t) {
        for (std::size_t k = 0; k < 3; ++k) {
            mids[t][k] = middle_of[edge_of[t][k]];
            count[t] += mids[t][k] >= 0 ? 1 : 0;
        }
    }
    std::vector<Tri> out;
    for (std::size_t t = 0; t < m; ++t) {
        if (count[t] == 0) {
            out.push_back(triangles[t]);
        }
    }
    const std::size_t kept = out.size();
    auto each = [&](int split, auto make) {
        for (std::size_t t = 0; t < m; ++t) {
            if (count[t] == split) {
                out.push_back(make(triangles[t], mids[t]));
            }
        }
    };
    // Three edges: four triangles.
    each(3, [](const Tri& t, const Tri& c) { return Tri{t[0], c[0], c[2]}; });
    each(3, [](const Tri& t, const Tri& c) { return Tri{c[0], t[1], c[1]}; });
    each(3, [](const Tri& t, const Tri& c) { return Tri{c[2], c[1], t[2]}; });
    each(3, [](const Tri&, const Tri& c) { return Tri{c[0], c[1], c[2]}; });
    // Turn each triangle (and its edge middles) so that its corner r comes first.
    auto rotate = [](const Tri& v, std::size_t r) {
        return Tri{v[r % 3], v[(r + 1) % 3], v[(r + 2) % 3]};
    };
    // One edge: turn the triangle so that it is ab, then two triangles.
    auto one_r = [](const Tri& c) {
        std::size_t r = 0;
        while (c[r] < 0) {
            ++r;
        }
        return r;
    };
    each(1, [&](const Tri& t, const Tri& c) {
        const std::size_t r = one_r(c);
        const Tri u = rotate(t, r);
        const Tri v = rotate(c, r);
        return Tri{u[0], v[0], u[2]};
    });
    each(1, [&](const Tri& t, const Tri& c) {
        const std::size_t r = one_r(c);
        const Tri u = rotate(t, r);
        const Tri v = rotate(c, r);
        return Tri{v[0], u[1], u[2]};
    });
    // Two edges: turn it so that ca is the one left, then three triangles.
    auto two_r = [](const Tri& c) {
        std::size_t e = 0;
        while (c[e] >= 0) {
            ++e;
        }
        return (e + 1) % 3;
    };
    each(2, [&](const Tri& t, const Tri& c) {
        const std::size_t r = two_r(c);
        const Tri u = rotate(t, r);
        const Tri v = rotate(c, r);
        return Tri{u[0], v[0], v[1]};
    });
    each(2, [&](const Tri& t, const Tri& c) {
        const std::size_t r = two_r(c);
        const Tri u = rotate(t, r);
        const Tri v = rotate(c, r);
        return Tri{v[0], u[1], v[1]};
    });
    each(2, [&](const Tri& t, const Tri& c) {
        const std::size_t r = two_r(c);
        const Tri u = rotate(t, r);
        const Tri v = rotate(c, r);
        return Tri{u[0], v[1], u[2]};
    });
    return {std::move(flat), std::move(levels), std::move(out), kept};
}

Refined refine(std::vector<Vec3> flat, std::vector<Level> levels, std::vector<Tri> triangles,
               double max_length, const Plane& plane) {
    if (triangles.empty()) {
        return {std::move(flat), std::move(levels), std::move(triangles), 0};
    }
    std::vector<XY> xy = plane.project(flat);
    triangles = counter_clockwise(xy, triangles);
    std::vector<std::uint8_t> dirty;
    for (int k = 0; k < MAX_PASSES; ++k) {
        triangles = delaunay_flips(xy, std::move(triangles), FLIP_PASSES, std::move(dirty));
        Refined split =
            split_pass(std::move(flat), std::move(levels), std::move(triangles), max_length);
        flat = std::move(split.flat);
        levels = std::move(split.levels);
        triangles = std::move(split.triangles);
        if (split.kept == triangles.size()) {
            return {std::move(flat), std::move(levels), std::move(triangles), 0};
        }
        const std::vector<XY> added = plane.project(std::span<const Vec3>(flat).subspan(xy.size()));
        xy.insert(xy.end(), added.begin(), added.end());
        // The triangles that were not split stay Delaunay; only the new ones are tested.
        dirty.assign(triangles.size(), 0);
        for (std::size_t t = split.kept; t < triangles.size(); ++t) {
            dirty[t] = 1;
        }
    }
    triangles = delaunay_flips(xy, std::move(triangles), FLIP_PASSES, std::move(dirty));
    return {std::move(flat), std::move(levels), std::move(triangles), 0};
}

std::vector<double> edge_lift(std::span<const Vec3> flat, std::span<const Tri> triangles) {
    std::vector<double> lift(flat.size(), 0.0);
    for (const Tri& t : triangles) {
        for (std::size_t k = 0; k < 3; ++k) {
            const Index p = t[k];
            const Index q = t[(k + 1) % 3];
            const double chord = norm(flat[at(q)] - flat[at(p)]);
            const double sag = chord * chord / (8.0 * gm::WGS84_B);
            lift[at(p)] = std::max(lift[at(p)], sag);
            lift[at(q)] = std::max(lift[at(q)], sag);
        }
    }
    return lift;
}

// ----------------------------------------------------------------- polygons

namespace {

/// Closed rings without their closing points: ECEF points at height 0, and each ring's
/// first and end point number.
struct PolygonParts {
    std::vector<Vec3> flat;
    std::vector<Index> starts;
    std::vector<Index> ends;
};

PolygonParts polygon_parts(std::span<const double> lons, std::span<const double> lats,
                           std::span<const std::int64_t> starts) {
    PolygonParts parts;
    std::vector<std::uint8_t> keep(lons.size(), 1);
    for (std::size_t k = 0; k < starts.size(); ++k) {
        const Index end = k + 1 < starts.size() ? starts[k + 1] : static_cast<Index>(lons.size());
        keep[at(end - 1)] = 0;
        parts.starts.push_back(starts[k] - static_cast<Index>(k));
        parts.ends.push_back(end - static_cast<Index>(k + 1));
    }
    std::vector<double> lon;
    std::vector<double> lat;
    for (std::size_t i = 0; i < lons.size(); ++i) {
        if (keep[i]) {
            lon.push_back(lons[i]);
            lat.push_back(lats[i]);
        }
    }
    const double zero[1] = {0.0};
    parts.flat = gm::geodetic_to_ecef(lon, lat, zero);
    return parts;
}

} // namespace

PolygonMesh polygon_mesh(std::span<const double> lons_in, std::span<const double> lats_in,
                         std::span<const double> alts_in, std::span<const std::int64_t> starts_in,
                         const std::string& path, double step, std::optional<double> top) {
    Rings rings;
    rings.lons.assign(lons_in.begin(), lons_in.end());
    rings.lats.assign(lats_in.begin(), lats_in.end());
    rings.alts.resize(rings.lons.size());
    for (std::size_t i = 0; i < rings.alts.size(); ++i) {
        rings.alts[i] = alts_in.size() == 1 ? alts_in[0] : alts_in[i];
    }
    rings.starts.assign(starts_in.begin(), starts_in.end());
    double longest = step * gl::METRES_PER_DEGREE;
    if (path != "straight") {
        // Edges no longer than `step`, or longer for a very large polygon: its rough area
        // from the rings as given (in the gnomonic plane, where the grid's cells are).
        const PolygonParts rough = polygon_parts(rings.lons, rings.lats, rings.starts);
        const std::vector<XY> xy = local_plane(rough.flat);
        const std::vector<Tri> rough_triangles = triangulate(xy, rough.starts, rough.ends);
        std::vector<double> sizes = orientation(xy, rough_triangles);
        for (double& v : sizes) {
            v = std::abs(v);
        }
        const double area = 0.5 * py::sum(sizes) * (gm::WGS84_A * gm::WGS84_A);
        longest = std::max(longest, std::sqrt(4.0 * area / TARGET_TRIANGLES));
        gl::Densified d = gl::densify_path(rings.lons, rings.lats, rings.alts, rings.starts,
                                           longest / gl::METRES_PER_DEGREE, path);
        rings = {std::move(d.lons), std::move(d.lats), std::move(d.heights), std::move(d.starts)};
    }
    const std::size_t count = rings.lons.size();
    const std::size_t ring_count = rings.starts.size();
    // Without each ring's closing point for earcut; the rings keep it for outlines.
    std::vector<Index> ends(ring_count);
    std::vector<std::uint8_t> keep(count, 1);
    std::vector<Index> open_starts(ring_count);
    std::vector<Index> open_ends(ring_count);
    for (std::size_t k = 0; k < ring_count; ++k) {
        ends[k] = k + 1 < ring_count ? rings.starts[k + 1] : static_cast<Index>(count);
        keep[at(ends[k] - 1)] = 0;
        open_starts[k] = rings.starts[k] - static_cast<Index>(k);
        open_ends[k] = ends[k] - static_cast<Index>(k + 1);
    }
    PolygonMesh mesh;
    mesh.ring_points.assign(count, 0);
    std::vector<double> lon;
    std::vector<double> lat;
    std::vector<Level> levels;
    for (std::size_t i = 0; i < count; ++i) {
        if (keep[i]) {
            mesh.ring_points[i] = static_cast<Index>(lon.size());
            lon.push_back(rings.lons[i]);
            lat.push_back(rings.lats[i]);
            // Heights travel as (bottom, top) pairs for a prism, so both get the same splits.
            levels.push_back({rings.alts[i], top ? *top : 0.0});
        }
    }
    for (std::size_t k = 0; k < ring_count; ++k) {
        mesh.ring_points[at(ends[k] - 1)] = open_starts[k]; // the closing point is the first
    }
    const double zero[1] = {0.0};
    std::vector<Vec3> flat = gm::geodetic_to_ecef(lon, lat, zero);
    const Plane plane(flat);
    const std::vector<XY> xy = plane.project(flat);
    std::vector<Tri> triangles;
    const bool level =
        std::all_of(levels.begin(), levels.end(), [&](const Level& l) { return l == levels[0]; });
    if (path != "straight" && level) {
        // Grid cells with diagonals of `longest`; near the plane's centre a plane unit is a
        // radian, and further out the cells are smaller on the ground.
        const double cell = longest / std::sqrt(2.0) / gm::WGS84_A * GRID_MARGIN;
        GridTriangulation g = grid_triangulation(xy, open_starts, open_ends, cell);
        for (const Vec3& p : on_ellipsoid(plane.directions(g.grid))) {
            flat.push_back(p);
            levels.push_back(levels[0]);
        }
        triangles = std::move(g.triangles);
    } else {
        triangles = triangulate(xy, open_starts, open_ends);
    }
    std::vector<double> lift;
    if (path == "straight") {
        lift.assign(lon.size(), 0.0);
    } else {
        Refined r =
            refine(std::move(flat), std::move(levels), std::move(triangles), longest, plane);
        flat = std::move(r.flat);
        levels = std::move(r.levels);
        triangles = std::move(r.triangles);
        lift = edge_lift(flat, triangles);
        lon.clear();
        lat.clear();
        for (const gm::Geodetic& g : gm::ecef_to_geodetic(flat)) {
            lon.push_back(g.lon);
            lat.push_back(g.lat);
        }
    }
    std::vector<double> lifted(levels.size());
    for (std::size_t i = 0; i < levels.size(); ++i) {
        mesh.heights.push_back(levels[i][0]);
        lifted[i] = levels[i][0] + lift[i];
    }
    if (top) {
        std::vector<double> top_lifted(levels.size());
        for (std::size_t i = 0; i < levels.size(); ++i) {
            top_lifted[i] = levels[i][1] + lift[i];
        }
        mesh.top_points = gm::geodetic_to_ecef(lon, lat, top_lifted);
    }
    mesh.points = gm::geodetic_to_ecef(lon, lat, lifted);
    for (const Tri& t : triangles) {
        mesh.triangles.push_back({static_cast<std::uint32_t>(t[0]),
                                  static_cast<std::uint32_t>(t[1]),
                                  static_cast<std::uint32_t>(t[2])});
    }
    mesh.rings = std::move(rings);
    return mesh;
}

double triangle_area(std::span<const Vec3> points,
                     std::span<const globe_meshes::Triangle> triangles) {
    std::vector<double> areas(triangles.size());
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        const Vec3 a = points[triangles[t][0]];
        const Vec3 b = points[triangles[t][1]];
        const Vec3 c = points[triangles[t][2]];
        areas[t] = norm(cross(b - a, c - a));
    }
    return 0.5 * py::sum(areas);
}

} // namespace mapglobe::globe_polygons
