#include <mapglobe/core/globe_light.hpp>

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>

namespace mapglobe::globe_light {

namespace gm = globe_math;

Vec3 sun_direction_ecef(double unix_seconds) {
    const double days = unix_seconds / 86400.0 + 2440587.5 - 2451545.0; // days since J2000.0
    const double mean_anomaly = py::radians(py::mod(357.529 + 0.98560028 * days, 360.0));
    const double mean_longitude = py::mod(280.459 + 0.98564736 * days, 360.0);
    const double ecliptic_longitude =
        py::radians(mean_longitude + 1.915 * std::sin(mean_anomaly) +
                    0.020 * std::sin(2.0 * mean_anomaly));
    const double obliquity = py::radians(23.439 - 0.00000036 * days);
    const double right_ascension =
        std::atan2(std::cos(obliquity) * std::sin(ecliptic_longitude), std::cos(ecliptic_longitude));
    const double declination = std::asin(std::sin(obliquity) * std::sin(ecliptic_longitude));
    const double sidereal = py::radians(py::mod(280.46061837 + 360.98564736629 * days, 360.0));
    const double lon = right_ascension - sidereal; // longitude of the subsolar point
    return {std::cos(declination) * std::cos(lon), std::cos(declination) * std::sin(lon),
            std::sin(declination)};
}

LonLat subsolar_point(double unix_seconds) {
    const Vec3 d = sun_direction_ecef(unix_seconds);
    return {py::degrees(std::atan2(d.y, d.x)), py::degrees(std::asin(std::max(-1.0, std::min(1.0, d.z))))};
}

Vec3 sun_following_view(const Mat3& view_rotation, Vec3 place) {
    const Vec3 v = SUN_FROM_VIEW / norm(SUN_FROM_VIEW);
    const Vec3 sun = transpose(view_rotation) * v; // view space to ECEF
    const double n = norm(place);
    if (!(n > 0.0)) {
        return sun;
    }
    const gm::Geodetic g = gm::point_to_geodetic(place);
    const Vec3 up = gm::surface_normal(g.lon, g.lat);
    const double lowest = std::sin(py::radians(MIN_FOLLOWING_ELEVATION));
    const double elevation = dot(sun, up);
    if (elevation >= lowest) {
        return sun;
    }
    // Raised to the lowest elevation, keeping its bearing; straight up from the screen's
    // top when it has none
    Vec3 level = sun - up * elevation;
    if (norm(level) < 1e-9) {
        level = view_rotation.row(1) - up * dot(view_rotation.row(1), up);
    }
    level = gm::normalize(level);
    return gm::normalize(level * std::sqrt(1.0 - lowest * lowest) + up * lowest);
}

bool valid_fraction(double value) {
    return value >= 0.0 && value <= 1.0;
}

} // namespace mapglobe::globe_light
