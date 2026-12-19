// A satellite's camera, for the demo: a made-up Earth-observation satellite on a circular
// orbit ORBIT_HEIGHT up (inclined INCLINATION degrees), passing over Andøya going south in
// the middle of the pass, its camera looking down and swung from side to side (the
// satellite rolled). Its objects: the satellite (a model; an ellipsoid without one), its
// orbit over the pass, the camera's view as a cone with its footprint on the ground, and
// the ground the camera has seen so far, coloured by when (a grid whose values are given
// anew at each tick). The camera's own view, drawn off the screen (OffscreenGlobe), is the
// demo window's and the snapshot tool's. MapGlobe keeps no time: sensor_state(t) says
// where everything is t seconds into the pass. Shared by the C++ demo and the snapshot
// tool.

#pragma once

#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/vec.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::demo {

/// Where the pass is seen best: lon lat height heading tilt.
inline constexpr double SENSOR_VIEW[5] = {18.0, 56.0, 7000000.0, 0.0, 12.0};
inline constexpr double PASS_SECONDS = 600.0;       // the pass, as the play
inline constexpr double ORBIT_HEIGHT = 700000.0;    // metres above the equator's radius
inline constexpr double INCLINATION = 98.0;         // degrees
inline constexpr double OVERHEAD[2] = {16.1, 69.2}; // under it in the middle of the pass
inline constexpr double CAMERA_FIELD = 4.0;         // the camera's field of view, top to bottom
inline constexpr int CAMERA_WIDTH = 320;            // its frame, in pixels
inline constexpr int CAMERA_HEIGHT = 240;
inline constexpr double MAX_LOOK = 25.0; // the camera swings this far to either side (degrees)
inline constexpr double SWING_SECONDS = 240.0; // a swing there and back
/// The ground seen: cells of COVERAGE_CELL degrees of latitude (and twice that of longitude)
/// over COVERAGE_BOX (west, south, east, north), marked at each second of the pass.
inline constexpr double COVERAGE_BOX[4] = {-2.0, 50.0, 82.0, 86.0};
inline constexpr double COVERAGE_CELL = 0.1;

/// Where the satellite is and where its camera looks.
struct Satellite {
    Vec3 position; // ECEF
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;     // above the ellipsoid
    double heading = 0.0; // of its track over the ground (degrees)
    double look = 0.0;    // its camera's angle off straight down, to the right of the track
    Vec3 along;           // level, along the track (ECEF unit vector)
    Vec3 right;           // level, to the right of the track
    Vec3 forward;         // the camera's centre line
};

namespace sensor_detail {

constexpr double MU = 3.986004418e14; // the Earth's gravitational parameter (m^3/s^2)
constexpr double SPIN = 7.2921159e-5; // the Earth's turn (radians a second)
constexpr double D = std::numbers::pi / 180.0;

/// The orbit's position in the frame that is the Earth's at the middle of the pass, t
/// seconds into it: through OVERHEAD then, going south.
inline Vec3 inertial(double t) {
    const double a = globe_math::WGS84_A + ORBIT_HEIGHT;
    const Vec3 up =
        globe_math::normalize(globe_math::geodetic_point(OVERHEAD[0], OVERHEAD[1], 0.0));
    const double lat = std::asin(up.z);
    const double lon = std::atan2(up.y, up.x);
    const Vec3 east{-std::sin(lon), std::cos(lon), 0.0};
    const Vec3 north{-std::sin(lat) * std::cos(lon), -std::sin(lat) * std::sin(lon), std::cos(lat)};
    // The orbit's normal: level at OVERHEAD, at INCLINATION to the Earth's axis
    const double beta = std::cos(INCLINATION * D) / std::cos(lat);
    const double alpha = std::sqrt(std::max(0.0, 1.0 - beta * beta));
    const Vec3 ahead = east * beta - north * alpha; // southwards
    const double u = std::sqrt(MU / (a * a * a)) * (t - 0.5 * PASS_SECONDS);
    return (up * std::cos(u) + ahead * std::sin(u)) * a;
}

/// The same in ECEF: the Earth turned under it since the middle of the pass.
inline Vec3 ecef(double t) {
    const Vec3 p = inertial(t);
    const double turn = SPIN * (t - 0.5 * PASS_SECONDS);
    const double c = std::cos(turn);
    const double s = std::sin(turn);
    return {p.x * c + p.y * s, -p.x * s + p.y * c, p.z};
}

/// Where a ray from p along d meets the ellipsoid (the nearer point); nothing if it misses.
inline bool hit_ellipsoid(Vec3 p, Vec3 d, Vec3& out) {
    const Vec3 q{p.x / globe_math::WGS84_A, p.y / globe_math::WGS84_A, p.z / globe_math::WGS84_B};
    const Vec3 e{d.x / globe_math::WGS84_A, d.y / globe_math::WGS84_A, d.z / globe_math::WGS84_B};
    const double a = dot(e, e);
    const double b = dot(q, e);
    const double c = dot(q, q) - 1.0;
    const double disc = b * b - a * c;
    if (disc < 0.0) {
        return false;
    }
    const double k = (-b - std::sqrt(disc)) / a;
    if (k <= 0.0) {
        return false;
    }
    out = p + d * k;
    return true;
}

} // namespace sensor_detail

/// The camera's angle off straight down at t seconds (to the right of the track; negative:
/// to the left).
inline double look_at(double t) {
    return MAX_LOOK * std::sin(2.0 * std::numbers::pi * t / SWING_SECONDS);
}

/// The satellite at t seconds into the pass.
inline Satellite satellite_at(double t) {
    namespace sd = sensor_detail;
    Satellite s;
    s.position = sd::ecef(t);
    const globe_math::Geodetic g = globe_math::point_to_geodetic(s.position);
    s.lon = g.lon;
    s.lat = g.lat;
    s.alt = g.height;
    const globe_math::Enu enu = globe_math::enu_axes(g.lon, g.lat);
    const Vec3 velocity = sd::ecef(t + 0.5) - sd::ecef(t - 0.5);
    s.heading = std::atan2(dot(velocity, enu.east), dot(velocity, enu.north)) / sd::D;
    if (s.heading < 0.0) {
        s.heading += 360.0;
    }
    s.along = globe_math::normalize(velocity - enu.up * dot(velocity, enu.up));
    s.right = cross(s.along, enu.up);
    s.look = look_at(t);
    s.forward = enu.up * -std::cos(s.look * sd::D) + s.right * std::sin(s.look * sd::D);
    return s;
}

/// The camera's half angles (degrees): across its frame and from its middle to its top.
inline std::array<double, 2> camera_half_angles() {
    const double up = 0.5 * CAMERA_FIELD;
    const double across =
        std::atan(std::tan(up * sensor_detail::D) * CAMERA_WIDTH / CAMERA_HEIGHT) /
        sensor_detail::D;
    return {across, up};
}

/// The corners of the camera's frame on the ground (lon, lat), clockwise from its top left
/// (its top ahead along the track); fewer where a corner misses the Earth.
inline std::vector<std::array<double, 2>> footprint_at(const Satellite& s) {
    namespace sd = sensor_detail;
    const auto [across, up] = camera_half_angles();
    const Vec3 image_right = cross(s.forward, s.along); // the frame's right, its top ahead
    const double x = std::tan(across * sd::D);
    const double y = std::tan(up * sd::D);
    std::vector<std::array<double, 2>> out;
    for (const auto [sx, sy] : {std::pair{-1.0, 1.0}, {1.0, 1.0}, {1.0, -1.0}, {-1.0, -1.0}}) {
        Vec3 ground;
        if (sd::hit_ellipsoid(s.position, s.forward + image_right * (sx * x) + s.along * (sy * y),
                              ground)) {
            const globe_math::Geodetic g = globe_math::point_to_geodetic(ground);
            out.push_back({g.lon, g.lat});
        }
    }
    return out;
}

/// The coverage grid's rows and columns.
inline std::array<int, 2> coverage_size() {
    return {
        static_cast<int>(std::lround((COVERAGE_BOX[3] - COVERAGE_BOX[1]) / COVERAGE_CELL)),
        static_cast<int>(std::lround((COVERAGE_BOX[2] - COVERAGE_BOX[0]) / (2.0 * COVERAGE_CELL)))};
}

/// The ground seen in the first t seconds: each cell's level the second it was first seen
/// over PASS_SECONDS (0 to 1), NaN where it was not (rows x cols, north first). A cell is
/// seen when its centre is inside the camera's frame on the ground at a whole second.
inline std::vector<float> coverage_at(double t) {
    const auto [rows, cols] = coverage_size();
    std::vector<float> levels(static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols),
                              std::numeric_limits<float>::quiet_NaN());
    const double dlon = 2.0 * COVERAGE_CELL;
    for (int k = 0; k <= static_cast<int>(std::floor(std::min(t, PASS_SECONDS))); ++k) {
        const std::vector<std::array<double, 2>> quad = footprint_at(satellite_at(k));
        if (quad.size() != 4) {
            continue;
        }
        double west = 180.0, east = -180.0, south = 90.0, north = -90.0;
        for (const auto& c : quad) {
            west = std::min(west, c[0]);
            east = std::max(east, c[0]);
            south = std::min(south, c[1]);
            north = std::max(north, c[1]);
        }
        if (east - west > 180.0) {
            continue; // across 180: not in the box
        }
        const int first_col =
            std::max(0, static_cast<int>(std::floor((west - COVERAGE_BOX[0]) / dlon)));
        const int last_col =
            std::min(cols - 1, static_cast<int>(std::ceil((east - COVERAGE_BOX[0]) / dlon)));
        const int first_row =
            std::max(0, static_cast<int>(std::floor((COVERAGE_BOX[3] - north) / COVERAGE_CELL)));
        const int last_row = std::min(
            rows - 1, static_cast<int>(std::ceil((COVERAGE_BOX[3] - south) / COVERAGE_CELL)));
        for (int row = first_row; row <= last_row; ++row) {
            const double lat = COVERAGE_BOX[3] - (row + 0.5) * COVERAGE_CELL;
            for (int col = first_col; col <= last_col; ++col) {
                const double lon = COVERAGE_BOX[0] + (col + 0.5) * dlon;
                // Inside: on the same side of the four edges (the quad is convex)
                int left = 0;
                int right = 0;
                for (std::size_t e = 0; e < 4; ++e) {
                    const auto& a = quad[e];
                    const auto& b = quad[(e + 1) % 4];
                    const double z = (b[0] - a[0]) * (lat - a[1]) - (b[1] - a[1]) * (lon - a[0]);
                    left += z > 0.0 ? 1 : 0;
                    right += z < 0.0 ? 1 : 0;
                }
                float& level = levels[static_cast<std::size_t>(row) * cols + col];
                if ((left == 4 || right == 4) && std::isnan(level)) {
                    level = static_cast<float>(k / PASS_SECONDS);
                }
            }
        }
    }
    return levels;
}

/// The camera's cone at the satellite: its front along the camera's centre line, turned
/// so that the rectangle's sides lie along and across the track (its right side along it).
inline globe_objects::Pose cone_pose(const Satellite& s) {
    const double side = s.look >= 0.0 ? 90.0 : -90.0;
    return {s.lon, s.lat, s.alt, s.heading + side, -(90.0 - std::abs(s.look)), 0.0};
}

/// The satellite's pose: its front along the track, rolled so that its camera (along its
/// down axis) looks `look` to the right (its right side up).
inline globe_objects::Pose satellite_pose(const Satellite& s) {
    return {s.lon, s.lat, s.alt, s.heading, 0.0, -s.look};
}

/// The demo's objects at t seconds into the pass: the satellite (model_file; an ellipsoid
/// where that is empty), its orbit, its camera's cone with the footprint, and the ground
/// seen so far.
inline std::vector<std::pair<std::string, globe_objects::Item>>
sensor_objects(const std::string& model_file, double t) {
    namespace go = globe_objects;
    std::vector<std::pair<std::string, go::Item>> objects;
    const Satellite now = satellite_at(t);

    go::GridItem seen;
    const auto [rows, cols] = coverage_size();
    seen.frame = globe_grids::LonLatFrame{COVERAGE_BOX[0] + COVERAGE_CELL,
                                          COVERAGE_BOX[3] - 0.5 * COVERAGE_CELL,
                                          2.0 * COVERAGE_CELL, -COVERAGE_CELL};
    seen.rows = rows;
    seen.cols = cols;
    seen.levels = coverage_at(t);
    seen.colours = {"#a02040ff", "#a02080ff", "#a020c0e0", "#a040e0a0",
                    "#a080f060", "#a0c0f040", "#a0f0d040", "#a0f0a040"};
    objects.emplace_back("seen", seen);

    go::ShapeItem orbit;
    go::Ring ring;
    for (int k = 0; k <= static_cast<int>(PASS_SECONDS); k += 5) {
        const globe_math::Geodetic g = globe_math::point_to_geodetic(sensor_detail::ecef(k));
        ring.push_back({g.lon, g.lat, g.height});
    }
    orbit.rings = {ring};
    orbit.colour = "#ffffe066";
    orbit.width = 2.0;
    orbit.interpolation = "straight";
    orbit.altitude_mode = "ellipsoid";
    objects.emplace_back("orbit", orbit);

    const globe_objects::Pose at = satellite_pose(now);
    if (!model_file.empty()) {
        go::ModelItem model;
        model.model = model_file;
        model.lon = at.lon;
        model.lat = at.lat;
        model.alt = at.alt;
        model.heading = at.heading;
        model.pitch = at.pitch;
        model.roll = at.roll;
        model.minimum_pixel_size = 48.0;
        model.altitude_mode = "ellipsoid";
        objects.emplace_back("satellite", model);
    } else {
        go::SphereItem body;
        body.lon = at.lon;
        body.lat = at.lat;
        body.alt = at.alt;
        body.heading = at.heading;
        body.roll = at.roll;
        body.radii = std::array<double, 3>{6000.0, 3000.0, 3000.0};
        body.fill_colour = "#ffe0e0e0";
        body.altitude_mode = "ellipsoid";
        objects.emplace_back("satellite", body);
    }

    go::ConeItem camera;
    const globe_objects::Pose aim = cone_pose(now);
    camera.lon = aim.lon;
    camera.lat = aim.lat;
    camera.alt = aim.alt;
    camera.azimuth = aim.heading;
    camera.elevation = aim.pitch;
    camera.shape = "rectangle";
    const auto [across, up] = camera_half_angles();
    camera.half_angles = std::array<double, 2>{up, across}; // its right side along the track
    camera.range = 1.15 * ORBIT_HEIGHT / std::cos(MAX_LOOK * sensor_detail::D);
    camera.fill_colour = "#30ffe066";
    camera.colour = "#c0ffe066";
    camera.side_lines = 4;
    camera.footprint = true;
    camera.footprint_colour = "#ffffe066";
    camera.footprint_fill_colour = "#40ffe066";
    camera.altitude_mode = "ellipsoid";
    objects.emplace_back("camera", camera);
    return objects;
}

/// Where everything of the sensor demo is at t seconds into the pass: the poses of the
/// satellite and its camera's cone, the ground seen so far, and the camera's eye, centre
/// line and up (ECEF; its frame's top ahead along the track).
struct SensorState {
    std::vector<std::string> ids;
    std::vector<globe_objects::Pose> poses;
    std::vector<float> seen;
    Vec3 eye;
    Vec3 forward;
    Vec3 up;
    double look = 0.0;
};

inline SensorState sensor_state(double t) {
    const Satellite now = satellite_at(t);
    SensorState state;
    state.ids = {"satellite", "camera"};
    state.poses = {satellite_pose(now), cone_pose(now)};
    state.seen = coverage_at(t);
    state.eye = now.position;
    state.forward = now.forward;
    state.up = now.along;
    state.look = now.look;
    return state;
}

} // namespace mapglobe::demo
