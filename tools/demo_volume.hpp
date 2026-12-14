// A made-up 3D grid for the volume trial: storm cells and a layer of rain over Lofoten and
// the mountains east of it, as a 3D grid (Grid3DItem) in any of the three frames: lon/lat
// (400 x 300 cells of about 0.4 x 0.55 km, 40 layers of 250 m up to 10 km: 4.8 million
// cells), local (300 x 250 cells of 400 m, turned 30 degrees, the same layers) or polar, as
// a radar at VOLUME_RADAR sees it (360 rays, 400 gates of 250 m, 11 sweeps). The three
// sample the same storm, so they look alike where they overlap. Shared by the C++ demo and
// the snapshot tool.

#pragma once

#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_objects.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string>

namespace mapglobe::demo {

/// Where the volume is seen best: lon lat height heading tilt.
inline constexpr double VOLUME_VIEW[5] = {14.3, 67.45, 12000.0, 15.0, 74.0};
/// The made-up radar: lon, lat, its antenna's height.
inline constexpr double VOLUME_RADAR[3] = {14.8, 68.2, 400.0};
/// The trial's frames.
inline constexpr const char* VOLUME_FRAMES[] = {"lonlat", "local", "polar"};

/// The storm's level at a point (height above sea level, metres): NaN where it is too faint.
inline float storm_level(double lon, double lat, double h) {
    struct Storm {
        double lon, lat, radius, top, strength;
    };
    static constexpr Storm storms[] = {{14.2, 68.0, 9000.0, 9000.0, 1.0},
                                       {15.3, 68.4, 7000.0, 7500.0, 0.85},
                                       {16.2, 67.9, 12000.0, 6000.0, 0.7},
                                       {13.8, 68.7, 5000.0, 5000.0, 0.9}};
    const double metres_lon = 111320.0 * std::cos(lat * std::numbers::pi / 180.0);
    // Patches of light rain from 1.5 to 4 km
    double level =
        h > 1500.0 && h < 4000.0 ? 0.1 + 0.1 * std::sin(lon * 9.0) * std::sin(lat * 23.0) : 0.0;
    for (const Storm& s : storms) {
        const double dx = (lon - s.lon) * metres_lon;
        const double dy = (lat - s.lat) * 110540.0;
        // Leaning with the wind as it rises
        const double lean = h * 0.4;
        const double d2 = ((dx - lean) * (dx - lean) + dy * dy) / (s.radius * s.radius);
        const double profile = h < s.top ? 1.0 : std::exp(-(h - s.top) / 600.0);
        level = std::max(level, s.strength * std::exp(-d2) * profile *
                                    (0.85 + 0.15 * std::sin(h / 700.0 + dx / 3000.0)));
    }
    return level < 0.12 ? std::numeric_limits<float>::quiet_NaN()
                        : static_cast<float>(std::min(level, 1.0));
}

/// "#aarrggbb" of colour parts 0 to 1.
inline std::string volume_colour(double r, double g, double b, double a) {
    const auto byte = [](double v) {
        return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
    };
    char text[10];
    std::snprintf(text, sizeof text, "#%02x%02x%02x%02x", byte(a), byte(r), byte(g), byte(b));
    return text;
}

/// The storm as a 3D grid in a frame: "lonlat", "local" or "polar".
inline globe_objects::Grid3DItem trial_volume(const std::string& frame = "lonlat") {
    globe_objects::Grid3DItem v;
    v.colours = {volume_colour(0.55, 0.75, 1.0, 0.03), volume_colour(0.2, 0.8, 0.3, 0.1),
                 volume_colour(0.95, 0.9, 0.2, 0.3), volume_colour(1.0, 0.55, 0.1, 0.55),
                 volume_colour(0.9, 0.1, 0.1, 0.85)};
    v.opacity_distance = 1000.0;
    v.smooth = true;
    if (frame == "polar") {
        globe_grids::PolarFrame p;
        p.center_lon = VOLUME_RADAR[0];
        p.center_lat = VOLUME_RADAR[1];
        p.range0 = 125.0;
        p.drange = 250.0;
        p.azimuth0 = 0.5;
        p.dazimuth = 1.0;
        v.frame = p;
        v.rows = 360;
        v.cols = 400;
        v.elevations = {0.5, 1.5, 2.5, 3.5, 4.5, 6.0, 8.0, 10.0, 13.0, 16.0, 20.0};
        v.beam_width = 1.0;
        v.alt = VOLUME_RADAR[2];
        for (const double elevation : v.elevations) {
            for (int ray = 0; ray < v.rows; ++ray) {
                for (int gate = 0; gate < v.cols; ++gate) {
                    const auto [s, h] =
                        globe_grids3d::beam_point(p.range0 + gate * p.drange, elevation);
                    const globe_lines::LonLat at = globe_lines::wgs84_forward(
                        p.center_lon, p.center_lat, p.azimuth0 + ray * p.dazimuth, s);
                    v.levels.push_back(storm_level(at.lon, at.lat, v.alt + h));
                }
            }
        }
        return v;
    }
    for (int k = 0; k < 40; ++k) {
        v.heights.push_back(125.0 + 250.0 * k);
    }
    if (frame == "local") {
        globe_grids::LocalFrame l;
        l.origin_lon = VOLUME_RADAR[0];
        l.origin_lat = VOLUME_RADAR[1];
        l.azimuth = 30.0;
        l.x0 = -59800.0;
        l.y0 = -49800.0;
        l.dx = 400.0;
        l.dy = 400.0;
        v.frame = l;
        v.cols = 300;
        v.rows = 250;
    } else {
        v.frame = globe_grids::LonLatFrame{13.0, 67.5, 0.01, 0.005};
        v.cols = 400;
        v.rows = 300;
    }
    const globe_grids::GridFrame cells(v.frame, v.rows, v.cols);
    for (const double h : v.heights) {
        for (int row = 0; row < v.rows; ++row) {
            for (int col = 0; col < v.cols; ++col) {
                const auto [lon, lat] = cells.cell_lonlat(col, row);
                v.levels.push_back(storm_level(lon, lat, h));
            }
        }
    }
    return v;
}

} // namespace mapglobe::demo
