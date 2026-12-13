#include <mapglobe/core/globe_math.hpp>

#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace mapglobe::globe_math {

// ----------------------------------------------------------------- conversions

Vec3 geodetic_to_ecef_scalar(double lon, double lat, double height) {
    const double lon_r = py::radians(lon);
    const double lat_r = py::radians(lat);
    const double sin_lat = std::sin(lat_r);
    const double cos_lat = std::cos(lat_r);
    const double n = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);
    return {(n + height) * cos_lat * std::cos(lon_r), (n + height) * cos_lat * std::sin(lon_r),
            (n * (1.0 - WGS84_E2) + height) * sin_lat};
}

Geodetic ecef_to_geodetic_scalar(double x, double y, double z) {
    const double p = std::hypot(x, y);
    double lat = std::atan2(z, p * (1.0 - WGS84_E2));
    for (int i = 0; i < 6; ++i) { // fixed point; the error shrinks by about e2 per step
        const double s = std::sin(lat);
        const double n = WGS84_A / std::sqrt(1.0 - WGS84_E2 * s * s);
        lat = std::atan2(z + WGS84_E2 * n * s, p);
    }
    const double s = std::sin(lat);
    const double n = WGS84_A / std::sqrt(1.0 - WGS84_E2 * s * s);
    const double height = p * std::cos(lat) + z * s - WGS84_A * WGS84_A / n;
    return {py::degrees(std::atan2(y, x)), py::degrees(lat), height};
}

Geodetic point_to_geodetic(Vec3 p) {
    return ecef_to_geodetic_scalar(p.x, p.y, p.z);
}

Vec3 geodetic_point(double lon, double lat, double height) {
    return geodetic_to_ecef_scalar(lon, lat, height);
}

std::vector<Vec3> geodetic_to_ecef(std::span<const double> lon, std::span<const double> lat,
                                   std::span<const double> heights) {
    std::vector<Vec3> out(lon.size());
    for (std::size_t i = 0; i < lon.size(); ++i) {
        const double h = heights.size() == 1 ? heights[0] : heights[i];
        out[i] = geodetic_to_ecef_scalar(lon[i], lat[i], h);
    }
    return out;
}

std::vector<Geodetic> ecef_to_geodetic(std::span<const Vec3> points) {
    std::vector<Geodetic> out(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        out[i] = point_to_geodetic(points[i]);
    }
    return out;
}

Enu enu_axes(double lon, double lat) {
    const double lon_r = py::radians(lon);
    const double lat_r = py::radians(lat);
    const double sin_lon = std::sin(lon_r);
    const double cos_lon = std::cos(lon_r);
    const double sin_lat = std::sin(lat_r);
    const double cos_lat = std::cos(lat_r);
    return {{-sin_lon, cos_lon, 0.0},
            {-sin_lat * cos_lon, -sin_lat * sin_lon, cos_lat},
            {cos_lat * cos_lon, cos_lat * sin_lon, sin_lat}};
}

Vec3 surface_normal(double lon, double lat) {
    const double lon_r = py::radians(lon);
    const double lat_r = py::radians(lat);
    const double cos_lat = std::cos(lat_r);
    return {cos_lat * std::cos(lon_r), cos_lat * std::sin(lon_r), std::sin(lat_r)};
}

double wrap_lon(double lon) {
    return py::mod(lon + 180.0, 360.0) - 180.0;
}

double wrap_180(double angle) {
    return py::mod(angle + 180.0, 360.0) - 180.0;
}

double geodesic_angle(double lon1, double lat1, double lon2, double lat2) {
    const double p1 = py::radians(lat1);
    const double p2 = py::radians(lat2);
    const double dl = py::radians(lon2 - lon1);
    const double s1 = std::sin((p2 - p1) * 0.5);
    const double s2 = std::sin(dl * 0.5);
    const double a = s1 * s1 + std::cos(p1) * std::cos(p2) * s2 * s2;
    return 2.0 * std::asin(std::min(1.0, std::sqrt(a)));
}

// ----------------------------------------------------------------- vectors, rays

Vec3 normalize(Vec3 v) {
    const double n = norm(v);
    if (n < 1e-300) {
        return v;
    }
    return v / n;
}

double ray_ellipsoid(Vec3 origin, Vec3 direction, double height) {
    const double ra = WGS84_A + height;
    const double rb = WGS84_B + height;
    const double ox = origin.x / ra;
    const double oy = origin.y / ra;
    const double oz = origin.z / rb;
    const double dx = direction.x / ra;
    const double dy = direction.y / ra;
    const double dz = direction.z / rb;
    const double a = dx * dx + dy * dy + dz * dz;
    const double b = 2.0 * (ox * dx + oy * dy + oz * dz);
    const double c = ox * ox + oy * oy + oz * oz - 1.0;
    const double disc = b * b - 4.0 * a * c;
    if (disc < 0.0) {
        return -1.0;
    }
    const double root = std::sqrt(disc);
    const double t0 = (-b - root) / (2.0 * a);
    const double t1 = (-b + root) / (2.0 * a);
    if (t0 > 0.0) {
        return t0;
    }
    if (t1 > 0.0) {
        return t1;
    }
    return -1.0;
}

double ray_sphere(Vec3 origin, Vec3 direction, double radius) {
    const double b = 2.0 * dot(origin, direction);
    const double c = dot(origin, origin) - radius * radius;
    const double disc = b * b - 4.0 * c;
    if (disc < 0.0) {
        return -1.0;
    }
    const double root = std::sqrt(disc);
    const double t0 = (-b - root) * 0.5;
    const double t1 = (-b + root) * 0.5;
    if (t0 > 0.0) {
        return t0;
    }
    if (t1 > 0.0) {
        return t1;
    }
    return -1.0;
}

Mat3 rotation_matrix(Vec3 axis, double angle) {
    const double x = axis.x;
    const double y = axis.y;
    const double z = axis.z;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double t = 1.0 - c;
    Mat3 r;
    r.m[0][0] = t * x * x + c;
    r.m[0][1] = t * x * y - s * z;
    r.m[0][2] = t * x * z + s * y;
    r.m[1][0] = t * x * y + s * z;
    r.m[1][1] = t * y * y + c;
    r.m[1][2] = t * y * z - s * x;
    r.m[2][0] = t * x * z - s * y;
    r.m[2][1] = t * y * z + s * x;
    r.m[2][2] = t * z * z + c;
    return r;
}

Mat4 perspective_gl(double fov_y_deg, double aspect, double z_near, double z_far) {
    const double f = 1.0 / std::tan(py::radians(fov_y_deg) * 0.5);
    Mat4 m;
    m.m[0][0] = f / aspect;
    m.m[1][1] = f;
    m.m[2][2] = (z_far + z_near) / (z_near - z_far);
    m.m[2][3] = 2.0 * z_far * z_near / (z_near - z_far);
    m.m[3][2] = -1.0;
    return m;
}

Mat4 view_matrix_4(const Mat3& rotation) {
    Mat4 m = Mat4::identity();
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m.m[i][j] = rotation.m[i][j];
        }
    }
    return m;
}

// ----------------------------------------------------------------- horizon culling

std::optional<Vec3> horizon_culling_point(std::span<const Vec3> points, Vec3 direction) {
    Vec3 d = mul(direction, INV_RADII);
    d = d / norm(d);
    double min_denominator = std::numeric_limits<double>::infinity();
    double magnitude = -std::numeric_limits<double>::infinity();
    for (const Vec3& point : points) {
        const Vec3 scaled = mul(point, INV_RADII);
        double mag2 = dot(scaled, scaled);
        double mag = std::sqrt(mag2);
        const Vec3 dir = scaled / mag;
        mag2 = std::max(mag2, 1.0);
        mag = std::max(mag, 1.0);
        const double cos_alpha = dot(dir, d);
        const double sin_alpha = norm(cross(dir, d));
        const double cos_beta = 1.0 / mag;
        const double sin_beta = std::sqrt(mag2 - 1.0) * cos_beta;
        const double denominator = cos_alpha * cos_beta - sin_alpha * sin_beta;
        min_denominator = std::min(min_denominator, denominator);
        magnitude = std::max(magnitude, 1.0 / denominator);
    }
    if (min_denominator <= 1e-9) {
        return std::nullopt;
    }
    return Vec3{d.x * magnitude, d.y * magnitude, d.z * magnitude};
}

bool scaled_point_occluded(double cx, double cy, double cz, double vh_mag2, Vec3 point) {
    const double vx = point.x - cx;
    const double vy = point.y - cy;
    const double vz = point.z - cz;
    const double vt_dot_vc = -(vx * cx + vy * cy + vz * cz);
    if (vh_mag2 < 0.0) {
        return vt_dot_vc > 0.0;
    }
    if (vt_dot_vc <= vh_mag2) {
        return false;
    }
    return vt_dot_vc * vt_dot_vc / (vx * vx + vy * vy + vz * vz) > vh_mag2;
}

std::vector<bool> scaled_points_occluded(double cx, double cy, double cz, double vh_mag2,
                                         std::span<const Vec3> points) {
    std::vector<bool> out(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        // NaN compares false, so NaN points are never hidden (as in numpy).
        out[i] = scaled_point_occluded(cx, cy, cz, vh_mag2, points[i]);
    }
    return out;
}

} // namespace mapglobe::globe_math
