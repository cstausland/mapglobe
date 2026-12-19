// GlobeGrids: coloured cells on the globe, as the 2D map's
// GeoGridItem draws them: rows x cols cells placed by a frame, each with a level that picks
// its colour from a colour table. Drawn by the surface pipeline (mode SURFACE_MODE_GRID), as
// images are (globe_images): on the ground, a draw on each surface tile under the grid
// (draped on the terrain); in the air, a mesh of its own.
//
// - The frames are those of a 2D map's grids: cells regular in longitude and
//   latitude, in metres of a local azimuthal equidistant frame, by range and azimuth from a
//   centre (radar data), or given by their corners. A cell (col, row) is centred on the
//   fractional position (col, row).
// - The colours as there: a level of 0 to 1 takes colours[floor(level x n)] of the n
//   colours (the last above 1), a level below 0 below_colour, NaN none (not drawn). smooth:
//   where a cell has a value, the levels of the four nearest cells that have one are blended
//   (bilinear) before the colour is taken (not for a corner frame).
// - One RGBA8 texture holds what the shader needs (GridTexture): the levels (float32 bits),
//   the colour table, and on the ground, for a frame that is not regular in longitude and
//   latitude, a raster in longitude and latitude of where the cells are (a local or corner
//   frame: the cell positions; a polar frame: east and north metres from its centre, whose
//   range and azimuth the shader takes).
// - In the air: a mesh over the cells whose points carry their cell positions, so that the
//   cells' edges are exact in the cell positions whatever the mesh's steps.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace mapglobe::globe_grids {

constexpr double WRAP_TOLERANCE = 1e-6;        // degrees: columns or rays this near 360 close round
constexpr int TEXTURE_WIDTH = 2048;            // a grid's texture: texels across
constexpr int RASTER_POINTS = 129;             // a local or polar frame's raster: points each way
constexpr int CORNER_RASTER = 8;               // a corner frame's raster: about this many points a
                                               // cell each way
constexpr int MAX_RASTER = 1024;               // a raster: at most this many points each way
constexpr int MESH_MIN_STEPS = 32;             // in the air: a mesh of at least this many steps
constexpr int MESH_MAX_STEPS = 128;            // each way, and at most this many
constexpr double MESH_DEGREES = 0.5;           // steps of at most this much of the Earth between
constexpr double MESH_AZIMUTH = 3.0;           // and of at most this many degrees round a polar
                                               // frame's centre
constexpr int MAX_COLOURS = TEXTURE_WIDTH - 1; // in a colour table (and the below colour)
constexpr int RASTER_NONE = 0;                 // the draw's s, t are the cell position
constexpr int RASTER_CELLS = 1;                // the raster holds cell positions
constexpr int RASTER_POLAR = 2;                // the raster holds east and north metres

/// Cells regular in longitude/latitude, north up: cell (col, row) centred on lon0 + col x
/// dlon, lat0 + row x dlat (spacings may be negative). Exactly 360 degrees of columns close
/// round; longitudes are taken round from the middle of the gap between the grid's edges.
struct LonLatFrame {
    double lon0 = 0.0;
    double lat0 = 0.0;
    double dlon = 1.0;
    double dlat = -1.0;
};
/// Cells regular in x/y metres of a local azimuthal equidistant frame round the origin: +x
/// along azimuth, +y to its right (y_sign 1) or left (-1); cell (col, row) centred on x0 +
/// col x dx, y0 + row x dy.
struct LocalFrame {
    double origin_lon = 0.0;
    double origin_lat = 0.0;
    double azimuth = 0.0;
    double y_sign = 1.0;
    double x0 = 0.0;
    double y0 = 0.0;
    double dx = 1000.0;
    double dy = 1000.0;
};
/// Cells by ground range and azimuth from a centre (radar data, levels[ray][gate]): column
/// col the range bin centred on range0 + col x drange metres (geodesic), row the ray
/// centred on azimuth0 + row x dazimuth degrees (negative: anticlockwise). Exactly 360
/// degrees of rays close round; azimuths are taken round from the middle of the gap after
/// the last ray.
struct PolarFrame {
    double center_lon = 0.0;
    double center_lat = 0.0;
    double range0 = 500.0;
    double drange = 1000.0;
    double azimuth0 = 0.5;
    double dazimuth = 1.0;
};
/// Cells given by their corners (curvilinear grids): (rows + 1) x (cols + 1) longitudes and
/// latitudes, row by row, NaN where a corner is null; cell (col, row) has the corners [row]
/// [col], [row][col + 1], [row + 1][col + 1] and [row + 1][col], its edges straight in
/// longitude and latitude, its longitudes taken from its corner [row][col]. A cell with a
/// NaN corner is not drawn.
struct CornerFrame {
    std::vector<double> lons;
    std::vector<double> lats;
};
using Frame = std::variant<LonLatFrame, LocalFrame, PolarFrame, CornerFrame>;
/// The frames' names, in Frame's order.
constexpr const char* FRAMES[] = {"lonlat", "local", "polar", "corners"};

/// Where a grid's cells are. Throws std::invalid_argument for a frame that is not as
/// described (a spacing of 0, corners that are not (rows + 1) x (cols + 1), among others),
/// or fewer than one row or column.
class GridFrame {
public:
    GridFrame(Frame frame, int rows, int cols);

    const Frame& frame() const { return frame_; }
    std::string kind() const { return FRAMES[frame_.index()]; }
    bool corners() const { return frame_.index() == 3; }
    int rows() const { return rows_; }
    int cols() const { return cols_; }
    long long cells() const { return static_cast<long long>(rows_) * cols_; }
    bool wrap_cols() const { return wrap_cols_; }
    bool wrap_rows() const { return wrap_rows_; }
    /// A lon/lat frame's: where its longitudes are taken round from.
    double seam() const { return seam_; }
    /// A polar frame's: degrees from where its azimuths are taken round to azimuth0.
    double azimuth_start() const;

    /// The fractional cell position (fx, fy) at a longitude and latitude; NaN for a corner
    /// frame, whose cells are found in its raster.
    std::array<double, 2> cell_position(double lon, double lat) const;
    /// The longitude and latitude at a fractional cell position (a corner frame: bilinear
    /// between its cell's corners, the nearest cell's outside; NaN where one is NaN).
    std::array<double, 2> cell_lonlat(double fx, double fy) const;
    /// The nearest cell (col, row) to a fractional position, round the seam of a frame that
    /// closes round; nothing outside the grid.
    std::optional<std::pair<int, int>> cell_at(double fx, double fy) const;
    /// A corner frame's cell has its four corners (any other frame's: true).
    bool has_corners(int col, int row) const;
    /// The cells' longitude/latitude bounds: west, south, east, north, west -180 to 180,
    /// east up to west + 360; -180 to 180 for cells all the way round, and to a pole that
    /// is in a cell. A local or polar frame's are a little wider than its cells; nothing for
    /// a corner frame without a cell that has its four corners.
    std::optional<std::array<double, 4>> bounds() const;

private:
    Frame frame_;
    int rows_;
    int cols_;
    bool wrap_cols_ = false;
    bool wrap_rows_ = false;
    double seam_ = 0.0; // a lon/lat frame's
    double gap_ = 0.0;  // a polar frame's
};

/// The longitudes that intervals (lo, hi; hi - lo below 360) cover: west, east, the widest
/// gap between them left out (west -180 to 180, east above it), or -180 and 180 when they
/// leave none.
std::array<double, 2> lon_cover(std::vector<std::array<double, 2>> spans);

/// Where a frame that is not regular in longitude and latitude puts its cells, at points in
/// longitude and latitude: width x height points over bounds (west, south, east, north; the
/// first point at the north west), row by row, two floats each (NaN for none): a local or
/// corner frame's cell positions (kind RASTER_CELLS), a polar frame's east and north metres
/// from its centre (RASTER_POLAR, whose range and azimuth are taken from them).
struct FrameRaster {
    int kind = RASTER_NONE;
    int width = 0;
    int height = 0;
    std::array<double, 4> bounds{};
    std::vector<std::array<float, 2>> values;

    std::array<float, 2>& at(int i, int j) {
        return values[static_cast<std::size_t>(j) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(i)];
    }
    bool set(int i, int j) const {
        return !std::isnan(values[static_cast<std::size_t>(j) * static_cast<std::size_t>(width) +
                                  static_cast<std::size_t>(i)][0]);
    }
    double lon(int i) const { return bounds[0] + i * (bounds[2] - bounds[0]) / (width - 1); }
    double lat(int j) const { return bounds[3] - j * (bounds[3] - bounds[1]) / (height - 1); }
};
/// A frame's raster: RASTER_POINTS each way for a local or polar frame, about CORNER_RASTER
/// a cell each way for a corner frame; none (RASTER_NONE) for a lon/lat frame, and for a
/// corner frame without a cell that has its four corners.
FrameRaster frame_raster(const GridFrame& frame);

/// A grid's texture (RGBA8, TEXTURE_WIDTH across, top row first) and where its parts are in
/// it, each read in texels left to right and row by row from its first row:
/// - the levels, from row 0: one texel a cell (row x cols + col), a level's float32 bits
///   (little endian; 0xffffffff for none, and for a corner frame's cell without its four
///   corners);
/// - the colour table, row table_row: the n colours and then the below colour (straight
///   alpha; clear for none);
/// - on the ground, unless raster_kind is RASTER_NONE: the raster, from row raster_row:
///   raster_width x raster_height points over raster_bounds (west, south, east, north; the
///   first point at the north west), row by row, two texels each (two float32s;
///   0xffffffff for none).
struct GridTexture {
    globe_images::Pixels pixels;
    int table_row = 0;
    int colours = 0;
    int raster_kind = RASTER_NONE;
    int raster_row = 0;
    int raster_width = 0;
    int raster_height = 0;
    std::array<double, 4> raster_bounds{};

    /// A cell's level (row x cols + col), as the shader reads it; nothing for none.
    std::optional<float> level(long long cell) const;
    /// A raster point's two values; nothing for none.
    std::optional<std::array<float, 2>> raster_point(int i, int j) const;
    /// The raster's values at a longitude and latitude, bilinear between the four points
    /// round it, as the shader takes them; nothing where one of them has none, or outside.
    std::optional<std::array<double, 2>> raster_at(double lon, double lat) const;
};

/// A grid's texture: levels (rows x cols, row by row; NaN: none), colours (0 to 1 each; 1 to
/// MAX_COLOURS of them) and the below colour; on the ground, the raster a frame that is not
/// regular in longitude and latitude needs there.
GridTexture grid_texture(const GridFrame& frame, std::span<const float> levels,
                         std::span<const globe_device::Rgba> colours,
                         const globe_device::Rgba& below, bool ground);
/// Write the levels (rows x cols, row by row; NaN: none) into a grid's texture, as
/// grid_texture does, and nothing else. Throws std::invalid_argument for a count that is not
/// rows x cols.
void put_levels(GridTexture& texture, const GridFrame& frame, std::span<const float> levels);

/// The colour (its index in the table) of a level as the 2D map takes it: floor(level x n)
/// clipped to the last colour, n (the below colour) below 0; nothing for NaN.
std::optional<int> colour_index(float level, int colours);
/// A smooth grid's level at a fractional position (the 2D map's blend_levels): bilinear
/// between the four nearest cells, those without a value left out (and those outside, but
/// across the seam of a frame that closes round); nothing where none of them has one.
std::optional<float> blended_level(const GridFrame& frame, const GridTexture& texture, double fx,
                                   double fy);

/// A grid's mesh in the air: width x height points (their longitudes, -180 to 180, and
/// latitudes, NaN for none; their cell positions), row by row, and which of the quads
/// between them are drawn ((width - 1) x (height - 1), row by row). A corner frame: its
/// corners, and the cells with all four; any other: a lattice over its cells,
/// MESH_MIN_STEPS to MESH_MAX_STEPS steps each way, MESH_DEGREES (and round a polar
/// frame's centre MESH_AZIMUTH) each, between those.
struct GridMesh {
    int width = 0;
    int height = 0;
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> fx;
    std::vector<double> fy;
    std::vector<std::uint8_t> quads;
};
GridMesh grid_mesh(const GridFrame& frame);

/// The surface pipeline's floats 28 to 43 for a grid (clip, fill, cap_north, cap_south):
/// (cols, rows, wrap_cols, wrap_rows), (smooth, the raster's kind, table_row, n),
/// (raster_row, raster_width, raster_height, a polar frame's azimuth_start), and on the
/// ground a polar frame's (range0, drange, azimuth0, dazimuth) or a lon/lat frame's (the
/// least cell position a turn from its seam gives, the cell positions in a turn), else 0.
/// ground: the draw's s, t are the texture's raster position (RASTER_NONE: a lon/lat
/// frame's cell position, from a longitude a turn either way); else the cell position.
std::array<double, 16> grid_constants(const GridFrame& frame, const GridTexture& texture,
                                      bool smooth, bool ground);

/// One grid of an object: on the ground drawn by the surface's tiles (its mesh only says
/// where it is, for culling), else its mesh at the heights given (one for each of its
/// points). Owner: globe_images::ImageSets.
class GridPart : public globe_images::SurfacePart {
public:
    GridPart(globe_chunks::SetId id, GridFrame frame, std::vector<float> levels,
             std::span<const globe_device::Rgba> colours, const globe_device::Rgba& below,
             bool smooth, double opacity, const GridMesh& mesh, std::span<const double> heights,
             bool ground);

    GridFrame frame;
    std::vector<float> levels;
    bool smooth = false;
    GridTexture made; // its texture's pixels and layout

    /// The cell with a value nearest a fractional position: its index (row x cols + col).
    std::optional<long long> cell_with_value(double fx, double fy) const;
    /// Its levels given anew (rows x cols, row by row; NaN: none): its texture's levels are
    /// written again, and their rows marked for the device (changed_rows); nothing else is
    /// made again. Throws std::invalid_argument for a count that is not rows x cols.
    void set_levels(std::span<const float> new_levels);

    const globe_images::Pixels* own_pixels() const override { return &made.pixels; }
    globe_tiles::GroundImage ground_image(int texture) const override;
    void air_row(globe_device::Row& row) const override;
    std::optional<long long> hit_ground(double lon, double lat) const override;
    std::optional<long long> hit_air(double s, double t) const override;
};

} // namespace mapglobe::globe_grids
