// Things that move, for the demo: six made-up aircraft flying loops round Andøya (ellipses
// and figure eights, climbing and descending, banking in the turns), each with a trail (a
// ShapeItem whose measures are the seconds of the play, shown for its last TRAIL_SECONDS,
// with a wall down to the ground), a sensor cone looking down ahead with its footprint on
// the ground, and a label. MapGlobe keeps no time: the application does. moving_state(t)
// says where everything is t seconds into the play, and the demo window's timer and slider
// (or the snapshot tool's --moving) set it with set_object_poses and set_object_ranges.
// Shared by the C++ demo and the snapshot tool.

#pragma once

#include <mapglobe/core/globe_objects.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::demo {

/// Where the aircraft are seen best: lon lat height heading tilt.
inline constexpr double MOVING_VIEW[5] = {16.1, 68.55, 32000.0, 0.0, 62.0};
/// The camera following an aircraft from behind and to its left: its range (metres), its
/// heading from the aircraft's and its tilt (degrees).
inline constexpr double FOLLOW_RANGE = 300.0;
inline constexpr double FOLLOW_HEADING = 35.0;
inline constexpr double FOLLOW_TILT = 72.0;
/// How long the play is (seconds), and how much of a trail shows behind its aircraft.
inline constexpr double PLAY_SECONDS = 600.0;
inline constexpr double TRAIL_SECONDS = 90.0;
/// The sensors look this far below the horizon, ahead.
inline constexpr double SENSOR_ELEVATION = -40.0;

/// A loop: an ellipse (half axes a along `axis`, degrees clockwise from north, and b across)
/// or a figure eight (a along the axis, b across its lobes), round a centre, flown at speed
/// m/s from `start` (0 to 1 of a lap), anticlockwise when reversed; its height rises and
/// falls by climb round alt (metres above sea level).
struct Loop {
    const char* name;
    double lon, lat;
    double a, b, axis;
    bool eight;
    bool reversed;
    double alt, climb;
    double speed;
    double start;
    const char* colour; // "#rrggbb"
};

inline constexpr Loop LOOPS[] = {
    {"Raven 1", 15.85, 69.25, 18000.0, 8000.0, 60.0, false, false, 3000.0, 500.0, 180.0, 0.0,
     "#ff3b30"},
    {"Raven 2", 16.30, 69.05, 14000.0, 9000.0, 340.0, false, true, 5000.0, 800.0, 210.0, 0.3,
     "#ff9500"},
    {"Kite 1", 16.00, 69.40, 16000.0, 10000.0, 100.0, true, false, 2000.0, 300.0, 120.0, 0.0,
     "#34c759"},
    {"Kite 2", 16.60, 69.30, 12000.0, 8000.0, 20.0, true, true, 7000.0, 1000.0, 230.0, 0.5,
     "#00c7be"},
    {"Heron", 15.60, 69.00, 10000.0, 10000.0, 0.0, false, true, 1200.0, 200.0, 90.0, 0.7,
     "#5856d6"},
    {"Swift", 16.20, 69.20, 25000.0, 12000.0, 30.0, false, false, 9000.0, 1500.0, 250.0, 0.1,
     "#ff2d55"},
};

/// Where an aircraft is and how it is turned (degrees, metres above sea level).
struct Flying {
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;
    double heading = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
};

namespace moving_detail {

constexpr int SAMPLES = 4096; // along a lap

struct Place {
    double lon, lat, alt;
};

/// The loop's point at parameter s (0 to 2 pi round it).
inline Place place_at(const Loop& loop, double s) {
    double x = loop.eight ? loop.a * std::sin(s) : loop.a * std::cos(s);
    double y = loop.eight ? loop.b * std::sin(s) * std::cos(s) : loop.b * std::sin(s);
    if (loop.reversed) {
        y = -y;
    }
    const double az = loop.axis * std::numbers::pi / 180.0;
    const double east = x * std::sin(az) + y * std::cos(az);
    const double north = x * std::cos(az) - y * std::sin(az);
    return {loop.lon + east / (111320.0 * std::cos(loop.lat * std::numbers::pi / 180.0)),
            loop.lat + north / 110540.0, loop.alt + loop.climb * std::sin(s)};
}

/// Metres east and north from a to b, and up.
inline std::array<double, 3> offset(const Place& a, const Place& b) {
    const double lat = 0.5 * (a.lat + b.lat) * std::numbers::pi / 180.0;
    return {(b.lon - a.lon) * 111320.0 * std::cos(lat), (b.lat - a.lat) * 110540.0, b.alt - a.alt};
}

/// A loop's distance (metres) at each of SAMPLES + 1 steps of its parameter.
struct Lap {
    std::vector<double> distance;
    double length = 0.0;
};

inline const std::vector<Lap>& laps() {
    static const std::vector<Lap> all = [] {
        std::vector<Lap> out;
        for (const Loop& loop : LOOPS) {
            Lap lap;
            lap.distance.push_back(0.0);
            Place last = place_at(loop, 0.0);
            for (int k = 1; k <= SAMPLES; ++k) {
                const Place p = place_at(loop, 2.0 * std::numbers::pi * k / SAMPLES);
                const auto d = offset(last, p);
                lap.distance.push_back(lap.distance.back() + std::hypot(d[0], d[1], d[2]));
                last = p;
            }
            lap.length = lap.distance.back();
            out.push_back(std::move(lap));
        }
        return out;
    }();
    return all;
}

/// Loop i's place `distance` metres round it (any distance: it goes round again).
inline Place place_along(std::size_t i, double distance) {
    const Lap& lap = laps()[i];
    double d = std::fmod(distance, lap.length);
    if (d < 0.0) {
        d += lap.length;
    }
    const auto it = std::upper_bound(lap.distance.begin(), lap.distance.end(), d);
    const auto k =
        static_cast<std::size_t>(std::max<std::ptrdiff_t>(it - lap.distance.begin(), 1)) - 1;
    const double span = lap.distance[k + 1] - lap.distance[k];
    const double f = span > 0.0 ? (d - lap.distance[k]) / span : 0.0;
    return place_at(LOOPS[i], 2.0 * std::numbers::pi * (static_cast<double>(k) + f) / SAMPLES);
}

inline double heading_of(const std::array<double, 3>& d) {
    const double h = std::atan2(d[0], d[1]) * 180.0 / std::numbers::pi;
    return h < 0.0 ? h + 360.0 : h;
}

} // namespace moving_detail

/// Aircraft i at t seconds into the play: on its loop, turned along it (from a second's
/// flight round it), banked for its turn as a coordinated turn is.
inline Flying flying_at(std::size_t i, double t) {
    namespace md = moving_detail;
    const Loop& loop = LOOPS[i];
    const double d = loop.start * md::laps()[i].length + loop.speed * t;
    const double step = loop.speed * 0.5; // half a second
    const md::Place here = md::place_along(i, d);
    const md::Place before = md::place_along(i, d - step);
    const md::Place after = md::place_along(i, d + step);
    const auto along = md::offset(before, after);
    const double behind = md::heading_of(md::offset(md::place_along(i, d - 2.0 * step), here));
    const double ahead = md::heading_of(md::offset(here, md::place_along(i, d + 2.0 * step)));
    double turn = ahead - behind; // degrees in a second
    turn -= 360.0 * std::round(turn / 360.0);
    const double rate = turn * std::numbers::pi / 180.0; // radians a second
    double roll = std::atan(loop.speed * rate / 9.81) * 180.0 / std::numbers::pi;
    roll = std::clamp(roll, -60.0, 60.0);
    const double pitch =
        std::atan2(along[2], std::hypot(along[0], along[1])) * 180.0 / std::numbers::pi;
    return {here.lon, here.lat, here.alt, md::heading_of(along), pitch, roll};
}

/// The aircraft an object of the moving demo belongs to (its name), or "".
inline std::string moving_aircraft(const std::string& object_id) {
    for (const Loop& loop : LOOPS) {
        const std::string name = loop.name;
        if (object_id == name || object_id == name + " sensor" || object_id == name + " label" ||
            object_id == name + " trail") {
            return name;
        }
    }
    return {};
}

/// The moving demo's objects at t seconds into the play: for each aircraft its model
/// (model_file; an ellipsoid where that is empty), sensor cone, label and trail.
inline std::vector<std::pair<std::string, globe_objects::Item>>
moving_objects(const std::string& model_file, double t) {
    namespace go = globe_objects;
    std::vector<std::pair<std::string, go::Item>> objects;
    for (std::size_t i = 0; i < std::size(LOOPS); ++i) {
        const Loop& loop = LOOPS[i];
        const std::string name = loop.name;
        const std::string colour = loop.colour;
        const Flying now = flying_at(i, t);

        go::ShapeItem trail; // a point a second, the second its measure
        go::Ring ring;
        for (int k = 0; k <= static_cast<int>(PLAY_SECONDS); ++k) {
            const Flying at = flying_at(i, k);
            ring.push_back({at.lon, at.lat, at.alt});
            trail.measures.push_back(k);
        }
        trail.rings = {ring};
        trail.colour = "#ff" + colour.substr(1);
        trail.width = 2.5;
        trail.extrude = true;
        trail.wall_colour = "#30" + colour.substr(1);
        trail.altitude_mode = "msl";
        trail.shown = {t - TRAIL_SECONDS, t};
        objects.emplace_back(name + " trail", trail);

        if (!model_file.empty()) {
            go::ModelItem model;
            model.model = model_file;
            model.lon = now.lon;
            model.lat = now.lat;
            model.alt = now.alt;
            model.heading = now.heading;
            model.pitch = now.pitch;
            model.roll = now.roll;
            model.minimum_pixel_size = 36.0;
            model.maximum_scale = 400.0;
            model.tint = "#ff" + colour.substr(1);
            model.altitude_mode = "msl";
            objects.emplace_back(name, model);
        } else {
            go::SphereItem body;
            body.lon = now.lon;
            body.lat = now.lat;
            body.alt = now.alt;
            body.heading = now.heading;
            body.pitch = now.pitch;
            body.roll = now.roll;
            body.radii = std::array<double, 3>{8.0, 8.0, 1.5};
            body.fill_colour = "#ff" + colour.substr(1);
            body.altitude_mode = "msl";
            objects.emplace_back(name, body);
        }

        go::ConeItem sensor;
        sensor.lon = now.lon;
        sensor.lat = now.lat;
        sensor.alt = now.alt;
        sensor.azimuth = now.heading;
        sensor.elevation = SENSOR_ELEVATION;
        sensor.half_angle = 6.0;
        sensor.range = 2.5 * (loop.alt + loop.climb);
        sensor.fill_colour = "#28" + colour.substr(1);
        sensor.colour = "#a0" + colour.substr(1);
        sensor.footprint = true;
        sensor.footprint_colour = "#ff" + colour.substr(1);
        sensor.footprint_fill_colour = "#40" + colour.substr(1);
        sensor.altitude_mode = "msl";
        objects.emplace_back(name + " sensor", sensor);

        go::LabelItem label;
        label.lon = now.lon;
        label.lat = now.lat;
        label.alt = now.alt;
        label.text = name;
        label.font_size = 11.0;
        label.colour = "#202020";
        label.background = "#c0ffffff";
        label.anchor = {0.5, 1.0};
        label.offset = {0.0, -22.0};
        label.altitude_mode = "msl";
        objects.emplace_back(name + " label", label);
    }
    return objects;
}

/// Where everything of the moving demo is at t seconds into the play: the poses of the
/// aircraft, their sensors and labels, and the trails' ranges.
struct MovingState {
    std::vector<std::string> ids;
    std::vector<globe_objects::Pose> poses;
    std::vector<std::string> trails;
    std::vector<double> froms;
    std::vector<double> tos;
};

inline MovingState moving_state(double t) {
    MovingState state;
    for (std::size_t i = 0; i < std::size(LOOPS); ++i) {
        const std::string name = LOOPS[i].name;
        const Flying now = flying_at(i, t);
        state.ids.push_back(name);
        state.poses.push_back({now.lon, now.lat, now.alt, now.heading, now.pitch, now.roll});
        state.ids.push_back(name + " sensor");
        state.poses.push_back({now.lon, now.lat, now.alt, now.heading, SENSOR_ELEVATION, 0.0});
        state.ids.push_back(name + " label");
        state.poses.push_back({now.lon, now.lat, now.alt, 0.0, 0.0, 0.0});
        state.trails.push_back(name + " trail");
        state.froms.push_back(t - TRAIL_SECONDS);
        state.tos.push_back(t);
    }
    return state;
}

/// "m:ss" of seconds into the play.
inline std::string play_clock(double seconds) {
    const int whole = static_cast<int>(std::floor(std::max(seconds, 0.0)));
    char text[16];
    std::snprintf(text, sizeof text, "%d:%02d", whole / 60, whole % 60);
    return text;
}

} // namespace mapglobe::demo
