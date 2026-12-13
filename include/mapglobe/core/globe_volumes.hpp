// GlobeVolumes: the geometry of volumes: a local frame
// at a place, kept in double, turned by heading, pitch and roll, and in it the surfaces and
// outline rings of an ellipsoid and of a cone, the cone's footprint on the Earth, and the
// outline of a surface seen from above. globe_objects makes the parts of a SphereItem and a
// ConeItem from them; the models use the same frame.
//
// Turning: a frame's axes are right, front and up, which are east, north and
// up before it is turned. heading turns it clockwise seen from above (the front from north
// towards east), then pitch raises the front, then roll lowers the right side, each about
// the axes as already turned.

#pragma once

#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <string>
#include <vector>

namespace mapglobe::globe_volumes {

constexpr int SLICES = 96;       // an ellipsoid's surface round its up axis
constexpr int STACKS = 48;       // and from its bottom to its top
constexpr int RING_POINTS = 128; // points round an outline ring
constexpr int MAX_RINGS = 64;    // outline rings of each kind, at most
/// A cone's shapes (Cone).
constexpr const char* CONE_SHAPES[] = {"circle", "ellipse", "rectangle", "sector"};
constexpr int CONE_POINTS = 128;       // directions round a circle's or an ellipse's edge (a
                                       // rectangle: a quarter of them along each side)
constexpr double CONE_STEP = 2.0;      // degrees between directions over a cone's end and
                                       // along a sector's edges, at most
constexpr double FOOTPRINT_STEP = 0.5; // degrees between the directions a footprint follows

/// right, front, up (unit vectors in a frame's east-north-up axes) after turning.
struct Axes {
    Vec3 right;
    Vec3 front;
    Vec3 up;
};
Axes turned(double heading, double pitch, double roll);

/// A place with turned axes, ECEF.
struct Frame {
    Vec3 origin;
    Vec3 right;
    Vec3 front;
    Vec3 up;
    /// The point x metres right, y in front and z up from the origin.
    Vec3 at(double x, double y, double z) const;
    /// The same as a direction (not moved to the origin).
    Vec3 direction(double x, double y, double z) const;
};
/// The frame at (lon, lat, height above the ellipsoid), turned as above.
Frame local_frame(double lon, double lat, double height, double heading = 0.0, double pitch = 0.0,
                  double roll = 0.0);

/// Triangles with their own normals (ECEF).
struct Surface {
    std::vector<Vec3> points;
    std::vector<Vec3> normals;
    std::vector<globe_meshes::Triangle> triangles;
};
/// The ellipsoid of radii (right, front, up; metres) at the frame's origin: `slices` round
/// and `stacks` from bottom to top, with the normals of the curved surface, pointing out.
Surface ellipsoid_surface(const Frame& frame, const std::array<double, 3>& radii,
                          int slices = SLICES, int stacks = STACKS);

/// Outline rings on the same ellipsoid, closed (the first point again at the end): `rings`
/// round it at evenly spaced heights between its bottom and top (1: round the middle), and
/// `meridians` over its top, evenly turned from the front (1: through the front and back).
std::vector<std::vector<Vec3>>
ellipsoid_rings(const Frame& frame, const std::array<double, 3>& radii, int rings, int meridians);

/// The outline of the ellipsoid seen from straight above its centre (an ellipse): its
/// semi-axes (metres) and the azimuth of the longer one (degrees clockwise from north, 0 to
/// 180). For a 2D map.
struct FlatEllipse {
    double semi_major = 0.0;
    double semi_minor = 0.0;
    double azimuth = 0.0;
};
FlatEllipse seen_from_above(const std::array<double, 3>& radii, double heading, double pitch,
                            double roll);

/// A frame at origin (ECEF) whose front is `direction` (ECEF, any length above 0), its right
/// side level (across the local up there; east when the front is straight up or down), then
/// turned by roll about the front (the right side down): a cone's centre line set by a
/// target or a direction. The same frame as local_frame's for the same front and roll.
Frame frame_along(const Vec3& origin, const Vec3& direction, double roll = 0.0);

/// What a cone covers, in its frame (the apex, the front its centre line): from
/// min_range metres (0: the apex) to range, the far end (and the near end) a spherical cap
/// about the apex, in the directions of its shape (CONE_SHAPES):
/// - "circle": within half_angles[0] of the front (below 180 degrees);
/// - "ellipse" and "rectangle": within an ellipse or a rectangle where they cut a plane
///   across the front, half_angles across (towards the right) and up (each below 90);
/// - "sector": azimuths from and to (clockwise from the front, about up; equal: all round)
///   and elevations from and to (above the right-front plane, -90 to 90), so that a sector
///   in a frame not turned is about the local horizon (a radar's coverage).
struct Cone {
    std::string shape = "circle";
    std::array<double, 2> half_angles = {10.0, 10.0};
    std::array<double, 2> azimuths = {-30.0, 30.0};
    std::array<double, 2> elevations = {0.0, 30.0};
    double range = 10000.0;
    double min_range = 0.0;
};
/// Throws std::invalid_argument for a cone that is not as above.
void check_cone(const Cone& cone);

/// The cone's surface: its far end, its sides and (with a minimum range) its near end, with
/// the normals of each, pointing out.
Surface cone_surface(const Frame& apex, const Cone& cone);
/// Its edges as lines (ECEF; a closed one's first point again at its end): the rim of its
/// far end (and of its near end), and lines along its sides from the apex (or the minimum
/// range) to the far end: at the corners of a rectangle or a sector (not all round), and
/// `side_lines` evenly round a circle or an ellipse, the first towards the right.
std::vector<std::vector<Vec3>> cone_edges(const Frame& apex, const Cone& cone, int side_lines);
/// Where the cone meets the ellipsoid grown by `level` metres (globe_math::ray_ellipsoid),
/// as seen from the apex: the points it hits first within the range and beyond the minimum
/// range, out to the horizon, as rings of points on that surface (ECEF, closed; holes as
/// further rings, read even-odd), FOOTPRINT_STEP degrees of direction apart at most. None
/// when the apex is not above the surface, or the cone does not reach it.
std::vector<std::vector<Vec3>> cone_footprint(const Frame& apex, const Cone& cone,
                                              double level = 0.0);

/// The outline of a surface seen from straight above: the shadow of its triangles on the
/// ellipsoid, as rings of points on it (ECEF, closed; holes as further rings). None for a
/// surface reaching more than globe_polygons::MAX_RADIUS degrees from its centre.
std::vector<std::vector<Vec3>> outline_from_above(const Surface& surface);

} // namespace mapglobe::globe_volumes
