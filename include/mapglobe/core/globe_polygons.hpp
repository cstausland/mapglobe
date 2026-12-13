// GlobePolygons: polygon fills and prisms on the ellipsoid. earcut.hpp for the
// triangulation.
//
// A polygon is a list of rings with an even-odd fill, as on the 2D map: rings inside an
// odd number of others are holes. Following the globe (the default):
// 1. the rings are densified along their path (as lines: geodesic, rhumb or lonlat);
// 2. the rings are grouped into outer rings with their holes;
// 3. the points are projected to a plane, gnomonic around the polygon's centre: straight
//    lines there are great circles. A square grid of points is laid over the inside, with
//    cell diagonals of `step`; the cells well inside get two triangles each, and earcut
//    triangulates the band between the rings and those cells. Polygons with heights that
//    differ from point to point skip the grid;
// 4. the triangles are made Delaunay in that plane (edge flips), then edges longer than
//    `step` are split at their middle, in turn, until none is left. Very large polygons
//    get longer edges, to stay near TARGET_TRIANGLES;
// 5. every point is placed on the ellipsoid at its height, and lifted by the sag of its
//    longest edge, so no flat triangle dips under the height it stands for.
// `straight` polygons skip 1, 4 and 5: flat triangles between the given points in space.
// Polygons reaching more than MAX_RADIUS degrees from their centre are refused
// (std::invalid_argument; split them first).
//
// The kernels follow the first version's numpy ones step by step, in the same order, so
// the meshes come out as in the shared test cases. Those products went through BLAS, so
// their last bits depend on the machine; the decisions below have margins well above
// that.

#pragma once

#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_polygons {

constexpr double MAX_RADIUS = 80.0;        // degrees from the polygon's centre (below 90)
constexpr int MAX_PASSES = 64;             // edge splitting passes
constexpr int FLIP_PASSES = 4096;          // Delaunay flip passes (a safety cap)
constexpr double TARGET_TRIANGLES = 20000; // large polygons get longer edges than `step`
constexpr double MAX_CELLS = 250000;       // grid cells over a polygon's box; more: larger
constexpr double GRID_MARGIN = 0.999;      // grid diagonals a little shorter than the edges

using XY = std::array<double, 2>;
using Index = std::int64_t;
using Tri = std::array<Index, 3>;
/// A point's heights: (height, unused), or (bottom, top) for a prism.
using Level = std::array<double, 2>;

std::vector<Vec3> unit_directions(std::span<const Vec3> points);
/// Where rays from the Earth's centre in these directions meet the ellipsoid.
std::vector<Vec3> on_ellipsoid(std::span<const Vec3> directions);

/// A gnomonic plane around the centre of a set of ECEF points: great circles are straight
/// lines there.
class Plane {
public:
    /// Throws std::invalid_argument for points around the Earth's centre, or reaching more
    /// than MAX_RADIUS degrees from their centre.
    explicit Plane(std::span<const Vec3> points);

    Vec3 centre;
    Vec3 east;
    Vec3 north;

    std::vector<XY> project(std::span<const Vec3> points) const;
    /// Directions (not unit) of plane points from the Earth's centre.
    std::vector<Vec3> directions(std::span<const XY> xy) const;
};

/// Gnomonic coordinates of ECEF points around their centre.
std::vector<XY> local_plane(std::span<const Vec3> points);

/// Even-odd test of one point against one ring (not closed).
bool point_in_ring(double px, double py, std::span<const XY> ring);
double ring_area(std::span<const XY> ring);

struct RingGroup {
    Index outer = 0;
    std::vector<Index> holes;
};
/// Even-odd nesting: outer rings with their holes, rings by number.
std::vector<RingGroup> group_rings(std::span<const XY> xy, std::span<const Index> starts,
                                   std::span<const Index> ends);

/// earcut on each outer ring with its holes, without triangles of no area, with
/// T-junctions on the rings closed (split_at_points).
std::vector<Tri> triangulate(std::span<const XY> xy, std::span<const Index> starts,
                             std::span<const Index> ends);

/// Fan out triangles with an edge (one without a neighbour) running through one of
/// `points`, from the far corner through those points.
std::vector<Tri> split_at_points(std::span<const XY> xy, std::vector<Tri> triangles,
                                 std::span<const Index> points);

/// Each ring point's next point (open rings: the last runs back to the first).
std::vector<Index> following_points(std::size_t count, std::span<const Index> starts,
                                    std::span<const Index> ends);

/// A grid of flags per cell: ny rows (from y0 up) of nx.
struct Cells {
    Index ny = 0;
    Index nx = 0;
    std::vector<std::uint8_t> on;

    Cells(Index ny_, Index nx_) : ny(ny_), nx(nx_), on(static_cast<std::size_t>(ny_ * nx_), 0) {}
    bool at(Index j, Index i) const { return on[static_cast<std::size_t>(j * nx + i)] != 0; }
    void set(Index j, Index i, bool value) {
        on[static_cast<std::size_t>(j * nx + i)] = value ? 1 : 0;
    }
    bool any() const;
    Index count() const;
};

/// Even-odd: whether the centre of each grid cell is inside the rings.
Cells inside_cells(std::span<const XY> xy, std::span<const Index> following, double x0, double y0,
                   double cell, Index nx, Index ny);
/// The grid cells a ring passes through and their eight neighbours.
Cells near_ring_cells(std::span<const XY> xy, std::span<const Index> following, double x0,
                      double y0, double cell, Index nx, Index ny);
/// Drop cells until no two cells touch at a corner only.
Cells without_pinches(Cells cells);
/// The outlines of a set of grid cells (none touching at a corner only), as loops of
/// corner numbers j (nx + 1) + i.
std::vector<std::vector<Index>> cell_outlines(const Cells& cells);

struct GridTriangulation {
    std::vector<XY> grid; // numbered after the ring points
    std::vector<Tri> triangles;
};
/// Triangles over ring points (open rings) and a square grid of points (side `cell`) well
/// inside them.
GridTriangulation grid_triangulation(std::span<const XY> xy, std::span<const Index> starts,
                                     std::span<const Index> ends, double cell);

double orientation(const XY& a, const XY& b, const XY& c);
std::vector<double> orientation(std::span<const XY> xy, std::span<const Tri> triangles);
/// The same triangles, each turned counter-clockwise in the plane.
std::vector<Tri> counter_clockwise(std::span<const XY> xy, std::span<const Tri> triangles);
/// For each half-edge 3 t + k (corner k to corner k + 1 of triangle t), the half-edge
/// running the other way in the neighbouring triangle, or -1 on a ring.
std::vector<Index> half_edge_twins(std::span<const Tri> triangles, std::size_t count);
/// Flip shared edges until every pair of neighbours is Delaunay in the plane. dirty: the
/// triangles to test first (empty: all). At most `passes` passes. Triangles
/// counter-clockwise.
std::vector<Tri> delaunay_flips(std::span<const XY> xy, std::vector<Tri> triangles, int passes,
                                std::vector<std::uint8_t> dirty = {});

struct Refined {
    std::vector<Vec3> flat;
    std::vector<Level> levels;
    std::vector<Tri> triangles;
    std::size_t kept = 0; // split_pass: the triangles left as they were come first
};
/// Split every edge longer than max_length (metres) that is the longest of a triangle at
/// its middle, on its great circle and on the ellipsoid, with the mean of the end levels.
Refined split_pass(std::vector<Vec3> flat, std::vector<Level> levels, std::vector<Tri> triangles,
                   double max_length);
/// Delaunay flips and edge splits in turn, until no edge is longer than max_length.
Refined refine(std::vector<Vec3> flat, std::vector<Level> levels, std::vector<Tri> triangles,
               double max_length, const Plane& plane);
/// Per point, the sag of its longest edge.
std::vector<double> edge_lift(std::span<const Vec3> flat, std::span<const Tri> triangles);

/// The densified rings (each closed).
struct Rings {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> alts;
    std::vector<std::int64_t> starts;
};

/// A triangulated polygon. points: ECEF at their heights, lifted; top_points: the same at
/// the top height of a prism; heights (of points); rings; ring_points: the mesh point of
/// each ring point, for outlines and walls that meet the fill exactly.
struct PolygonMesh {
    std::vector<Vec3> points;
    std::optional<std::vector<Vec3>> top_points;
    std::vector<globe_meshes::Triangle> triangles;
    std::vector<double> heights;
    Rings rings;
    std::vector<Index> ring_points;
};

/// The fill of rings (each closed: its last point repeats its first) along `path`
/// ("geodesic", "rhumb", "lonlat" or "straight"), with edges of at most `step` degrees
/// following the globe. alts: one per point, or one for all. top: a prism's top height.
PolygonMesh polygon_mesh(std::span<const double> lons, std::span<const double> lats,
                         std::span<const double> alts, std::span<const std::int64_t> starts,
                         const std::string& path, double step,
                         std::optional<double> top = std::nullopt);

/// The summed area of triangles (square metres).
double triangle_area(std::span<const Vec3> points,
                     std::span<const globe_meshes::Triangle> triangles);

} // namespace mapglobe::globe_polygons
