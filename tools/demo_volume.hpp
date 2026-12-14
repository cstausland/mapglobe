// A made-up 3D grid for the volume trial: storm cells and a layer of rain over Lofoten and
// the mountains east of it, 400 x 300 cells of about 0.4 x 0.55 km and 40 layers of 250 m
// up to 10 km (4.8 million cells). Shared by the C++ demo and the snapshot tool.

#pragma once

#include <mapglobe/core/globe_grids3d.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace mapglobe::demo {

/// Where the volume is seen best: lon lat height heading tilt.
inline constexpr double VOLUME_VIEW[5] = {14.3, 67.45, 12000.0, 15.0, 74.0};

inline globe_grids3d::Volume trial_volume() {
    globe_grids3d::Volume v;
    v.cols = 400;
    v.rows = 300;
    v.frame = {13.0, 67.5, 0.01, 0.005};
    for (int k = 0; k < 40; ++k) {
        v.heights.push_back(125.0 + 250.0 * k);
    }
    struct Storm {
        double lon, lat, radius, top, strength;
    };
    const Storm storms[] = {{14.2, 68.0, 9000.0, 9000.0, 1.0},
                            {15.3, 68.4, 7000.0, 7500.0, 0.85},
                            {16.2, 67.9, 12000.0, 6000.0, 0.7},
                            {13.8, 68.7, 5000.0, 5000.0, 0.9}};
    v.levels.resize(static_cast<std::size_t>(v.cols) * v.rows * 40);
    std::size_t at = 0;
    for (int layer = 0; layer < 40; ++layer) {
        const double h = v.heights[static_cast<std::size_t>(layer)];
        for (int row = 0; row < v.rows; ++row) {
            const double lat = v.frame.lat0 + row * v.frame.dlat;
            const double metres_lon = 111320.0 * std::cos(lat * std::numbers::pi / 180.0);
            for (int col = 0; col < v.cols; ++col) {
                const double lon = v.frame.lon0 + col * v.frame.dlon;
                // Patches of light rain from 1.5 to 4 km
                double level = h > 1500.0 && h < 4000.0
                                   ? 0.1 + 0.1 * std::sin(lon * 9.0) * std::sin(lat * 23.0)
                                   : 0.0;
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
                v.levels[at++] = level < 0.12 ? std::numeric_limits<float>::quiet_NaN()
                                              : static_cast<float>(std::min(level, 1.0));
            }
        }
    }
    v.colours = {{0.55, 0.75, 1.0, 0.03},
                 {0.2, 0.8, 0.3, 0.1},
                 {0.95, 0.9, 0.2, 0.3},
                 {1.0, 0.55, 0.1, 0.55},
                 {0.9, 0.1, 0.1, 0.85}};
    v.opacity_distance = 1000.0;
    v.smooth = true;
    return v;
}

} // namespace mapglobe::demo
