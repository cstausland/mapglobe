// GlobeMath: WGS84 ellipsoid maths for the globe core.
//
// Units: lon/lat in degrees, heights and ECEF coordinates in metres. ECEF is WGS84
// (EPSG:4978); heights are above the ellipsoid. Functions that cannot find an answer
// return -1.0 (distances) or nothing (points), never throw.

#pragma once

#include <mapglobe/core/vec.hpp>

#include <optional>
#include <span>
#include <vector>

namespace mapglobe::globe_math {

constexpr double WGS84_A = 6378137.0;
constexpr double WGS84_F = 1.0 / 298.257223563;
constexpr double WGS84_B = WGS84_A * (1.0 - WGS84_F);
constexpr double WGS84_E2 = WGS84_F * (2.0 - WGS84_F);
constexpr Vec3 RADII = {WGS84_A, WGS84_A, WGS84_B};
constexpr Vec3 INV_RADII = {1.0 / WGS84_A, 1.0 / WGS84_A, 1.0 / WGS84_B};

struct Geodetic {
    double lon = 0.0;
    double lat = 0.0;
    double height = 0.0;
};

// ----------------------------------------------------------------- conversions

Vec3 geodetic_to_ecef_scalar(double lon, double lat, double height);
Geodetic ecef_to_geodetic_scalar(double x, double y, double z);
/// ECEF point -> (lon, lat, height).
Geodetic point_to_geodetic(Vec3 p);
/// (lon, lat, height) -> ECEF point.
Vec3 geodetic_point(double lon, double lat, double height);

/// The array form (GlobeMath.geodetic_to_ecef): lon, lat and heights of equal length,
/// or heights of length 1 for all.
std::vector<Vec3> geodetic_to_ecef(std::span<const double> lon, std::span<const double> lat,
                                   std::span<const double> heights);
/// The array form of ecef_to_geodetic.
std::vector<Geodetic> ecef_to_geodetic(std::span<const Vec3> points);

struct Enu {
    Vec3 east;
    Vec3 north;
    Vec3 up;
};
/// East, north and up unit vectors (ECEF) at lon/lat.
Enu enu_axes(double lon, double lat);
/// The geodetic up vector at lon/lat (GlobeMath.surface_normals, for one point).
Vec3 surface_normal(double lon, double lat);

/// Longitude into [-180, 180).
double wrap_lon(double lon);
/// Angle difference into [-180, 180).
double wrap_180(double angle);
/// Central angle in radians between two points on a sphere.
double geodesic_angle(double lon1, double lat1, double lon2, double lat2);

// ----------------------------------------------------------------- vectors, rays

/// v / |v|, or v itself when it is (nearly) zero.
Vec3 normalize(Vec3 v);
/// Distance along a ray (unit direction) to the ellipsoid grown by `height` (radii a +
/// height and b + height): the nearest hit in front of the origin, or -1.
double ray_ellipsoid(Vec3 origin, Vec3 direction, double height);
/// Distance along a ray (unit direction) to a sphere around the centre of ECEF, or -1.
double ray_sphere(Vec3 origin, Vec3 direction, double radius);
/// Rotation by `angle` radians about the unit vector `axis` (right hand).
Mat3 rotation_matrix(Vec3 axis, double angle);
/// OpenGL-style projection (clip z in -w..w, y up).
Mat4 perspective_gl(double fov_y_deg, double aspect, double z_near, double z_far);
/// 4x4 from a 3x3 rotation (the camera at the origin: relative to the eye).
Mat4 view_matrix_4(const Mat3& rotation);

// ----------------------------------------------------------------- horizon culling
// Cesium's ellipsoidal occluder (cesium.com/blog/2013/04/25/horizon-culling). Points are
// tested in "scaled space", where the ellipsoid is the unit sphere. Adapted from CesiumJS
// (EllipsoidalOccluder.js: computeMagnitude and isScaledSpacePointVisible), Copyright
// CesiumJS Contributors, Apache License 2.0. See THIRD_PARTY_NOTICES.md.

/// A point in scaled space that is hidden only when all `points` (ECEF) are, placed in
/// `direction`; nothing when there is none (a very large tile).
std::optional<Vec3> horizon_culling_point(std::span<const Vec3> points, Vec3 direction);
/// Is a scaled-space point hidden behind the ellipsoid, seen from (cx, cy, cz)? vh_mag2
/// is |camera|^2 - 1 in scaled space.
bool scaled_point_occluded(double cx, double cy, double cz, double vh_mag2, Vec3 point);
/// scaled_point_occluded for many points; NaN points are never hidden.
std::vector<bool> scaled_points_occluded(double cx, double cy, double cz, double vh_mag2,
                                         std::span<const Vec3> points);

} // namespace mapglobe::globe_math
