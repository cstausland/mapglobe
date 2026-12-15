// GlobeDrape: lines and fills on the ground, draped on the terrain.
//
// With terrain, what lies on the ground is not drawn at height 0. For each surface tile
// drawn, the part of it inside the tile is cut at the tile mesh's triangles and placed on
// them, so that it lies on the very surface drawn, at that surface's level of detail. A
// drape is made once for a tile's mesh and a set (globe_tiles::Drape), and drawn with the
// set's style; the line and mesh sets draw them (LineSets, MeshSets).
//
// - Lines run straight in longitude and latitude between their densified points, as the
//   tile's texture coordinates do. They are cut where they cross the tile's edges and its
//   triangles' edges, and each cut point is placed in its triangle's plane. A run of
//   pieces is one polyline of instance rows, joined where the pieces meet. It ends square
//   at the line's own ends, as lines do, and flat at the tile's edges (a SEAM row), where
//   the next tile's piece goes on.
// - Fills: each triangle, as a polygon in longitude and latitude, clipped to each of the
//   tile's triangles it covers; a tile triangle wholly inside is the mesh's own. A
//   triangle with a pole as a corner, or around a pole, becomes the quadrilateral it is
//   in longitude and latitude.

#pragma once

#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace mapglobe::globe_drape {

constexpr float BLANK_ROW = 1e30f;       // as globe_lines::BLANK: the end of a line (square)
constexpr float SEAM_ROW = 2e30f;        // the edge of a tile: the line goes on in the next one
constexpr std::size_t GROUP_ITEMS = 256; // segments or triangles per group, for culling

/// A box in degrees. Its longitudes are those of the items in it, unwrapped (west may be
/// below -180 and east above 180).
struct Box {
    double west = 0.0;
    double east = 0.0;
    double south = 0.0;
    double north = 0.0;
};

/// The groups of a set's items that may lie in a tile, by their boxes: (group, shift),
/// the shift (0 or +-360 degrees) bringing the group's longitudes to the tile's.
std::vector<std::pair<std::size_t, double>> groups_in(std::span<const Box> boxes, const Box& tile);

/// A line set on the ground, ready to be draped: its segments in line order, each from
/// (lon_a, lat_a) to (lon_b, lat_b) (lon_b unwrapped from lon_a), with the metres along
/// its part at both ends, and its measures there (empty: none); joined: it goes on from
/// the segment before.
struct GroundLines {
    std::vector<double> lon_a;
    std::vector<double> lat_a;
    std::vector<double> lon_b;
    std::vector<double> lat_b;
    std::vector<double> dist_a;
    std::vector<double> dist_b;
    std::vector<double> measure_a;
    std::vector<double> measure_b;
    std::vector<std::uint8_t> joined;
    std::vector<std::vector<std::uint32_t>> groups; // segment numbers, ascending
    std::vector<Box> boxes;                         // of each group

    std::size_t size() const { return lon_a.size(); }
};

/// Segments from point indices: segment k runs from point first[k] to first[k] + 1.
/// measures: one per point, or none.
GroundLines ground_lines(std::span<const double> lons, std::span<const double> lats,
                         std::span<const std::size_t> first, std::span<const double> dist_a,
                         std::span<const double> dist_b, std::span<const double> measures = {});

struct DrapedLines {
    /// Line instance rows (LINE_INSTANCE_FLOATS each): a blank row, the pieces and the
    /// BLANK_ROW and SEAM_ROW rows between runs, and one such row at the end. The rows
    /// between runs are drawn too, and line.vert leaves them out.
    std::vector<float> rows;
    int count = 0; // instances to draw: all rows but the first and the last; 0 for none
};

/// The pieces of the lines that lie in the tile, on its grid's triangles.
DrapedLines drape_lines(const globe_tiles::TerrainGrid& grid, const GroundLines& lines);

/// A fill on the ground, ready to be draped: each triangle as a polygon in longitude and
/// latitude (three corners, or four for one that meets or goes round a pole), longitudes
/// unwrapped from its first corner.
struct GroundFill {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<std::uint32_t> starts; // each polygon's first corner
    std::vector<std::vector<std::uint32_t>> groups;
    std::vector<Box> boxes;
    std::vector<Box> polygon_boxes;

    std::size_t size() const { return starts.size(); }
};

/// A fill from its triangles' points (ECEF, near the ellipsoid) and corners.
GroundFill ground_fill(std::span<const Vec3> points,
                       std::span<const std::array<std::uint32_t, 3>> triangles);

struct DrapedMesh {
    std::vector<Vec3> points;
    std::vector<Vec3> normals;
    std::vector<std::array<std::uint32_t, 3>> triangles;
    // Below the edges on each side of the tile (globe_tiles::SIDE_...)
    std::array<std::vector<std::array<std::uint32_t, 3>>, 4> skirts;
};

/// The parts of the fill that lie in the tile, on its grid's triangles; and below their
/// edges on the tile's sides, skirts as deep as the tile's. Where a neighbour of another
/// level is lower, they fill the crack as the tile's own skirts do; drawn on every side,
/// they would show (pulled towards the eye) as a darker line along each side, so only
/// the sides that may crack draw them (SurfaceTiles::crack_sides), pulled only as far as
/// they must be (globe_chunks::fitted_pull).
DrapedMesh drape_fill(const globe_tiles::TerrainGrid& grid, const GroundFill& fill);

} // namespace mapglobe::globe_drape
