// The demo's test objects near Lofoten: lines, a wall, a fill with a hole, a prism, a
// mesh, symbols and labels. Shared by the C++ demo and the snapshot tool. shape_objects,
// image_objects, grid_objects and model_objects: the shapes, images, grids and models,
// further north.

#pragma once

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_outlines.hpp>

#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::demo {

/// Where the objects are seen best.
inline constexpr double OBJECTS_VIEW[5] = {13.6, 66.9, 30000.0, 30.0,
                                           72.0}; // lon lat height heading tilt

inline std::vector<std::pair<std::string, globe_objects::Item>> demo_objects() {
    namespace go = globe_objects;
    std::vector<std::pair<std::string, go::Item>> objects;

    go::ShapeItem route;
    route.rings = {{{13.0, 67.6, 500}, {14.2, 68.0, 3000}, {15.6, 68.3, 3000}, {16.4, 68.9, 1500}}};
    route.colour = "#ffff4020";
    route.width = 3.0;
    route.extrude = true;
    route.wall_colour = "#50ff6040";
    objects.emplace_back("route", route);

    go::ShapeItem sight;
    sight.rings = {{{14.4, 67.9, 600}, {15.3, 68.5, 8000}}};
    sight.interpolation = "straight";
    sight.colour = "#ff20c0ff";
    sight.width = 2.0;
    sight.dash = 8.0;
    sight.gap = 5.0;
    objects.emplace_back("line of sight", sight);

    go::ShapeItem rhumb;
    rhumb.rings = {{{12.0, 68.6, 0}, {17.5, 67.3, 0}}};
    rhumb.interpolation = "rhumb";
    rhumb.colour = "#ff00a000";
    rhumb.width = 2.0;
    objects.emplace_back("rhumb line", rhumb);

    go::PointSetItem aircraft;
    aircraft.points = {{14.0, 68.2, 4000}, {14.8, 68.35, 6000}, {15.9, 68.0, 2500}};
    aircraft.colour = "#ffffee00";
    aircraft.size = 10.0;
    aircraft.outline_colour = "#ff202020";
    aircraft.drop_lines = true;
    objects.emplace_back("aircraft", aircraft);

    go::MeshItem pyramid;
    pyramid.points = {
        {15.0, 67.8, 0}, {15.5, 67.8, 0}, {15.5, 67.98, 0}, {15.0, 67.98, 0}, {15.25, 67.89, 8000}};
    pyramid.triangles = {{0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}, {0, 1, 2}, {0, 2, 3}};
    pyramid.colours = {"#ff8060c0", "#ff8060c0", "#ffc0a0ff", "#ffc0a0ff", "#ffffffff"};
    // On terrain it stands on the ground under its centre (without, the same as Python's)
    pyramid.altitude_mode = "ground";
    objects.emplace_back("pyramid", pyramid);

    go::ShapeItem field;
    field.rings = {{{14.55, 67.5, 0}, {15.05, 67.5, 0}, {15.05, 67.68, 0}, {14.55, 67.68, 0}},
                   {{14.7, 67.55, 0}, {14.9, 67.55, 0}, {14.9, 67.63, 0}, {14.7, 67.63, 0}}};
    field.closed = true;
    field.colour = "#ff008000";
    field.width = 2.0;
    field.fill_colour = "#6000c000";
    objects.emplace_back("field", field);

    go::ShapeItem airspace;
    go::Ring ring;
    for (int k = 0; k < 72; ++k) {
        const double a =
            k * (2.0 * std::numbers::pi / 72.0); // np.linspace(0, 2 pi, 72, endpoint=False)
        ring.push_back({15.55 + 0.25 * std::cos(a), 67.4 + 0.1 * std::sin(a), 1000});
    }
    airspace.rings = {ring};
    airspace.closed = true;
    airspace.colour = "#ff2060ff";
    airspace.width = 1.5;
    airspace.fill_colour = "#402060ff";
    airspace.top_altitude = 3000.0;
    objects.emplace_back("airspace", airspace);

    go::LabelItem route_label;
    route_label.lon = 14.2;
    route_label.lat = 68.0;
    route_label.text = "Route 1  FL100";
    route_label.alt = 3000.0;
    route_label.offset = {0.0, -18.0};
    route_label.anchor = {0.5, 1.0};
    objects.emplace_back("label route", route_label);

    go::LabelItem pyramid_label;
    pyramid_label.lon = 15.25;
    pyramid_label.lat = 67.89;
    pyramid_label.text = "Pyramid\n8 000 m";
    pyramid_label.alt = 8000.0;
    pyramid_label.colour = "#ffffffff";
    pyramid_label.background = "#a0402080";
    pyramid_label.anchor = {0.0, 1.0};
    pyramid_label.offset = {6.0, -4.0};
    objects.emplace_back("label pyramid", pyramid_label);

    const char* symbols[] = {"circle", "square", "triangle", "diamond", "cross", "x", "star"};
    for (int k = 0; k < 7; ++k) {
        go::PointSetItem symbol;
        symbol.points = {{13.6 + 0.25 * k, 67.55, 0.0}};
        symbol.symbol = symbols[k];
        symbol.size = 16.0;
        symbol.colour = "#ffff8000";
        symbol.outline_colour = "#ff000000";
        symbol.outline_width = 1.5;
        objects.emplace_back(std::string("symbol ") + symbols[k], symbol);
    }
    return objects;
}

/// Where the shapes are seen best.
inline constexpr double SHAPES_VIEW[5] = {14.75, 67.98, 22000.0, 35.0,
                                          70.0}; // lon lat height heading tilt

/// The shapes, in Vesteralen: corridors (on
/// the ground, a wiggling track, an airway as a prism), and the ready-made outlines (a
/// control zone as a cylinder, a radar sector, an impact ellipse, a ring with a hole, and
/// range rings as lines), and volumes (a dome, an ellipsoid, a balloon, and cones: a beam
/// on a target, a camera's view, a radar's sector, and a cone along a direction).
inline std::vector<std::pair<std::string, globe_objects::Item>> shape_objects() {
    namespace gm = globe_math;
    namespace go = globe_objects;
    namespace gout = globe_outlines;
    std::vector<std::pair<std::string, go::Item>> objects;

    go::ShapeItem road;
    road.rings = {{{14.95, 68.12, 0}, {15.2, 68.16, 0}, {15.32, 68.27, 0}, {15.6, 68.3, 0}}};
    road.corridor_width = 3000.0;
    road.colour = "#ffc06000";
    road.width = 1.5;
    road.fill_colour = "#60ff9000";
    objects.emplace_back("corridor road", road);

    go::ShapeItem track;
    go::Ring wiggle;
    for (int k = 0; k <= 120; ++k) {
        wiggle.push_back({15.0 + 0.004 * k, 68.03 + 0.012 * std::sin(k * 0.35), 0});
    }
    track.rings = {wiggle};
    track.corridor_width = 2500.0;
    track.colour = "#ff006000";
    track.width = 1.0;
    track.fill_colour = "#5000c000";
    objects.emplace_back("corridor track", track);

    go::ShapeItem airway;
    airway.rings = {{{14.6, 68.35, 0}, {15.1, 68.45, 0}, {15.7, 68.42, 0}}};
    airway.corridor_width = 8000.0;
    airway.corners = "mitre";
    airway.colour = "#ff2060ff";
    airway.width = 1.5;
    airway.fill_colour = "#402060ff";
    airway.top_altitude = 4000.0;
    for (go::GeoPoint& p : airway.rings[0]) {
        p[2] = 2000.0;
    }
    objects.emplace_back("corridor airway", airway);

    go::ShapeItem zone;
    zone.rings = {gout::circle(15.45, 68.12, 6000.0)};
    zone.closed = true;
    zone.colour = "#ffd02020";
    zone.width = 1.5;
    zone.fill_colour = "#30d02020";
    zone.top_altitude = 1500.0;
    zone.altitude_mode = "ground";
    objects.emplace_back("outline zone", zone);

    go::ShapeItem radar;
    radar.rings = {gout::sector(15.05, 68.25, 12000.0, 20.0, 110.0, 3000.0)};
    radar.closed = true;
    radar.colour = "#ff8000c0";
    radar.width = 1.5;
    radar.fill_colour = "#408000c0";
    objects.emplace_back("outline sector", radar);

    go::ShapeItem impact;
    impact.rings = {gout::ellipse(15.75, 68.2, 7000.0, 2500.0, 60.0)};
    impact.closed = true;
    impact.colour = "#ffa00000";
    impact.width = 2.0;
    impact.fill_colour = "#50ff4000";
    objects.emplace_back("outline ellipse", impact);

    go::ShapeItem ring_area;
    ring_area.rings = gout::annulus(14.75, 68.15, 5000.0, 3000.0);
    ring_area.closed = true;
    ring_area.colour = "#ff006080";
    ring_area.width = 1.0;
    ring_area.fill_colour = "#4000a0c0";
    objects.emplace_back("outline annulus", ring_area);

    go::ShapeItem rings;
    for (double r : {4000.0, 8000.0, 12000.0}) {
        rings.rings.push_back(gout::circle(15.05, 68.25, r));
    }
    rings.colour = "#c0303030";
    rings.width = 1.0;
    rings.dash = 6.0;
    rings.gap = 4.0;
    objects.emplace_back("outline range rings", rings);

    // Volumes: a radar's dome on the ground, an error ellipsoid in the air, and a
    // balloon, opaque, which casts a shadow in the lit look
    go::SphereItem dome;
    dome.lon = 15.05;
    dome.lat = 68.25;
    dome.radius = 12000.0;
    dome.fill_colour = "#308000c0";
    dome.colour = "#a08000c0";
    dome.rings = 2;
    dome.meridians = 3;
    objects.emplace_back("sphere dome", dome);

    go::SphereItem error;
    error.lon = 15.55;
    error.lat = 68.38;
    error.alt = 6000.0;
    error.radii = std::array<double, 3>{4000.0, 1500.0, 1000.0};
    error.heading = 70.0;
    error.pitch = 15.0;
    error.fill_colour = "#60ffc000";
    error.colour = "#ffc08000";
    error.meridians = 1;
    objects.emplace_back("sphere ellipsoid", error);

    go::SphereItem balloon;
    balloon.lon = 15.3;
    balloon.lat = 68.2;
    balloon.alt = 2500.0;
    balloon.radius = 400.0;
    balloon.fill_colour = "#ffe8e8e8";
    balloon.colour = "";
    objects.emplace_back("sphere balloon", balloon);

    // Cones: a beam from the air on a target, with its footprint; a camera's
    // rectangle looking down ahead of an aircraft; a radar's sector on the ground, beyond a
    // minimum range; and an ellipse along a direction in ECEF, rolled
    go::ConeItem beam;
    beam.lon = 14.55;
    beam.lat = 68.05;
    beam.alt = 6000.0;
    beam.half_angle = 6.0;
    beam.range = 15000.0;
    beam.target = go::GeoPoint{14.7, 67.95, 0.0};
    beam.footprint = true;
    beam.footprint_colour = "#ffffd000";
    beam.footprint_fill_colour = "#70ffd000";
    objects.emplace_back("cone beam", beam);

    go::ConeItem camera;
    camera.lon = 15.95;
    camera.lat = 68.1;
    camera.alt = 4000.0;
    camera.shape = "rectangle";
    camera.half_angles = std::array<double, 2>{25.0, 15.0};
    camera.azimuth = 250.0;
    camera.elevation = -45.0;
    camera.range = 9000.0;
    camera.fill_colour = "#5020c0ff";
    camera.colour = "#ff20c0ff";
    camera.footprint = true;
    camera.footprint_colour = "#ff20c0ff";
    camera.footprint_fill_colour = "#4020c0ff";
    objects.emplace_back("cone camera", camera);

    go::ConeItem radar_cover;
    radar_cover.lon = 14.55;
    radar_cover.lat = 68.3;
    radar_cover.shape = "sector";
    radar_cover.sector_azimuths = {200.0, 340.0};
    radar_cover.sector_elevations = {0.0, 35.0};
    radar_cover.range = 10000.0;
    radar_cover.min_range = 2000.0;
    radar_cover.fill_colour = "#40c02080";
    radar_cover.colour = "#c0c02080";
    objects.emplace_back("cone radar", radar_cover);

    go::ConeItem directed;
    directed.lon = 15.25;
    directed.lat = 67.95;
    directed.alt = 500.0;
    directed.shape = "ellipse";
    directed.half_angles = std::array<double, 2>{14.0, 6.0};
    directed.roll = 20.0;
    directed.range = 7000.0;
    const gm::Enu enu = gm::enu_axes(directed.lon, directed.lat);
    const double up = 50.0 * std::numbers::pi / 180.0; // 50 degrees up, towards 30 degrees
    const double toward = 30.0 * std::numbers::pi / 180.0;
    const Vec3 d = (enu.east * std::sin(toward) + enu.north * std::cos(toward)) * std::cos(up) +
                   enu.up * std::sin(up);
    directed.direction = std::array<double, 3>{d.x, d.y, d.z};
    directed.fill_colour = "#5000a0a0";
    directed.colour = "#ff00a0a0";
    objects.emplace_back("cone directed", directed);
    return objects;
}

/// The images, south of the shapes:
/// the picture (a file; demo_picture.hpp draws one) on a box on the ground, on four corners
/// on the ground (turned and narrowed), and on a box in the air (3000 m above sea level),
/// seen through. None without a picture.
inline std::vector<std::pair<std::string, globe_objects::Item>>
image_objects(const std::string& picture) {
    namespace go = globe_objects;
    std::vector<std::pair<std::string, go::Item>> objects;
    if (picture.empty()) {
        return objects;
    }
    go::ImageItem ground;
    ground.image = picture;
    ground.box = std::array<double, 4>{15.6, 67.8, 16.1, 67.95};
    ground.opacity = 0.85;
    objects.emplace_back("image ground", ground);

    go::ImageItem turned;
    turned.image = picture;
    turned.corners = std::array<std::array<double, 2>, 4>{
        {{14.15, 67.97}, {14.5, 67.99}, {14.42, 67.8}, {14.22, 67.83}}};
    objects.emplace_back("image corners", turned);

    go::ImageItem air;
    air.image = picture;
    air.box = std::array<double, 4>{14.85, 67.78, 15.35, 67.9};
    air.alt = 3000.0;
    air.opacity = 0.7;
    objects.emplace_back("image air", air);
    return objects;
}

/// The grids, round the images:
/// cells regular in longitude and latitude on the ground (one without a level, one below
/// 0), a radar's rays and gates 2000 m up (smooth, gaps without an echo), a local frame's
/// metres on the ground (smooth), and cells given by their corners (one corner null).
inline std::vector<std::pair<std::string, globe_objects::Item>> grid_objects() {
    namespace go = globe_objects;
    namespace gg = globe_grids;
    std::vector<std::pair<std::string, go::Item>> objects;
    const std::vector<std::string> ramp = {"#c02060ff", "#c020c0ff", "#c020ff80",
                                           "#c0ffff20", "#c0ff8020", "#c0ff2020"};

    go::GridItem cells;
    cells.frame = gg::LonLatFrame{14.25, 67.725, 0.1, -0.05};
    cells.rows = 4;
    cells.cols = 8;
    for (int r = 0; r < cells.rows; ++r) {
        for (int c = 0; c < cells.cols; ++c) {
            cells.levels.push_back(static_cast<float>(c + r) / 10.0f);
        }
    }
    cells.levels[9] = std::numeric_limits<float>::quiet_NaN();
    cells.levels[30] = -1.0f;
    cells.colours = ramp;
    cells.below_colour = "#c0606060";
    objects.emplace_back("grid lonlat", cells);

    go::GridItem radar;
    radar.frame = gg::PolarFrame{15.75, 67.62, 500.0, 1000.0, 2.5, 5.0};
    radar.rows = 72;
    radar.cols = 15;
    for (int ray = 0; ray < radar.rows; ++ray) {
        for (int gate = 0; gate < radar.cols; ++gate) {
            const double a = ray * 5.0 * std::numbers::pi / 180.0;
            const double level = 0.5 + 0.4 * std::sin(2.0 * a) * std::cos(gate * 0.35);
            const bool echo = (ray / 6 + gate / 4) % 3 != 0;
            radar.levels.push_back(echo ? static_cast<float>(level)
                                        : std::numeric_limits<float>::quiet_NaN());
        }
    }
    radar.colours = ramp;
    radar.smooth = true;
    radar.alt = 2000.0;
    radar.opacity = 0.8;
    objects.emplace_back("grid radar", radar);

    go::GridItem local;
    local.frame = gg::LocalFrame{16.2, 68.1, 20.0, 1.0, -3750.0, -3750.0, 1500.0, 1500.0};
    local.rows = 6;
    local.cols = 6;
    for (int r = 0; r < local.rows; ++r) {
        for (int c = 0; c < local.cols; ++c) {
            local.levels.push_back(static_cast<float>((c * 7 + r * 3) % 10) / 10.0f);
        }
    }
    local.colours = ramp;
    local.smooth = true;
    objects.emplace_back("grid local", local);

    go::GridItem curved;
    gg::CornerFrame corners;
    for (int j = 0; j <= 3; ++j) {
        for (int i = 0; i <= 5; ++i) {
            corners.lons.push_back(14.6 + 0.1 * i + 0.03 * j);
            corners.lats.push_back(68.25 - 0.06 * j + 0.012 * std::sin(i * 1.2));
        }
    }
    corners.lons[5] = std::numeric_limits<double>::quiet_NaN(); // the top right corner
    curved.frame = corners;
    curved.rows = 3;
    curved.cols = 5;
    for (int k = 0; k < 15; ++k) {
        curved.levels.push_back(static_cast<float>(k) / 15.0f);
    }
    curved.colours = ramp;
    objects.emplace_back("grid corners", curved);
    return objects;
}

/// Where the model copies are seen all at once (the one in the air high in the picture).
inline constexpr double MODELS_VIEW[5] = {15.06, 67.93, 3500.0, 0.0,
                                          71.0}; // lon lat height heading tilt

/// The model copies, east of the shapes' view:
/// a launcher (a file; demo_model.hpp writes one) on the ground, twice, its turret
/// and rail turned differently; one seen through (a tint); one in the air, turned; drawn at
/// least 48 pixels across, but at most 300 times their size; and one 40 times its size,
/// without a minimum. None without a file.
inline std::vector<std::pair<std::string, globe_objects::Item>>
model_objects(const std::string& file) {
    namespace go = globe_objects;
    std::vector<std::pair<std::string, go::Item>> objects;
    if (file.empty()) {
        return objects;
    }
    const auto copy = [&](double lon, double lat, double heading) {
        go::ModelItem item;
        item.model = file;
        item.lon = lon;
        item.lat = lat;
        item.heading = heading;
        item.minimum_pixel_size = 48.0;
        item.maximum_scale = 300.0;
        return item;
    };
    go::ModelItem first = copy(15.0, 68.0, 30.0);
    first.nodes["turret"] = {40.0, 0.0, 0.0, {0.0, 0.0, 0.0}};
    first.nodes["rail"] = {0.0, 30.0, 0.0, {0.0, 0.0, 0.0}};
    objects.emplace_back("model launcher", first);

    go::ModelItem second = copy(15.04, 68.012, 300.0);
    second.nodes["turret"] = {-60.0, 0.0, 0.0, {0.0, 0.0, 0.0}};
    second.nodes["rail"] = {0.0, 10.0, 0.0, {0.0, 0.0, 0.0}};
    objects.emplace_back("model launcher 2", second);

    go::ModelItem seen = copy(15.08, 68.0, 90.0);
    seen.tint = "#90ffd040";
    objects.emplace_back("model seen through", seen);

    go::ModelItem air = copy(15.02, 67.975, 200.0);
    air.alt = 2500.0;
    air.pitch = 15.0;
    air.roll = 20.0;
    objects.emplace_back("model air", air);

    go::ModelItem large;
    large.model = file;
    large.lon = 15.12;
    large.lat = 68.03;
    large.heading = 250.0;
    large.scale = 40.0;
    large.nodes["rail"] = {0.0, 45.0, 0.0, {0.0, 0.0, 0.0}};
    objects.emplace_back("model large", large);
    return objects;
}

} // namespace mapglobe::demo
