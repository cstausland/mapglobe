#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_polygons.hpp>
#include <mapglobe/core/globe_volumes.hpp>
#include <mapglobe/core/py.hpp>

#include <clipper2/clipper.engine.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>

namespace mapglobe::globe_volumes {

namespace gm = globe_math;
namespace gpoly = globe_polygons;
using globe_meshes::Triangle;

Axes turned(double heading, double pitch, double roll) {
    const double h = py::radians(heading);
    const double p = py::radians(pitch);
    const double r = py::radians(roll);
    Vec3 front = {std::sin(h), std::cos(h), 0.0};
    Vec3 right = {std::cos(h), -std::sin(h), 0.0};
    Vec3 up = {0.0, 0.0, 1.0};
    const Vec3 pitched_front = front * std::cos(p) + up * std::sin(p);
    up = up * std::cos(p) - front * std::sin(p);
    front = pitched_front;
    const Vec3 rolled_right = right * std::cos(r) - up * std::sin(r);
    up = up * std::cos(r) + right * std::sin(r);
    right = rolled_right;
    return {right, front, up};
}

Vec3 Frame::at(double x, double y, double z) const {
    return origin + right * x + front * y + up * z;
}

Vec3 Frame::direction(double x, double y, double z) const {
    return right * x + front * y + up * z;
}

Frame local_frame(double lon, double lat, double height, double heading, double pitch,
                  double roll) {
    const gm::Enu enu = gm::enu_axes(lon, lat);
    const Axes a = turned(heading, pitch, roll);
    const auto in_ecef = [&](Vec3 v) {
        return enu.east * v.x + enu.north * v.y + enu.up * v.z;
    };
    return {gm::geodetic_point(lon, lat, height), in_ecef(a.right), in_ecef(a.front),
            in_ecef(a.up)};
}

namespace {

/// The point at elevation phi and azimuth lambda (radians, the azimuth clockwise from the
/// front) on the ellipsoid of the frame's radii, in the frame's axes.
Vec3 on_ellipsoid(const std::array<double, 3>& radii, double phi, double lambda) {
    return {radii[0] * std::cos(phi) * std::sin(lambda),
            radii[1] * std::cos(phi) * std::cos(lambda), radii[2] * std::sin(phi)};
}

} // namespace

Surface ellipsoid_surface(const Frame& frame, const std::array<double, 3>& radii, int slices,
                          int stacks) {
    Surface out;
    const auto row = static_cast<std::uint32_t>(slices + 1);
    for (int i = 0; i <= stacks; ++i) {
        const double phi = py::radians(-90.0 + 180.0 * i / stacks);
        for (int j = 0; j <= slices; ++j) {
            const double lambda = py::radians(360.0 * j / slices);
            const Vec3 p = on_ellipsoid(radii, phi, lambda);
            out.points.push_back(frame.at(p.x, p.y, p.z));
            out.normals.push_back(gm::normalize(frame.direction(p.x / (radii[0] * radii[0]),
                                                                p.y / (radii[1] * radii[1]),
                                                                p.z / (radii[2] * radii[2]))));
        }
    }
    for (int i = 0; i < stacks; ++i) {
        for (int j = 0; j < slices; ++j) {
            const std::uint32_t a =
                static_cast<std::uint32_t>(i) * row + static_cast<std::uint32_t>(j);
            const std::uint32_t b = a + 1;
            const std::uint32_t c = a + row;
            const std::uint32_t d = c + 1;
            if (i > 0) { // the bottom row's lower corners are all the bottom point
                out.triangles.push_back({a, b, d});
            }
            if (i < stacks - 1) { // and the top row's upper corners the top point
                out.triangles.push_back({a, d, c});
            }
        }
    }
    return out;
}

std::vector<std::vector<Vec3>>
ellipsoid_rings(const Frame& frame, const std::array<double, 3>& radii, int rings, int meridians) {
    std::vector<std::vector<Vec3>> out;
    for (int i = 0; i < rings; ++i) {
        const double phi = py::radians(-90.0 + 180.0 * (i + 1) / (rings + 1));
        std::vector<Vec3> ring;
        for (int k = 0; k < RING_POINTS; ++k) {
            const Vec3 p = on_ellipsoid(radii, phi, py::radians(360.0 * k / RING_POINTS));
            ring.push_back(frame.at(p.x, p.y, p.z));
        }
        ring.push_back(ring.front());
        out.push_back(std::move(ring));
    }
    for (int j = 0; j < meridians; ++j) {
        const double lambda = py::radians(180.0 * j / meridians);
        std::vector<Vec3> ring;
        for (int k = 0; k < RING_POINTS; ++k) {
            const double theta = py::radians(360.0 * k / RING_POINTS);
            ring.push_back(frame.at(radii[0] * std::cos(theta) * std::sin(lambda),
                                    radii[1] * std::cos(theta) * std::cos(lambda),
                                    radii[2] * std::sin(theta)));
        }
        ring.push_back(ring.front());
        out.push_back(std::move(ring));
    }
    return out;
}

FlatEllipse seen_from_above(const std::array<double, 3>& radii, double heading, double pitch,
                            double roll) {
    // The ellipsoid is x' M x = 1 in east-north-up, M = sum of a a' / r^2 over its axes a;
    // seen from above, the shadow of it is the Schur complement of M's up part.
    const Axes a = turned(heading, pitch, roll);
    const Vec3 axes[3] = {a.right, a.front, a.up};
    double m[3][3] = {};
    for (int k = 0; k < 3; ++k) {
        const double w =
            1.0 / (radii[static_cast<std::size_t>(k)] * radii[static_cast<std::size_t>(k)]);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r][c] += w * axes[k][r] * axes[k][c];
            }
        }
    }
    const double s_ee = m[0][0] - m[0][2] * m[2][0] / m[2][2];
    const double s_en = m[0][1] - m[0][2] * m[2][1] / m[2][2];
    const double s_nn = m[1][1] - m[1][2] * m[2][1] / m[2][2];
    const double mean = 0.5 * (s_ee + s_nn);
    const double spread = std::hypot(0.5 * (s_ee - s_nn), s_en);
    const double small = mean - spread; // along the longer axis
    const double large = mean + spread;
    double east = 0.0;
    double north = 0.0;
    if (spread < 1e-12 * mean) { // a circle
        north = 1.0;
    } else if (std::abs(s_en) > 1e-12 * mean) {
        east = s_en;
        north = small - s_ee;
    } else {
        (s_ee <= s_nn ? east : north) = 1.0;
    }
    double azimuth = py::degrees(std::atan2(east, north));
    azimuth = std::fmod(azimuth + 360.0, 180.0);
    return {1.0 / std::sqrt(small), 1.0 / std::sqrt(large), azimuth};
}

// ----------------------------------------------------------------- cones

Frame frame_along(const Vec3& origin, const Vec3& direction, double roll) {
    const gm::Geodetic g = gm::point_to_geodetic(origin);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const Vec3 front = gm::normalize(direction);
    Vec3 right = cross(front, enu.up);
    right = norm(right) > 1e-12 ? right / norm(right) : enu.east;
    const Vec3 up = cross(right, front);
    const double r = py::radians(roll);
    return {origin, right * std::cos(r) - up * std::sin(r), front,
            up * std::cos(r) + right * std::sin(r)};
}

namespace {

constexpr double SAME = 1e-30;            // twice a triangle's area, squared, in directions:
                                          // none (where a sector's edge meets the zenith)
constexpr double CHART_UNITS = 1e12;      // the footprint's chart (radians) -> Clipper2's
constexpr double PLANE_UNITS = 6371000e3; // the gnomonic plane -> Clipper2's (millimetres)
constexpr int HALVINGS = 60;              // bisections of a direction's angle
constexpr int MAX_SPLITS = 16;            // halvings of a footprint's edge in its chart

/// Pieces of at most `step` degrees over `span` degrees.
int pieces(double span, double step) {
    return std::max(1, static_cast<int>(std::ceil(span / step - 1e-9)));
}

/// From a towards b (unit vectors) by the fraction s of the angle between them.
Vec3 slerp(Vec3 a, Vec3 b, double s) {
    const double w = std::atan2(norm(cross(a, b)), dot(a, b));
    if (w < 1e-15) {
        return a;
    }
    return (a * std::sin((1.0 - s) * w) + b * std::sin(s * w)) / std::sin(w);
}

double angle_between(Vec3 a, Vec3 b) {
    return std::atan2(norm(cross(a, b)), dot(a, b));
}

/// A sector's span of azimuths, clockwise (degrees; 360 all round).
double sector_span(const Cone& cone) {
    double span = std::fmod(cone.azimuths[1] - cone.azimuths[0], 360.0);
    if (span <= 0.0) {
        span += 360.0;
    }
    return span;
}

/// The direction at an azimuth and elevation (degrees) in a frame's axes.
Vec3 sector_direction(double azimuth, double elevation) {
    const double a = py::radians(azimuth);
    const double e = py::radians(elevation);
    return {std::cos(e) * std::sin(a), std::cos(e) * std::cos(a), std::sin(e)};
}

/// A stretch of a cone's edge: directions in its frame's axes (x right, y front, z up), and
/// the normals of its side there, pointing out.
struct Piece {
    std::vector<Vec3> d;
    std::vector<Vec3> n;
};

/// The directions a cone covers: its end as directions and triangles between them; its edge
/// as loops of pieces (each piece's last direction the next one's first, and the last
/// piece's the first one's); and the directions of the lines along its sides.
struct Spread {
    std::vector<Vec3> end;
    std::vector<Triangle> triangles;
    std::vector<std::vector<Piece>> loops;
    std::vector<Vec3> corners;
};

void add_triangle(Spread& s, std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    const Vec3 n = cross(s.end[b] - s.end[a], s.end[c] - s.end[a]);
    if (dot(n, n) > SAME) {
        s.triangles.push_back({a, b, c});
    }
}

/// A loop's directions in order, each once, and the first again at the end.
std::vector<Vec3> loop_directions(const std::vector<Piece>& loop) {
    std::vector<Vec3> out;
    for (const Piece& p : loop) {
        for (std::size_t j = out.empty() ? 0 : 1; j < p.d.size(); ++j) {
            out.push_back(p.d[j]);
        }
    }
    return out;
}

Spread sector_spread(const Cone& cone) {
    Spread s;
    const double from = cone.azimuths[0];
    const double span = sector_span(cone);
    const bool whole = span >= 360.0;
    const double low = cone.elevations[0];
    const double high = cone.elevations[1];
    const int cols = pieces(span, CONE_STEP);
    const int rows = pieces(high - low, CONE_STEP);
    const auto azimuth = [&](int j) {
        return from + span * j / cols;
    };
    const auto elevation = [&](int i) {
        return low + (high - low) * i / rows;
    };
    for (int i = 0; i <= rows; ++i) {
        for (int j = 0; j <= cols; ++j) {
            s.end.push_back(sector_direction(azimuth(j), elevation(i)));
        }
    }
    const auto row = static_cast<std::uint32_t>(cols + 1);
    for (int i = 0; i < rows; ++i) {
        for (int j = 0; j < cols; ++j) {
            const std::uint32_t a =
                static_cast<std::uint32_t>(i) * row + static_cast<std::uint32_t>(j);
            add_triangle(s, a, a + 1, a + row + 1);
            add_triangle(s, a, a + row + 1, a + row);
        }
    }
    // The sides along constant elevation (none at the zenith or the nadir), out away from the
    // sector, and along constant azimuth
    const auto along_elevation = [&](double e, bool forward, double out) {
        Piece p;
        const double er = py::radians(e);
        for (int k = 0; k <= cols; ++k) {
            const double a = azimuth(forward ? k : cols - k);
            const double ar = py::radians(a);
            p.d.push_back(sector_direction(a, e));
            p.n.push_back(
                Vec3{-std::sin(er) * std::sin(ar), -std::sin(er) * std::cos(ar), std::cos(er)} *
                out);
        }
        return p;
    };
    const auto along_azimuth = [&](double a, bool upwards, double out) {
        Piece p;
        const double ar = py::radians(a);
        for (int k = 0; k <= rows; ++k) {
            p.d.push_back(sector_direction(a, elevation(upwards ? k : rows - k)));
            p.n.push_back(Vec3{std::cos(ar), -std::sin(ar), 0.0} * out);
        }
        return p;
    };
    const bool bottom = low > -90.0;
    const bool top = high < 90.0;
    if (whole) {
        if (bottom) {
            s.loops.push_back({along_elevation(low, true, -1.0)});
        }
        if (top) {
            s.loops.push_back({along_elevation(high, true, 1.0)});
        }
        return s;
    }
    std::vector<Piece> loop;
    if (bottom) {
        loop.push_back(along_elevation(low, true, -1.0));
    }
    loop.push_back(along_azimuth(from + span, true, 1.0));
    if (top) {
        loop.push_back(along_elevation(high, false, 1.0));
    }
    loop.push_back(along_azimuth(from, false, -1.0));
    s.loops.push_back(std::move(loop));
    for (const Vec3& c : {sector_direction(from, low), sector_direction(from + span, low),
                          sector_direction(from + span, high), sector_direction(from, high)}) {
        const bool again = std::any_of(s.corners.begin(), s.corners.end(),
                                       [&](const Vec3& o) { return norm(o - c) < 1e-9; });
        if (!again) {
            s.corners.push_back(c);
        }
    }
    return s;
}

/// A circle's, an ellipse's or a rectangle's directions: its edge round the front, and its
/// end in rings from the front out to the edge.
Spread round_spread(const Cone& cone, int side_lines) {
    Spread s;
    const int n = CONE_POINTS;
    const double two_pi = 2.0 * std::numbers::pi;
    Piece piece;
    if (cone.shape == "circle") {
        const double a = py::radians(cone.half_angles[0]);
        for (int j = 0; j <= n; ++j) {
            const double t = two_pi * (j % n) / n;
            piece.d.push_back({std::sin(a) * std::cos(t), std::cos(a), std::sin(a) * std::sin(t)});
            piece.n.push_back({std::cos(a) * std::cos(t), -std::sin(a), std::cos(a) * std::sin(t)});
        }
        s.loops.push_back({piece});
    } else if (cone.shape == "ellipse") {
        const double across = std::tan(py::radians(cone.half_angles[0]));
        const double up = std::tan(py::radians(cone.half_angles[1]));
        for (int j = 0; j <= n; ++j) {
            const double t = two_pi * (j % n) / n;
            piece.d.push_back(gm::normalize({across * std::cos(t), 1.0, up * std::sin(t)}));
            piece.n.push_back(gm::normalize({std::cos(t) / across, -1.0, std::sin(t) / up}));
        }
        s.loops.push_back({piece});
    } else { // a rectangle: four sides, each flat
        const double x = std::tan(py::radians(cone.half_angles[0]));
        const double z = std::tan(py::radians(cone.half_angles[1]));
        const Vec3 corner[4] = {{x, 1.0, -z}, {x, 1.0, z}, {-x, 1.0, z}, {-x, 1.0, -z}};
        const Vec3 out[4] = {{1.0, -x, 0.0}, {0.0, -z, 1.0}, {-1.0, -x, 0.0}, {0.0, -z, -1.0}};
        std::vector<Piece> loop;
        const int m = n / 4;
        for (int side = 0; side < 4; ++side) {
            Piece p;
            const Vec3 a = corner[side];
            const Vec3 b = corner[(side + 1) % 4];
            for (int k = 0; k <= m; ++k) {
                p.d.push_back(gm::normalize(a + (b - a) * (static_cast<double>(k) / m)));
                p.n.push_back(gm::normalize(out[side]));
            }
            loop.push_back(std::move(p));
            s.corners.push_back(gm::normalize(a));
        }
        s.loops.push_back(std::move(loop));
    }
    std::vector<Vec3> edge = loop_directions(s.loops[0]);
    edge.pop_back(); // the first again
    const auto count = static_cast<std::uint32_t>(edge.size());
    if (cone.shape != "rectangle") {
        for (int k = 0; k < side_lines; ++k) {
            s.corners.push_back(edge[edge.size() * static_cast<std::size_t>(k) /
                                     static_cast<std::size_t>(side_lines)]);
        }
    }
    const Vec3 front = {0.0, 1.0, 0.0};
    double widest = 0.0;
    for (const Vec3& d : edge) {
        widest = std::max(widest, angle_between(front, d));
    }
    const int rings = std::min(64, pieces(py::degrees(widest), CONE_STEP));
    s.end.push_back(front);
    for (int k = 1; k <= rings; ++k) {
        for (const Vec3& d : edge) {
            s.end.push_back(slerp(front, d, static_cast<double>(k) / rings));
        }
    }
    const auto at = [&](int ring, std::uint32_t j) {
        return 1 + static_cast<std::uint32_t>(ring - 1) * count + j % count;
    };
    for (std::uint32_t j = 0; j < count; ++j) {
        add_triangle(s, 0, at(1, j), at(1, j + 1));
        for (int k = 1; k < rings; ++k) {
            add_triangle(s, at(k, j), at(k + 1, j), at(k + 1, j + 1));
            add_triangle(s, at(k, j), at(k + 1, j + 1), at(k, j + 1));
        }
    }
    return s;
}

Spread spread_of(const Cone& cone, int side_lines) {
    check_cone(cone);
    return cone.shape == "sector" ? sector_spread(cone) : round_spread(cone, side_lines);
}

/// The direction (in the frame's axes, unit) is one the cone covers.
bool covers(const Cone& cone, Vec3 v) {
    if (cone.shape == "circle") {
        return v.y >= std::cos(py::radians(cone.half_angles[0]));
    }
    if (cone.shape == "ellipse" || cone.shape == "rectangle") {
        if (v.y <= 0.0) {
            return false;
        }
        const double x = v.x / (v.y * std::tan(py::radians(cone.half_angles[0])));
        const double z = v.z / (v.y * std::tan(py::radians(cone.half_angles[1])));
        return cone.shape == "ellipse" ? x * x + z * z <= 1.0
                                       : std::abs(x) <= 1.0 && std::abs(z) <= 1.0;
    }
    const double elevation = py::degrees(std::asin(std::clamp(v.z, -1.0, 1.0)));
    if (elevation < cone.elevations[0] || elevation > cone.elevations[1]) {
        return false;
    }
    const double span = sector_span(cone);
    const double azimuth = py::degrees(std::atan2(v.x, v.y));
    return span >= 360.0 || std::fmod(azimuth - cone.azimuths[0] + 720.0, 360.0) <= span;
}

/// An azimuthal equidistant chart of directions about `centre` (unit): a direction at angle
/// theta from it is theta radians from the chart's middle. Only the direction opposite the
/// centre has no place (it would be the whole circle of radius pi).
struct Chart {
    Vec3 centre;
    Vec3 e1;
    Vec3 e2;

    explicit Chart(Vec3 c) : centre(c) {
        e1 = gm::normalize(
            cross(c, std::abs(c.x) < 0.9 ? Vec3{1.0, 0.0, 0.0} : Vec3{0.0, 1.0, 0.0}));
        e2 = cross(c, e1);
    }
    std::pair<double, double> place(Vec3 d) const {
        const double x = dot(d, e1);
        const double y = dot(d, e2);
        const double r = std::hypot(x, y);
        if (r == 0.0) {
            return {0.0, 0.0};
        }
        const double theta = std::atan2(r, dot(d, centre));
        return {theta * x / r, theta * y / r};
    }
    Vec3 direction(double x, double y) const {
        const double theta = std::hypot(x, y);
        if (theta == 0.0) {
            return centre;
        }
        return centre * std::cos(theta) + (e1 * (x / theta) + e2 * (y / theta)) * std::sin(theta);
    }
    Clipper2Lib::Point64 point(Vec3 d) const {
        const auto [x, y] = place(d);
        return {std::llround(x * CHART_UNITS), std::llround(y * CHART_UNITS)};
    }
};

/// The chart points from a towards b (not a itself), halved until each step is at most
/// FOOTPRINT_STEP degrees in the chart.
void chart_edge(const Chart& chart, Vec3 a, Vec3 b, int splits, Clipper2Lib::Path64& out) {
    const auto [ax, ay] = chart.place(a);
    const auto [bx, by] = chart.place(b);
    if (splits < MAX_SPLITS && std::hypot(bx - ax, by - ay) > py::radians(FOOTPRINT_STEP)) {
        const Vec3 middle = slerp(a, b, 0.5);
        chart_edge(chart, a, middle, splits + 1, out);
        chart_edge(chart, middle, b, splits + 1, out);
        return;
    }
    out.push_back(chart.point(b));
}

} // namespace

void check_cone(const Cone& cone) {
    if (std::find_if(std::begin(CONE_SHAPES), std::end(CONE_SHAPES), [&](const char* name) {
            return cone.shape == name;
        }) == std::end(CONE_SHAPES)) {
        throw std::invalid_argument("a cone's shape must be circle, ellipse, rectangle or sector");
    }
    if (!std::isfinite(cone.range) || cone.range <= 0.0 || !std::isfinite(cone.min_range) ||
        cone.min_range < 0.0 || cone.min_range >= cone.range) {
        throw std::invalid_argument("a cone's range must be above 0, and its minimum range from 0 "
                                    "to below the range");
    }
    const auto within = [](double angle, double top) {
        return std::isfinite(angle) && angle > 0.0 && angle < top;
    };
    if (cone.shape == "circle" && !within(cone.half_angles[0], 180.0)) {
        throw std::invalid_argument("a circle's half-angle must be above 0 and below 180 degrees");
    }
    if ((cone.shape == "ellipse" || cone.shape == "rectangle") &&
        (!within(cone.half_angles[0], 90.0) || !within(cone.half_angles[1], 90.0))) {
        throw std::invalid_argument(
            "an ellipse's or a rectangle's half-angles must be above 0 and below 90 degrees");
    }
    if (cone.shape == "sector" &&
        (!std::isfinite(cone.azimuths[0]) || !std::isfinite(cone.azimuths[1]) ||
         !std::isfinite(cone.elevations[0]) || !std::isfinite(cone.elevations[1]) ||
         cone.elevations[0] < -90.0 || cone.elevations[1] > 90.0 ||
         cone.elevations[0] >= cone.elevations[1])) {
        throw std::invalid_argument("a sector's azimuths must be numbers, and its elevations "
                                    "from -90 to 90 degrees, the first below the second");
    }
}

Surface cone_surface(const Frame& apex, const Cone& cone) {
    const Spread s = spread_of(cone, 0);
    Surface out;
    const auto world = [&](Vec3 v) {
        return apex.direction(v.x, v.y, v.z);
    };
    const auto add_end = [&](double distance, double outwards) {
        const auto first = static_cast<std::uint32_t>(out.points.size());
        for (const Vec3& d : s.end) {
            const Vec3 w = world(d);
            out.points.push_back(apex.origin + w * distance);
            out.normals.push_back(w * outwards);
        }
        for (const Triangle& t : s.triangles) {
            out.triangles.push_back({first + t[0], first + t[1], first + t[2]});
        }
    };
    add_end(cone.range, 1.0);
    if (cone.min_range > 0.0) {
        add_end(cone.min_range, -1.0);
    }
    for (const std::vector<Piece>& loop : s.loops) {
        for (const Piece& p : loop) {
            const auto first = static_cast<std::uint32_t>(out.points.size());
            for (std::size_t j = 0; j < p.d.size(); ++j) {
                const Vec3 w = world(p.d[j]);
                const Vec3 n = world(p.n[j]);
                out.points.push_back(apex.origin + w * cone.min_range);
                out.normals.push_back(n);
                out.points.push_back(apex.origin + w * cone.range);
                out.normals.push_back(n);
            }
            for (std::size_t j = 0; j + 1 < p.d.size(); ++j) {
                const std::uint32_t near = first + 2 * static_cast<std::uint32_t>(j);
                if (cone.min_range > 0.0) { // else the near points are all the apex
                    out.triangles.push_back({near, near + 2, near + 3});
                }
                out.triangles.push_back({near, near + 3, near + 1});
            }
        }
    }
    return out;
}

std::vector<std::vector<Vec3>> cone_edges(const Frame& apex, const Cone& cone, int side_lines) {
    const Spread s = spread_of(cone, side_lines);
    std::vector<std::vector<Vec3>> out;
    const auto at = [&](Vec3 v, double distance) {
        return apex.at(v.x * distance, v.y * distance, v.z * distance);
    };
    for (const double distance : {cone.range, cone.min_range}) {
        if (distance <= 0.0) {
            continue;
        }
        for (const std::vector<Piece>& loop : s.loops) {
            std::vector<Vec3> line;
            for (const Vec3& d : loop_directions(loop)) {
                line.push_back(at(d, distance));
            }
            out.push_back(std::move(line));
        }
    }
    for (const Vec3& c : s.corners) {
        out.push_back({at(c, cone.min_range), at(c, cone.range)});
    }
    return out;
}

std::vector<std::vector<Vec3>> cone_footprint(const Frame& apex, const Cone& cone, double level) {
    const Spread s = spread_of(cone, 0);
    const Vec3 o = apex.origin;
    const double ra = gm::WGS84_A + level;
    const double rb = gm::WGS84_B + level;
    if ((o.x * o.x + o.y * o.y) / (ra * ra) + o.z * o.z / (rb * rb) <= 1.0 + 1e-10) {
        return {}; // not above the surface
    }
    const auto hit = [&](Vec3 d) {
        return gm::ray_ellipsoid(o, d, level);
    };
    const gm::Geodetic g = gm::point_to_geodetic(o);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const Vec3 nadir = -enu.up;
    const double straight_down = hit(nadir);
    if (straight_down < 0.0 || straight_down > cone.range) {
        return {};
    }

    // What the range reaches, out to the horizon, and what the minimum range leaves out: in
    // each direction round the nadir, the last angle from it that meets the surface (the
    // distance grows with the angle), within the range, and within the minimum range
    const int count = pieces(360.0, FOOTPRINT_STEP);
    const bool holed = cone.min_range > straight_down;
    std::vector<Vec3> outer;
    std::vector<Vec3> inner;
    for (int k = 0; k < count; ++k) {
        const double phi = 2.0 * std::numbers::pi * k / count;
        const Vec3 side = enu.east * std::cos(phi) + enu.north * std::sin(phi);
        const auto toward = [&](double theta) {
            return nadir * std::cos(theta) + side * std::sin(theta);
        };
        const auto last = [&](double top, auto&& meets) {
            double low = 0.0;
            double high = top;
            for (int i = 0; i < HALVINGS; ++i) {
                const double middle = 0.5 * (low + high);
                (meets(hit(toward(middle))) ? low : high) = middle;
            }
            return low;
        };
        const double horizon =
            last(0.5 * std::numbers::pi, [](double t) { return t > 0.0; }); // level: none
        const auto within = [&](double distance, double top) {
            const double t = hit(toward(top));
            if (t > 0.0 && t <= distance) {
                return top;
            }
            return last(top, [&](double u) { return u > 0.0 && u <= distance; });
        };
        const double far = within(cone.range, horizon);
        outer.push_back(toward(far));
        if (holed) {
            inner.push_back(toward(within(cone.min_range, far)));
        }
    }

    // The cone's directions in a chart about (near) the nadir, its middle opposite a
    // direction away from the cone's edge (above: the zenith, or one 30 degrees from it), so
    // that the edge has a place in it; the whole circle round the chart when that direction
    // is in the cone. Then what is in the cone and in reach, even-odd.
    std::vector<std::vector<Vec3>> edges;
    for (const std::vector<Piece>& loop : s.loops) {
        std::vector<Vec3> line;
        for (const Vec3& d : loop_directions(loop)) {
            line.push_back(apex.direction(d.x, d.y, d.z));
        }
        edges.push_back(std::move(line));
    }
    Vec3 away = enu.up;
    double clearance = -1.0;
    for (int c = 0; c <= 8; ++c) {
        const double psi = 2.0 * std::numbers::pi * c / 8;
        const Vec3 candidate = c == 0 ? enu.up
                                      : enu.up * std::cos(py::radians(30.0)) +
                                            (enu.east * std::cos(psi) + enu.north * std::sin(psi)) *
                                                std::sin(py::radians(30.0));
        double nearest = std::numbers::pi;
        for (const std::vector<Vec3>& line : edges) {
            for (const Vec3& d : line) {
                nearest = std::min(nearest, angle_between(candidate, d));
            }
        }
        if (nearest > clearance) {
            clearance = nearest;
            away = candidate;
        }
    }
    const Chart chart(-away);
    Clipper2Lib::Paths64 subject;
    for (const std::vector<Vec3>& line : edges) {
        Clipper2Lib::Path64 path = {chart.point(line.front())};
        for (std::size_t j = 1; j < line.size(); ++j) {
            chart_edge(chart, line[j - 1], line[j], 0, path);
        }
        subject.push_back(std::move(path));
    }
    if (covers(cone, {dot(away, apex.right), dot(away, apex.front), dot(away, apex.up)})) {
        // between the cone's edge and that direction, beyond what is in reach
        const double radius = std::numbers::pi - 0.5 * std::min(clearance, 0.1);
        Clipper2Lib::Path64 round;
        for (int k = 0; k < count; ++k) {
            const double phi = 2.0 * std::numbers::pi * k / count;
            round.emplace_back(std::llround(radius * std::cos(phi) * CHART_UNITS),
                               std::llround(radius * std::sin(phi) * CHART_UNITS));
        }
        subject.push_back(std::move(round));
    }
    Clipper2Lib::Paths64 reach;
    for (const std::vector<Vec3>* line : {&outer, &inner}) {
        if (!line->empty()) {
            Clipper2Lib::Path64 path;
            for (const Vec3& d : *line) {
                path.push_back(chart.point(d));
            }
            reach.push_back(std::move(path));
        }
    }
    Clipper2Lib::Clipper64 clipper;
    clipper.AddSubject(subject);
    clipper.AddClip(reach);
    Clipper2Lib::Paths64 found;
    clipper.Execute(Clipper2Lib::ClipType::Intersection, Clipper2Lib::FillRule::EvenOdd, found);

    // Back to directions, and where each meets the surface (one at the horizon a little
    // towards the nadir, should it just miss)
    std::vector<std::vector<Vec3>> out;
    for (const Clipper2Lib::Path64& path : found) {
        std::vector<Vec3> ring;
        for (const Clipper2Lib::Point64& q : path) {
            Vec3 d = chart.direction(static_cast<double>(q.x) / CHART_UNITS,
                                     static_cast<double>(q.y) / CHART_UNITS);
            double t = hit(d);
            for (double nudge = 1e-9; t < 0.0 && nudge < 1e-2; nudge *= 2.0) {
                d = gm::normalize(d + nadir * nudge);
                t = hit(d);
            }
            if (t > 0.0) {
                ring.push_back(o + d * t);
            }
        }
        if (ring.size() >= 3) {
            ring.push_back(ring.front());
            out.push_back(std::move(ring));
        }
    }
    return out;
}

std::vector<std::vector<Vec3>> outline_from_above(const Surface& surface) {
    if (surface.triangles.empty()) {
        return {};
    }
    std::vector<Vec3> ground;
    ground.reserve(surface.points.size());
    for (const gm::Geodetic& g : gm::ecef_to_geodetic(surface.points)) {
        ground.push_back(gm::geodetic_point(g.lon, g.lat, 0.0));
    }
    std::optional<gpoly::Plane> plane;
    try {
        plane.emplace(ground);
    } catch (const std::invalid_argument&) {
        return {};
    }
    const std::vector<gpoly::XY> xy = plane->project(ground);
    const auto point = [&](std::uint32_t i) {
        return Clipper2Lib::Point64(std::llround(xy[i][0] * PLANE_UNITS),
                                    std::llround(xy[i][1] * PLANE_UNITS));
    };
    // Each triangle's shadow turned the same way round, so that NonZero joins them all
    Clipper2Lib::Paths64 subject;
    for (const Triangle& t : surface.triangles) {
        Clipper2Lib::Point64 a = point(t[0]);
        Clipper2Lib::Point64 b = point(t[1]);
        Clipper2Lib::Point64 c = point(t[2]);
        const double area = static_cast<double>(b.x - a.x) * static_cast<double>(c.y - a.y) -
                            static_cast<double>(b.y - a.y) * static_cast<double>(c.x - a.x);
        if (area == 0.0) {
            continue;
        }
        if (area < 0.0) {
            std::swap(b, c);
        }
        subject.push_back({a, b, c});
    }
    Clipper2Lib::Clipper64 clipper;
    clipper.AddSubject(subject);
    Clipper2Lib::Paths64 joined;
    clipper.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::NonZero, joined);
    std::vector<std::vector<Vec3>> out;
    for (const Clipper2Lib::Path64& path : joined) {
        if (path.size() < 3) {
            continue;
        }
        std::vector<gpoly::XY> q;
        for (const Clipper2Lib::Point64& p : path) {
            q.push_back(
                {static_cast<double>(p.x) / PLANE_UNITS, static_cast<double>(p.y) / PLANE_UNITS});
        }
        std::vector<Vec3> ring = gpoly::on_ellipsoid(plane->directions(q));
        ring.push_back(ring.front());
        out.push_back(std::move(ring));
    }
    return out;
}

} // namespace mapglobe::globe_volumes
