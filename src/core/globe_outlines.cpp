#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_outlines.hpp>
#include <mapglobe/core/globe_polygons.hpp>
#include <mapglobe/core/py.hpp>

#include <clipper2/clipper.engine.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace mapglobe::globe_outlines {

namespace gl = globe_lines;
namespace gm = globe_math;
namespace gpoly = globe_polygons;

namespace {

constexpr double TINY_TURN = 1e-9;          // degrees: a corner that is no corner
constexpr double SAME_POINT = 1e-3;         // metres: a path's points closer are one
constexpr double PLANE_UNITS = 6371000.0e3; // gnomonic plane units -> Clipper2's integers
                                            // (millimetres on the ground at the centre)

void check_centre(double lon, double lat) {
    if (!std::isfinite(lon) || !std::isfinite(lat) || lat < -90.0 || lat > 90.0) {
        throw std::invalid_argument("an outline's centre must be a longitude and a latitude "
                                    "(-90 to 90)");
    }
}

void check_above_zero(double value, const char* name) {
    if (!std::isfinite(value) || value <= 0.0) {
        throw std::invalid_argument(std::string(name) + " must be above 0");
    }
}

/// Pieces of at most `step` degrees over `span` degrees.
int pieces(double span, double step) {
    check_above_zero(step, "step");
    return std::max(1, static_cast<int>(std::ceil(span / step - 1e-9)));
}

GeoPoint at(double lon, double lat, double azimuth, double distance, double alt) {
    const gl::LonLat p = gl::wgs84_forward(lon, lat, azimuth, distance);
    return {p.lon, p.lat, alt};
}

void close(Ring& ring) {
    if (!ring.empty()) {
        ring.push_back(ring.front());
    }
}

/// Points round (lon, lat) at `distance`, from `from` clockwise over `span` degrees in n
/// pieces; the last point left out when `whole`.
void arc(Ring& ring, double lon, double lat, double distance, double from, double span, int n,
         double alt, bool whole) {
    for (int k = 0; k <= n - (whole ? 1 : 0); ++k) {
        ring.push_back(at(lon, lat, from + span * k / n, distance, alt));
    }
}

/// A side point of a corridor: where it is, and its height.
struct Point {
    double lon = 0.0;
    double lat = 0.0;
    double height = 0.0;
};

/// The band of one path (the module's comment, steps 1 and 2): the left side forward, the
/// end, the right side back, the start. Not closed.
std::vector<Point> band(const Ring& given, double half, const std::string& corners,
                        const std::string& rule) {
    Ring path;
    for (const GeoPoint& p : given) {
        if (path.empty() ||
            gl::wgs84_inverse(path.back()[0], path.back()[1], p[0], p[1]).distance > SAME_POINT) {
            path.push_back(p);
        }
    }
    if (path.size() < 2) {
        return {};
    }
    struct Segment {
        std::vector<Point> centre;
        std::vector<Point> left;
        std::vector<Point> right;
        double start_azimuth = 0.0; // at its first point
        double end_azimuth = 0.0;   // at its last point
    };
    std::vector<Segment> segments;
    for (std::size_t s = 0; s + 1 < path.size(); ++s) {
        const double lons[2] = {path[s][0], path[s + 1][0]};
        const double lats[2] = {path[s][1], path[s + 1][1]};
        const double heights[2] = {path[s][2], path[s + 1][2]};
        const std::int64_t starts[1] = {0};
        const gl::Densified d = gl::densify_path(lons, lats, heights, starts, PATH_STEP, rule);
        Segment seg;
        const std::size_t m = d.lons.size();
        for (std::size_t j = 0; j < m; ++j) {
            const double azimuth =
                j + 1 < m
                    ? gl::wgs84_inverse(d.lons[j], d.lats[j], d.lons[j + 1], d.lats[j + 1]).azimuth
                    : gl::wgs84_inverse(d.lons[j], d.lats[j], d.lons[j - 1], d.lats[j - 1])
                              .azimuth +
                          180.0;
            if (j == 0) {
                seg.start_azimuth = azimuth;
            }
            seg.end_azimuth = azimuth;
            const GeoPoint left = at(d.lons[j], d.lats[j], azimuth - 90.0, half, d.heights[j]);
            const GeoPoint right = at(d.lons[j], d.lats[j], azimuth + 90.0, half, d.heights[j]);
            seg.centre.push_back({d.lons[j], d.lats[j], d.heights[j]});
            seg.left.push_back({left[0], left[1], left[2]});
            seg.right.push_back({right[0], right[1], right[2]});
        }
        segments.push_back(std::move(seg));
    }
    std::vector<Point> out;
    // The corner between segments s - 1 and s, on one side (left: walked forward; right:
    // walked back). The side outside the turn is joined as `corners` says; the inner side
    // runs through the corner, which leaves a loop that the union fills.
    const auto join = [&](std::size_t s, bool left) {
        const Point& corner = segments[s].centre.front();
        const double in = segments[s - 1].end_azimuth;
        const double out_azimuth = segments[s].start_azimuth;
        const double turn = gl::wrap_difference(out_azimuth - in); // > 0: to the right
        if (std::abs(turn) <= TINY_TURN) {
            return;
        }
        const bool outer = left ? turn > 0.0 : turn < 0.0;
        if (!outer) {
            out.push_back(corner);
            return;
        }
        const double span = std::abs(turn);
        // Clockwise from where the side walked comes in
        const double from = left ? in - 90.0 : out_azimuth + 90.0;
        if (corners == "round") {
            const int n = pieces(span, CORNER_STEP);
            for (int k = 1; k < n; ++k) {
                const GeoPoint p =
                    at(corner.lon, corner.lat, from + span * k / n, half, corner.height);
                out.push_back({p[0], p[1], p[2]});
            }
        } else if (corners == "mitre") {
            const double reach = 1.0 / std::cos(py::radians(0.5 * span));
            if (reach <= MITRE_LIMIT) {
                const GeoPoint p =
                    at(corner.lon, corner.lat, from + 0.5 * span, half * reach, corner.height);
                out.push_back({p[0], p[1], p[2]});
            }
        }
    };
    for (std::size_t s = 0; s < segments.size(); ++s) {
        if (s > 0) {
            join(s, true);
        }
        out.insert(out.end(), segments[s].left.begin(), segments[s].left.end());
    }
    out.push_back(segments.back().centre.back()); // square across the end
    for (std::size_t s = segments.size(); s-- > 0;) {
        out.insert(out.end(), segments[s].right.rbegin(), segments[s].right.rend());
        if (s > 0) {
            join(s, false);
        }
    }
    out.push_back(segments.front().centre.front()); // and across the start
    std::vector<Point> kept;
    for (const Point& p : out) {
        if (kept.empty() || p.lon != kept.back().lon || p.lat != kept.back().lat) {
            kept.push_back(p);
        }
    }
    return kept;
}

} // namespace

Ring circle(double lon, double lat, double radius, double alt, double step) {
    check_centre(lon, lat);
    check_above_zero(radius, "radius");
    const int n = std::max(MIN_POINTS, pieces(360.0, step));
    Ring ring;
    arc(ring, lon, lat, radius, 0.0, 360.0, n, alt, true);
    close(ring);
    return ring;
}

Ring ellipse(double lon, double lat, double semi_major, double semi_minor, double azimuth,
             double alt, double step) {
    check_centre(lon, lat);
    check_above_zero(semi_major, "semi_major");
    check_above_zero(semi_minor, "semi_minor");
    if (!std::isfinite(azimuth)) {
        throw std::invalid_argument("an ellipse's azimuth must be a number");
    }
    const int n = std::max(MIN_POINTS, pieces(360.0, step));
    const double s = std::sin(py::radians(azimuth));
    const double c = std::cos(py::radians(azimuth));
    Ring ring;
    for (int k = 0; k < n; ++k) {
        const double t = py::radians(360.0 * k / n);
        const double along = semi_major * std::cos(t);  // along the first axis
        const double across = semi_minor * std::sin(t); // 90 degrees clockwise from it
        const double east = along * s + across * c;
        const double north = along * c - across * s;
        ring.push_back(
            at(lon, lat, py::degrees(std::atan2(east, north)), std::hypot(east, north), alt));
    }
    close(ring);
    return ring;
}

Ring sector(double lon, double lat, double radius, double from_azimuth, double to_azimuth,
            double inner_radius, double alt, double step) {
    check_centre(lon, lat);
    check_above_zero(radius, "radius");
    if (!std::isfinite(from_azimuth) || !std::isfinite(to_azimuth)) {
        throw std::invalid_argument("a sector's azimuths must be numbers");
    }
    if (!std::isfinite(inner_radius) || inner_radius < 0.0 || inner_radius >= radius) {
        throw std::invalid_argument("a sector's inner radius must be 0 or more, and less than "
                                    "its radius");
    }
    double span = std::fmod(to_azimuth - from_azimuth, 360.0);
    if (span <= 0.0) {
        span += 360.0;
    }
    if (span >= 360.0 - 1e-9) {
        if (inner_radius > 0.0) {
            throw std::invalid_argument("a whole sector with an inner radius is a ring with a "
                                        "hole: use annulus");
        }
        return circle(lon, lat, radius, alt, step);
    }
    const int n = std::max(2, pieces(span, step));
    Ring ring;
    if (inner_radius == 0.0) {
        ring.push_back({lon, lat, alt});
        arc(ring, lon, lat, radius, from_azimuth, span, n, alt, false);
    } else {
        arc(ring, lon, lat, radius, from_azimuth, span, n, alt, false);
        Ring inner;
        arc(inner, lon, lat, inner_radius, from_azimuth, span, n, alt, false);
        ring.insert(ring.end(), inner.rbegin(), inner.rend());
    }
    close(ring);
    return ring;
}

std::vector<Ring> annulus(double lon, double lat, double radius, double inner_radius, double alt,
                          double step) {
    check_above_zero(inner_radius, "inner_radius");
    if (inner_radius >= radius) {
        throw std::invalid_argument("an annulus' inner radius must be less than its radius");
    }
    Ring inner = circle(lon, lat, inner_radius, alt, step);
    std::reverse(inner.begin(), inner.end());
    return {circle(lon, lat, radius, alt, step), std::move(inner)};
}

std::vector<Ring> corridor(std::span<const Ring> paths, double width, const std::string& corners,
                           const std::string& path) {
    check_above_zero(width, "a corridor's width");
    if (std::find(std::begin(CORNERS), std::end(CORNERS), corners) == std::end(CORNERS)) {
        throw std::invalid_argument("corners must be round, mitre or bevel");
    }
    if (path == "straight" ||
        std::find(std::begin(gl::PATHS), std::end(gl::PATHS), path) == std::end(gl::PATHS)) {
        throw std::invalid_argument("a corridor's path must be geodesic, rhumb or lonlat");
    }
    // Step 3: the bands in one plane, the points numbered from 1 (Clipper2's z) so that
    // each one kept is found again, exactly; 0 is "not known".
    std::vector<Point> points(1);
    std::vector<std::size_t> band_starts;
    for (const Ring& p : paths) {
        std::vector<Point> b = band(p, 0.5 * width, corners, path);
        if (b.size() >= 3) {
            band_starts.push_back(points.size());
            points.insert(points.end(), b.begin(), b.end());
        }
    }
    if (band_starts.empty()) {
        return {};
    }
    band_starts.push_back(points.size());
    std::vector<double> lons;
    std::vector<double> lats;
    for (std::size_t i = 1; i < points.size(); ++i) {
        lons.push_back(points[i].lon);
        lats.push_back(points[i].lat);
    }
    const double zero[1] = {0.0};
    const std::vector<Vec3> ecef = gm::geodetic_to_ecef(lons, lats, zero);
    const gpoly::Plane plane(ecef); // throws for a corridor reaching too far
    const std::vector<gpoly::XY> xy = plane.project(ecef);
    Clipper2Lib::Paths64 subject;
    for (std::size_t b = 0; b + 1 < band_starts.size(); ++b) {
        Clipper2Lib::Path64 ring;
        for (std::size_t i = band_starts[b]; i < band_starts[b + 1]; ++i) {
            const gpoly::XY& q = xy[i - 1];
            ring.emplace_back(std::llround(q[0] * PLANE_UNITS), std::llround(q[1] * PLANE_UNITS),
                              static_cast<std::int64_t>(i));
        }
        subject.push_back(std::move(ring));
    }
    const auto known = [&](std::int64_t z) {
        return z > 0 && static_cast<std::size_t>(z) < points.size();
    };
    // Where a plane point lies on the ellipsoid
    const auto unplaced = [&](double x, double y) {
        const gpoly::XY q[1] = {{x / PLANE_UNITS, y / PLANE_UNITS}};
        const std::vector<Vec3> on = gpoly::on_ellipsoid(plane.directions(q));
        const gm::Geodetic g = gm::point_to_geodetic(on[0]);
        return Point{g.lon, g.lat, 0.0};
    };
    Clipper2Lib::Clipper64 clipper;
    clipper.SetZCallback([&](const Clipper2Lib::Point64& bottom, const Clipper2Lib::Point64& top,
                             const Clipper2Lib::Point64& other_bottom,
                             const Clipper2Lib::Point64& other_top,
                             Clipper2Lib::Point64& at_cross) {
        const bool first = known(bottom.z) && known(top.z);
        const Clipper2Lib::Point64& a = first ? bottom : other_bottom;
        const Clipper2Lib::Point64& b = first ? top : other_top;
        Point p = unplaced(static_cast<double>(at_cross.x), static_cast<double>(at_cross.y));
        if (known(a.z) && known(b.z)) {
            const double dx = static_cast<double>(b.x - a.x);
            const double dy = static_cast<double>(b.y - a.y);
            const double length2 = dx * dx + dy * dy;
            const double t = length2 > 0.0
                                 ? std::clamp((static_cast<double>(at_cross.x - a.x) * dx +
                                               static_cast<double>(at_cross.y - a.y) * dy) /
                                                  length2,
                                              0.0, 1.0)
                                 : 0.0;
            const double ha = points[static_cast<std::size_t>(a.z)].height;
            const double hb = points[static_cast<std::size_t>(b.z)].height;
            p.height = ha + (hb - ha) * t;
        }
        at_cross.z = static_cast<std::int64_t>(points.size());
        points.push_back(p);
    });
    clipper.AddSubject(subject);
    Clipper2Lib::Paths64 joined;
    clipper.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::NonZero, joined);
    std::vector<Ring> out;
    for (const Clipper2Lib::Path64& ring : joined) {
        if (ring.size() < 3) {
            continue;
        }
        Ring r;
        for (const Clipper2Lib::Point64& q : ring) {
            if (known(q.z)) {
                const Point& p = points[static_cast<std::size_t>(q.z)];
                r.push_back({p.lon, p.lat, p.height});
            } else {
                const Point p = unplaced(static_cast<double>(q.x), static_cast<double>(q.y));
                r.push_back({p.lon, p.lat, r.empty() ? 0.0 : r.back()[2]});
            }
        }
        close(r);
        out.push_back(std::move(r));
    }
    return out;
}

} // namespace mapglobe::globe_outlines
