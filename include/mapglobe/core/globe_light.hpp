// GlobeLight: the sun, and the light settings.

#pragma once

#include <mapglobe/core/vec.hpp>

#include <optional>

namespace mapglobe::globe_light {

/// Unit vector from the Earth's centre towards the sun, in ECEF.
Vec3 sun_direction_ecef(double unix_seconds);

struct LonLat {
    double lon = 0.0;
    double lat = 0.0;
};
/// Where the sun is overhead, in degrees.
LonLat subsolar_point(double unix_seconds);

// "The sun follows the camera": the sun stands behind the viewer, over
// the left shoulder (this direction in view space: right, up, towards the viewer), at
// least MIN_FOLLOWING_ELEVATION degrees above the ground at the view's centre.
constexpr Vec3 SUN_FROM_VIEW = {-1.0, 1.0, 1.5};
constexpr double MIN_FOLLOWING_ELEVATION = 30.0;

/// The sun's direction (ECEF) when it follows the camera. view_rotation: ECEF to view
/// space (GlobeCamera::view_rotation); place: the ground at the view's centre (ECEF).
Vec3 sun_following_view(const Mat3& view_rotation, Vec3 place);

/// Owner: GlobeScene.
struct LightSettings {
    bool lit = false;               // false = flat colours, as on the 2D map
    double night_brightness = 0.35; // the night side is dimmed, not black: as the colour
                                    // looks, 0 (black) to 1 (as by day)
    std::optional<double> time_override; // unix seconds, UTC; nothing means "now"
    bool sun_follows_camera = false;     // light the side in view; the time does not matter
    bool shadows = true;                 // the sun's shadows, in the lit look
    double shadow_distance = 0.0;        // the view depth they end at (m); 0: automatic
};

/// For error messages: night_brightness and a layer's shading must be from 0 to 1.
bool valid_fraction(double value);

} // namespace mapglobe::globe_light
