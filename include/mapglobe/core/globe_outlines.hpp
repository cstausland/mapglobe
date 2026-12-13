// GlobeOutlines: ready-made outlines, as rings for the shapes
// there are: a circle, an ellipse, a sector and a ring with a hole round a centre, and the
// band of a corridor along paths. Each ring is closed (its first point again at its end),
// so it serves an open shape (a line, such as a range ring) as well as a closed one, which
// can lie on the ground, stand at an altitude or become a prism (globe_objects::ShapeItem).
//
// Distances are in metres on the WGS84 ellipsoid, azimuths in degrees clockwise from
// north, and every point of a ring gets the height `alt`. The circle, the ellipse and the
// sector are geodesic: a circle's points are `radius` from the centre along the geodesics
// from it, and an ellipse is laid out in the azimuthal equidistant plane round its centre
// (each point's distance and azimuth from the centre kept).
//
// A corridor is a band `width` wide along each path, cut square at its ends:
// 1. every segment is densified along the path's rule (globe_lines::densify_path), and each
//    point is moved half the width to each side, square to the path there, along
//    geodesics, keeping its height;
// 2. at a corner the outer side is joined round (an arc about the corner), mitred (the two
//    sides carried on until they meet, at most MITRE_LIMIT half-widths from the corner,
//    else bevelled) or bevelled (straight across); the inner side runs through the corner;
// 3. the bands are joined in a gnomonic plane round them with Clipper2 (non-zero winding),
//    so a tight turn, a path that crosses itself or two paths that cross leave no hole and
//    no loop. The points kept are the exact ones of 1 and 2; a point where two sides cross
//    takes its height from one of them, as it lies along it.
// Like a polygon, a corridor must reach no more than globe_polygons::MAX_RADIUS degrees
// from its centre (std::invalid_argument otherwise).

#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_outlines {

/// lon, lat, alt, as globe_objects has them.
using GeoPoint = std::array<double, 3>;
using Ring = std::vector<GeoPoint>;

constexpr double ARC_STEP = 2.0;     // degrees round the centre between an outline's points
constexpr int MIN_POINTS = 8;        // points round a whole outline, at the least
constexpr double CORNER_STEP = 10.0; // degrees between a round corner's points
constexpr double MITRE_LIMIT = 4.0;  // a mitre reaches at most this many half-widths out
constexpr double PATH_STEP = 0.1;    // degrees along a corridor's path between its points (as
                                     // globe_objects::DENSIFY_STEP)
/// How a corridor's outer side turns a corner.
constexpr const char* CORNERS[] = {"round", "mitre", "bevel"};

/// The points `radius` metres from (lon, lat), every `step` degrees round from north.
/// Throws std::invalid_argument for a radius or step not above 0, or a centre off the
/// globe.
Ring circle(double lon, double lat, double radius, double alt = 0.0, double step = ARC_STEP);

/// An ellipse round (lon, lat) with semi-axes in metres, the first of them along `azimuth`.
Ring ellipse(double lon, double lat, double semi_major, double semi_minor, double azimuth,
             double alt = 0.0, double step = ARC_STEP);

/// A sector (a pie): from the centre out to `radius`, round clockwise from `from_azimuth`
/// to `to_azimuth`, and back. With an inner radius, the part of a ring with a hole between
/// the two radii. Equal azimuths make a whole circle, which with an inner radius is refused
/// (an annulus is two rings).
Ring sector(double lon, double lat, double radius, double from_azimuth, double to_azimuth,
            double inner_radius = 0.0, double alt = 0.0, double step = ARC_STEP);

/// A ring with a hole: the outer circle and the inner one (even-odd: the hole).
std::vector<Ring> annulus(double lon, double lat, double radius, double inner_radius,
                          double alt = 0.0, double step = ARC_STEP);

/// The band `width` metres wide along each path (above), joined into rings (even-odd: holes
/// where the bands go round a space). corners: one of CORNERS. path: how the points are
/// joined (globe_lines::PATHS, but not "straight"). Paths of fewer than two distinct points
/// are left out.
std::vector<Ring> corridor(std::span<const Ring> paths, double width,
                           const std::string& corners = "round",
                           const std::string& path = "geodesic");

} // namespace mapglobe::globe_outlines
