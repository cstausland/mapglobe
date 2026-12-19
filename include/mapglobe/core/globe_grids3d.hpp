// GlobeGrids3D: 3D grids of values over the globe, drawn as clouds (globe_objects'
// Grid3DItem): cells placed by a grid's frame (globe_grids: regular in longitude and
// latitude, in metres of a local frame, or by range and azimuth from a radar), in layers at
// given heights, or for a radar in sweeps at given elevations. Each cell's level picks its
// colour from a colour table as a grid's does, seen through as far as the colours' opacity
// says.
//
// - The levels go to the device as a 3D texture of RGBA8 texels (texels): a level of -1 to
//   1 as 16 bits, its high byte in red and its low byte in green, times the coverage (1
//   where the cell has a value, 0 where it is NaN), and the coverage in blue. Filtering is
//   linear, so the filtered red and green still make the filtered 16-bit value: red and
//   green over blue is the mean level of the neighbours that have one, and blue fades the
//   edges. A frame that closes round has its last cell again before its first and its first
//   after its last, so filtering blends them across the seam.
// - A second texture (table, RGBA8, TABLE_WIDTH texels wide): row 0 the colours with the
//   below colour after them; row 1 the vertical position (layer_at) at TABLE_WIDTH points
//   evenly over the vertical range (vertical_range), as 16 bits of (position + 0.5) /
//   layers, high byte in red and low byte in green, read filtered linearly; from row
//   RASTER_ROW, a local or polar frame's raster (globe_grids::FrameRaster), two float32s a
//   point, as a grid's.
// - A radar's (polar frame's) columns are slant ranges along its beams, which bend with the
//   4/3 Earth (beam_point, beam_at); its rows are its rays, its layers its sweeps. Values
//   reach half the beam width beyond the lowest and the highest sweep.
// - Heights are drawn as objects' are: height_offset + height_scale x the height above the
//   ellipsoid (sea level at the volume's middle, and the vertical exaggeration).
// - The volume pipeline draws a rectangle round the volume on the screen; each pixel's ray
//   is marched through the volume's box (bounds, round the cells that have a value), from
//   the slice's near cut to its far cut, the ground or an object, whichever comes first:
//   the camera's depth pass (camera_depth_pass) draws the slice's opaque draws again into a
//   depth target, which the volume pipeline reads.
// - Its colours are its own, unlit, in both looks; in the lit look the volume pipeline sees
//   them through the haze, as the meshes are, at the depth the ray's opacity gathered at on
//   average.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_outlines.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::globe_grids3d {

constexpr int TABLE_WIDTH = 2048;             // the table texture's width
constexpr int RASTER_ROW = 2;                 // the table's first row of the raster
constexpr int MAX_COLOURS = TABLE_WIDTH - 1;  // in a colour table (and the below colour)
constexpr int MAX_CELLS_ALONG = 2048;         // cells along any axis
constexpr std::int64_t MAX_CELLS = 1LL << 25; // cells in all (128 MB of texels)
constexpr int MAX_STEPS = 512;                // steps along a pixel's ray at most
constexpr int MAX_STEPS_SOFTWARE = 64;        // on a device that draws on the CPU
constexpr double STEP_CELLS = 0.5;            // steps of about half a cell along the ray
constexpr int BOUNDS_STEPS = 32;              // the box: points on each face, this many each way
constexpr double RADAR_EARTH_RADIUS = 6371000.0; // the 4/3 Earth's radius before 4/3, metres
constexpr double RADAR_K = 4.0 / 3.0;
constexpr double PICK_OPACITY = 0.5;   // a pick: where a ray's opacity reaches this
constexpr double FOOTPRINT_STEP = 0.1; // degrees along a footprint's edge between its points
constexpr int FRAME_LONLAT = 0; // the frame's kind in a draw row (globe_grids::Frame's index)
constexpr int FRAME_LOCAL = 1;
constexpr int FRAME_POLAR = 2;

/// A volume: cols x rows x layers cells placed by `frame` (a LonLatFrame, LocalFrame or
/// PolarFrame), levels[layer][row][col]. Not a polar frame: layer k centred at heights[k]
/// metres (increasing, at least two; no elevations). A polar frame (a radar): column col the
/// gate at slant range range0 + col x drange along the beam, row the ray at azimuth0 + row x
/// dazimuth, layer k the sweep at elevations[k] degrees above the horizon (increasing, at
/// least one; no heights), beam_width degrees wide, from the antenna at height `antenna`.
/// Heights are drawn height_offset + height_scale x them above the ellipsoid. A level of 0
/// to 1 takes colours[floor(level x n)] of the n colours (the last at 1), below 0 the below
/// colour, NaN none. A colour's opacity is that of opacity_distance metres of it, true metres
/// (height_scale draws the volume taller, not denser). smooth: the levels are blended between
/// the cells' centres (else each cell is one colour).
struct Volume {
    globe_grids::Frame frame = globe_grids::LonLatFrame{};
    int cols = 0;
    int rows = 0;
    std::vector<double> heights;
    std::vector<double> elevations;
    double beam_width = 1.0;
    double antenna = 0.0;
    double height_offset = 0.0;
    double height_scale = 1.0;
    std::vector<float> levels;
    std::vector<globe_device::Rgba> colours;
    globe_device::Rgba below = {0.0, 0.0, 0.0, 0.0};
    bool smooth = true;
    double opacity_distance = 1000.0;

    bool polar() const { return frame.index() == FRAME_POLAR; }
    int layers() const { return static_cast<int>(polar() ? elevations.size() : heights.size()); }
};

/// Throws std::invalid_argument for a volume that is not as described or too large (a
/// corner frame among others). levels: how many levels it has (when left out, its levels'
/// size), to check one without them.
void check(const Volume& volume, std::optional<std::size_t> levels = std::nullopt);

/// A level as 16 bits: -1 to 1 (beyond: clamped) evenly onto 0 to 65535.
std::uint16_t level_bits(float level);
/// The 3D texture's size: cols, rows and layers, two more along the axis that closes round
/// (wrap: 0 none, 1 columns, 2 rows).
std::array<int, 3> texture_size(const Volume& volume, int wrap = 0);
/// The 3D texture's texels (4 bytes a cell, in the levels' order), with the axis that closes
/// round padded by a cell at each end: the last cell before the first, the first after the
/// last.
std::vector<std::uint8_t> texels(const Volume& volume, int wrap = 0);

/// The vertical range: heights (metres) half a layer below the first layer's centre and
/// above the last's; a polar frame's elevations (degrees) half the beam width below the
/// first sweep and above the last.
std::pair<double, double> vertical_range(const Volume& volume);
/// The fractional layer at a height (a polar frame: the sweep at an elevation): piecewise
/// linear between the layers' centres, -0.5 and layers - 0.5 at the vertical range's ends,
/// and beyond them as the layers next to them.
double layer_at(const Volume& volume, double vertical);
/// The height (a polar frame: elevation) at a fractional layer, layer_at's inverse.
double vertical_at(const Volume& volume, double layer);

/// The 4/3 Earth: a beam's point at slant range `range` (metres) and `elevation` (degrees):
/// its ground range (metres, along the Earth from under the antenna) and its height above
/// the antenna.
std::array<double, 2> beam_point(double range, double elevation);
/// The slant range and elevation (degrees) of the beam that reaches ground range s at
/// height h above the antenna, beam_point's inverse.
std::array<double, 2> beam_at(double ground_range, double height);

/// The fractional cell (col, row, layer) at a point, its height drawn (above the
/// ellipsoid), as the shader finds it; a frame that closes round is taken round to -0.5
/// up to its cells - 0.5.
Vec3 cell_position(const Volume& volume, double lon, double lat, double height);
/// The point (ECEF, drawn) at a fractional cell, cell_position's inverse.
Vec3 cell_point(const Volume& volume, double col, double row, double layer);

/// The table texture's rows: the colours, the vertical position, and a local or polar
/// frame's raster (none: kind RASTER_NONE).
int table_rows(const globe_grids::FrameRaster& raster);
/// The table texture's texels: TABLE_WIDTH x table_rows, 4 bytes each.
std::vector<std::uint8_t> table(const Volume& volume, const globe_grids::FrameRaster& raster);

/// The cells that have a value: the least and the greatest col, row and layer; nothing for
/// none.
std::optional<std::array<std::array<int, 3>, 2>> cells_with_values(const Volume& volume);

/// A box round the cells that have a value: centre (ECEF), axes (the rows: east, north and
/// up at the volume's middle, a radar's centre) and half its size along them, metres. cell:
/// a cell's size along each axis at the middle, metres (a lon/lat frame's columns, rows and
/// thinnest layer; a local frame's least spacing and thinnest layer; a polar frame's gate
/// length). Nothing when no cell has a value.
struct Bounds {
    Vec3 centre;
    Mat3 axes = Mat3::identity();
    Vec3 half;
    Vec3 cell;
};
std::optional<Bounds> bounds(const Volume& volume);
/// The box's corners (ECEF).
std::vector<Vec3> corners(const Bounds& box);

/// What a volume's draw rows need of its frame, worked out once.
struct Layout {
    int kind = FRAME_LONLAT;
    int wrap = 0;                    // the axis whose cells close round: 0 none, 1 columns, 2 rows
    double middle = 0.0;             // a lon/lat frame: the middle column's longitude (degrees)
    double turn = 0.0;               // a lon/lat frame: columns in 360 degrees
    double azimuth_start = 0.0;      // a polar frame: globe_grids::GridFrame::azimuth_start
    globe_grids::FrameRaster raster; // a local or polar frame's
};
Layout layout(const Volume& volume);

/// The draw row of a volume in a slice (volume.frag has the layout). rect: the screen
/// rectangle drawn, in the device's clip space (x0, y0, x1, y1).
globe_device::Row volume_row(const Volume& volume, const Layout& layout, const Bounds& box,
                             Vec3 eye, const globe_device::DepthSlice& slice,
                             const std::array<double, 4>& rect,
                             const globe_device::DeviceCapabilities& caps, bool depth);

/// The pass that draws a slice's opaque draws (the surface, opaque meshes and models)
/// again into a depth target, with their own rows (the depth pipelines), for the volume
/// pipeline to read where its rays stop, and the range pipeline the distances. Each surface
/// tile once.
globe_device::RenderPass camera_depth_pass(const globe_device::DepthSlice& slice, int target);

/// Where a ray through a volume gathers PICK_OPACITY of opacity, as the volume pipeline
/// draws it (each step at its middle): the distance along the ray (metres), and the cell
/// there, of those the step reads that have a value the one that weighs most (smooth: of the
/// eight round it; else the nearest), with its index in the levels.
struct RayHit {
    double distance = 0.0;
    int col = 0;
    int row = 0;
    int layer = 0;
    long long index = 0; // (layer x rows + row) x cols + col
};
/// The ray: from origin along the unit vector direction (ECEF), stopped at max_distance
/// (the ground or an object). Nothing where it does not gather that much before.
std::optional<RayHit> ray_hit(const Volume& volume, const Layout& layout, const Bounds& box,
                              Vec3 origin, Vec3 direction, double max_distance);

/// The ground under a volume, as rings of longitude, latitude and 0 (closed): a lon/lat or
/// local frame's outer edge, in pieces of at most FOOTPRINT_STEP degrees (a frame of 360
/// degrees of columns: the band between its edges' latitudes); a polar frame's beams on the
/// 4/3 Earth, from where the highest reaches the ground nearest to where the lowest reaches
/// it furthest: a circle, a ring with a hole (two rings) or, without 360 degrees of rays, a
/// sector.
std::vector<globe_outlines::Ring> footprint(const Volume& volume);

/// The volumes in the scene and their textures.
class VolumeSet {
public:
    struct Entry {
        Volume volume;
        Layout layout;
        std::optional<Bounds> box; // nothing: no cell has a value
        int texture = 0;
        int table = 0;
        bool visible = true;
    };
    std::map<std::string, Entry> entries;
    std::vector<int> retired; // textures to destroy at the next upload

    /// Add or replace a volume (checked first). A replaced volume with the same levels keeps
    /// its 3D texture (only its table is made again) and its visibility.
    void set(const std::string& id, Volume volume);
    void remove(const std::string& id);
    void set_visible(const std::string& id, bool on);
    bool empty() const { return entries.empty(); }
    /// Destroy the retired textures and make the missing ones.
    void upload(globe_device::RenderDevice& device);
    /// The nearest shown volume where a ray gathers PICK_OPACITY before max_distance
    /// (ray_hit): its id and where.
    std::optional<std::pair<std::string, RayHit>> hit(Vec3 origin, Vec3 direction,
                                                      double max_distance) const;
    /// The volumes in view into the slices they reach, after what is there (drawn last), far
    /// to near by their boxes' middles.
    /// depth_targets: the camera's depth target of each slice (empty: none). Returns
    /// whether any was added.
    bool build_draws(const globe_camera::GlobeCamera& camera, Vec3 eye,
                     std::vector<globe_device::DepthSlice>& slices,
                     std::span<const int> depth_targets,
                     const globe_device::DeviceCapabilities& caps);
    void gpu_lost();
};

} // namespace mapglobe::globe_grids3d
