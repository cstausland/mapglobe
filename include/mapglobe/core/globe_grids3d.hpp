// GlobeGrids3D: 3D grids of values over the globe, drawn as clouds: a block of cells in
// longitude, latitude and height, each with a level that picks its colour from a colour
// table as a grid's does (globe_grids), seen through as far as the colours' opacity says.
//
// - The levels go to the device as a 3D texture of RGBA8 texels (texels): a level of -1 to
//   1 as 16 bits, its high byte in red and its low byte in green, times the coverage (1
//   where the cell has a value, 0 where it is NaN), and the coverage in blue. Filtering is
//   linear, so the filtered red and green still make the filtered 16-bit value: red and
//   green over blue is the mean level of the neighbours that have one, and blue fades the
//   edges.
// - A second texture (table, RGBA8, TABLE_WIDTH texels wide): row 0 the colours with the
//   below colour after them; row 1 the layer position (0 the first layer's centre) at
//   TABLE_WIDTH heights evenly from the bottom to the top, as float32 bits, so that the
//   shader finds a height's layer with two reads.
// - The volume pipeline draws a rectangle round the volume on the screen; each pixel's ray
//   is marched through the volume's box (bounds), from the slice's near cut to its far cut,
//   the ground or an object, whichever comes first: the camera's depth pass
//   (camera_depth_pass) draws the slice's opaque draws again into a depth target, which
//   the volume pipeline reads.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/vec.hpp>

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_grids3d {

constexpr int TABLE_WIDTH = 2048;             // the table texture's width
constexpr int MAX_COLOURS = TABLE_WIDTH - 1;  // in a colour table (and the below colour)
constexpr int MAX_CELLS_ALONG = 2048;         // cells along any axis
constexpr std::int64_t MAX_CELLS = 1LL << 25; // cells in all (128 MB of texels)
constexpr int MAX_STEPS = 512;                // steps along a pixel's ray at most
constexpr int MAX_STEPS_SOFTWARE = 64;        // on a device that draws on the CPU
constexpr double STEP_CELLS = 0.5;            // steps of about half a cell along the ray

/// A volume in a lon/lat frame: cols x rows x layers cells, cell (col, row, layer) centred
/// on the frame's (col, row) at heights[layer] metres above the ellipsoid (increasing, at
/// least two). levels[layer][row][col]: 0 to 1 takes colours[floor(level x n)] of the n
/// colours (the last at 1), below 0 the below colour, NaN none. A colour's opacity is
/// that of opacity_distance metres of it. smooth: the levels are blended between the
/// cells' centres (else each cell is one colour).
struct Volume {
    globe_grids::LonLatFrame frame;
    int cols = 0;
    int rows = 0;
    std::vector<double> heights;
    std::vector<float> levels;
    std::vector<globe_device::Rgba> colours;
    globe_device::Rgba below = {0.0, 0.0, 0.0, 0.0};
    bool smooth = true;
    double opacity_distance = 1000.0;

    int layers() const { return static_cast<int>(heights.size()); }
};

/// Throws std::invalid_argument for a volume that is not as described or too large.
void check(const Volume& volume);

/// A level as 16 bits: -1 to 1 (beyond: clamped) evenly onto 0 to 65535.
std::uint16_t level_bits(float level);
/// The 3D texture's texels (4 bytes a cell, in the levels' order).
std::vector<std::uint8_t> texels(const Volume& volume);
/// The table texture's texels: TABLE_WIDTH x TABLE_ROWS, 4 bytes each.
constexpr int TABLE_ROWS = 2;
std::vector<std::uint8_t> table(const Volume& volume);
/// The volume's lower and upper edge (half a layer below the first layer's centre and
/// above the last's), metres above the ellipsoid.
std::pair<double, double> vertical_edges(const Volume& volume);
/// The fractional layer at a height (piecewise linear between the layers' centres, and
/// beyond the first and last as the layers next to them).
double layer_at(const Volume& volume, double height);

/// A box round the volume: centre (ECEF), axes (the rows: east, north and up at the
/// volume's middle) and half its size along them, metres. cell: a cell's size along each
/// axis at the middle (the thinnest layer's), metres.
struct Bounds {
    Vec3 centre;
    Mat3 axes = Mat3::identity();
    Vec3 half;
    Vec3 cell;
};
Bounds bounds(const Volume& volume);
/// The box's corners (ECEF).
std::vector<Vec3> corners(const Bounds& box);

/// The draw row of a volume in a slice (volume.frag has the layout). rect: the screen
/// rectangle drawn, in the device's clip space (x0, y0, x1, y1).
globe_device::Row volume_row(const Volume& volume, const Bounds& box, Vec3 eye,
                             const globe_device::DepthSlice& slice,
                             const std::array<double, 4>& rect,
                             const globe_device::DeviceCapabilities& caps, bool depth);

/// The pass that draws a slice's opaque draws (the surface, opaque meshes and models)
/// again into a depth target, with their own rows (the shadow pipelines, depth only), for
/// the volume pipeline to read where its rays stop. Each surface tile once.
globe_device::RenderPass camera_depth_pass(const globe_device::DepthSlice& slice, int target);

/// The volumes in the scene and their textures.
class VolumeSet {
public:
    struct Entry {
        Volume volume;
        Bounds box;
        int texture = 0;
        int table = 0;
        bool visible = true;
    };
    std::map<std::string, Entry> entries;
    std::vector<int> retired; // textures to destroy at the next upload

    /// Add or replace a volume (checked first).
    void set(const std::string& id, Volume volume);
    void remove(const std::string& id);
    bool empty() const { return entries.empty(); }
    /// Destroy the retired textures and make the missing ones.
    void upload(globe_device::RenderDevice& device);
    /// The volumes in view into the slices they reach, after what is there (drawn last).
    /// depth_targets: the camera's depth target of each slice (empty: none). Returns
    /// whether any was added.
    bool build_draws(const globe_camera::GlobeCamera& camera, Vec3 eye,
                     std::vector<globe_device::DepthSlice>& slices,
                     std::span<const int> depth_targets,
                     const globe_device::DeviceCapabilities& caps);
    void gpu_lost();
};

} // namespace mapglobe::globe_grids3d
