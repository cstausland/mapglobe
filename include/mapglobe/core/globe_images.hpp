// GlobeImages: pictures on the globe: an image file on a
// longitude/latitude box or on four corners, on the ground (draped on the terrain) or at an
// altitude, with an opacity. Pipeline textured_surface, mode SURFACE_MODE_IMAGE.
//
// - Where the image lies is a homography between the image (s, t: fractions from its top
//   left) and longitude/latitude (degrees, the longitude unwrapped about its first corner):
//   a box is the plain case, four corners (a convex quadrilateral) the general one. Straight
//   lines in the image are straight in longitude and latitude, as on a 2D map in plate
//   carree.
// - The Host reads each file once while parts use it (read_image, request ids from
//   REQUESTS, at its own size); a frame makes its texture, made smaller first when it is
//   larger than the device allows.
// - On the ground: the surface draws the image on each of its tiles under it, after the
//   tile's imagery (globe_tiles::GroundImage), so it lies on the terrain under ground fills
//   and lines.
// - At an altitude: a grid over the image (cells across: grid_cells), its points' heights
//   counted as the item says, drawn after the opaque meshes and the lines in the air. It
//   writes depth where it is drawn, as the surface does, so a translucent mesh behind a
//   translucent image is hidden there.
// - Grids (globe_grids) are drawn the same way, with a texture of their own: their parts
//   and an image's are SurfaceParts, in the same ImageSets.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_images {

/// The images' requests to the Host count from here (the tiles' from 1, the atlas's from
/// 2^40).
constexpr globe_device::RequestId REQUESTS = globe_device::RequestId{1} << 41;
constexpr int MIN_CELLS = 32;        // the grid of an image: at least this many cells across
constexpr int MAX_CELLS = 128;       // and at most this many
constexpr double CELL_DEGREES = 0.5; // a cell spans at most this much, between those

// An image file's state
constexpr int FILE_NEW = 0;       // to be asked for
constexpr int FILE_REQUESTED = 1; // asked for
constexpr int FILE_DECODED = 2;   // its pixels wait for a texture
constexpr int FILE_LOADED = 3;    // a texture
constexpr int FILE_FAILED = 4;    // could not be read: asked for again when a part is added

/// A 3 x 3 matrix, row by row, on homogeneous points (x, y, 1).
using Homography = std::array<double, 9>;
using Corners = std::array<std::array<double, 2>, 4>;

/// The homography that takes the unit square's corners (0, 0), (1, 0), (1, 1) and (0, 1) to
/// the four corners, in that order.
Homography square_to_quad(const Corners& corners);
Homography inverse(const Homography& h);
Homography multiply(const Homography& a, const Homography& b);
/// h (x, y, 1): homogeneous.
std::array<double, 3> apply(const Homography& h, double x, double y);

/// Where an image lies: to_lonlat takes its s, t (fractions from its top left) to longitude
/// and latitude, the longitude unwrapped; to_image is the inverse, scaled so that w is
/// above 0 over the image. bounds: west, south, east, north, west in -180 to 180, east up
/// to west + 360.
struct ImagePlace {
    Homography to_lonlat{};
    Homography to_image{};
    std::array<double, 4> bounds{};

    std::array<double, 2> lonlat(double s, double t) const;
    /// The image's s, t at a longitude and latitude (a turn either way too); nothing where
    /// the image is not.
    std::optional<std::array<double, 2>> image_point(double lon, double lat) const;
    /// Its outline: the four sides, each cut into pieces of at most `step` degrees.
    std::vector<std::array<double, 2>> outline(double step) const;
};

/// A box: west, south, east, north (east at or below west crosses 180). Throws
/// std::invalid_argument for a box that is not one: south at or above north, a latitude
/// beyond -90 to 90, more than a turn round.
ImagePlace box_place(const std::array<double, 4>& box);
/// Four corners (lon, lat): top left, top right, bottom right, bottom left; each longitude
/// taken within half a turn of the first's. Throws std::invalid_argument unless they make a
/// convex quadrilateral (either way round: the other way is the image mirrored) within -90
/// to 90 and a turn.
ImagePlace corners_place(const Corners& corners);
/// The cells across an image's grid: CELL_DEGREES each, MIN_CELLS to MAX_CELLS.
int grid_cells(const ImagePlace& place);
/// The longitudes and latitudes of its (cells + 1) x (cells + 1) grid, row by row from the
/// image's top; the longitudes in -180 to 180.
std::array<std::vector<double>, 2> grid_lonlat(const ImagePlace& place, int cells);

/// An image's pixels made to fit max_size on its longer side (the average of the pixels
/// each covers), or as they are when they fit.
struct Pixels {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};
Pixels fit_pixels(int width, int height, std::span<const std::uint8_t> rgba, int max_size);

/// What ImageSets draws with the surface pipeline: an image or a grid (globe_grids) of an
/// object, on the ground (drawn by the surface's tiles) or at an altitude (its mesh: points
/// whose u, v are the draw's s, t). Owner: ImageSets.
class SurfacePart : public globe_chunks::ChunkedSet {
public:
    using ChunkedSet::ChunkedSet;

    std::string path; // an image's file, whose texture it is drawn with; else empty
    int texture = 0;  // else its own texture (ImageSets::upload makes it from own_pixels)
    int changed_rows = 0; // its own pixels' first rows changed since its texture was made
                          // (ImageSets::upload gives them to the device)
    double opacity = 1.0;
    std::vector<Vec3> grid;      // ECEF of its mesh's points (0 for none)
    Vec3 centre;                 // at an altitude: the vertices are relative to it
    std::vector<float> vertices; // at an altitude: SURFACE_VERTEX_FLOATS each
    std::vector<std::uint32_t> indices;
    int vertex_buffer = 0;
    int index_buffer = 0;

    /// Its own texture's pixels (RGBA8, top row first); null for an image's.
    virtual const Pixels* own_pixels() const { return nullptr; }
    /// Its draws on the surface's tiles, with its texture.
    virtual globe_tiles::GroundImage ground_image(int texture) const = 0;
    /// Floats 16 to 43 of its draw at an altitude (tex_s, tex_t, lat, clip, fill, cap_north,
    /// cap_south).
    virtual void air_row(globe_device::Row& row) const = 0;
    /// What it shows on the ground at a longitude and latitude, or at an altitude at the
    /// draw's s, t: something (a grid's cell, else -1), or nothing.
    virtual std::optional<long long> hit_ground(double lon, double lat) const = 0;
    virtual std::optional<long long> hit_air(double s, double t) const = 0;

protected:
    /// Its mesh and chunk from width x height points (lons NaN for none), row by row, their
    /// heights and the draw's s, t at them, and the quads between them that are drawn
    /// (empty: all). ground: only the chunk (where it is, for culling).
    void make_mesh(int width, int height, std::span<const double> lons,
                   std::span<const double> lats, std::span<const double> heights,
                   std::span<const double> s, std::span<const double> t,
                   std::span<const std::uint8_t> quads, bool ground);
};

/// One image of an object. path: the file. cells: its grid's cells across; lons, lats,
/// heights: the grid's (cells + 1)^2 points, row by row from the image's top (ground: all
/// 0; the surface drapes it).
class ImagePart : public SurfacePart {
public:
    ImagePart(globe_chunks::SetId id, std::string path, const ImagePlace& place, double opacity,
              int cells, std::span<const double> lons, std::span<const double> lats,
              std::span<const double> heights, bool ground);

    ImagePlace place;
    int cells = 0;

    globe_tiles::GroundImage ground_image(int texture) const override;
    void air_row(globe_device::Row& row) const override;
    std::optional<long long> hit_ground(double lon, double lat) const override;
    std::optional<long long> hit_air(double s, double t) const override;
};

/// An image file and its texture, shared by the parts that show it.
struct ImageFile {
    std::string path;
    int state = FILE_NEW;
    Pixels pixels; // decoded, until its texture is made
    int width = 0; // the texture's
    int height = 0;
    int texture = 0;
};

/// All image and grid parts of the scene, and the images' files. Owner: GlobeScene.
class ImageSets : public globe_chunks::ChunkedSets {
public:
    std::map<std::string, std::shared_ptr<ImageFile>> files; // by path
    std::map<globe_device::RequestId, std::string> requests; // asked for: their paths
    globe_device::RequestId next_request = REQUESTS;

    /// Also notes an image's file (one that failed is asked for again).
    void add(std::shared_ptr<globe_chunks::ChunkedSet> chunk_set) override;
    const ImageFile* file(const std::string& path) const;
    const SurfacePart& part(const globe_chunks::ChunkedSet& set) const;
    /// The texture a part is drawn with: its file's or its own; 0 while it has none.
    int texture_of(const SurfacePart& part) const;

    // the Host
    bool owns(globe_device::RequestId request_id) const;
    /// Ask for the files of the visible parts that have none yet.
    void issue_requests(globe_device::Host& host);
    bool image_ready(globe_device::RequestId request_id, int width, int height,
                     std::span<const std::uint8_t> rgba);
    bool image_failed(globe_device::RequestId request_id);
    /// A file is asked for, or waits for its texture.
    bool loading() const;

    // a frame
    /// Make the textures of the files decoded (fitted to the device's largest), and the
    /// parts' own (not one larger than the device allows: it is not drawn); the rows of the
    /// parts' own that changed (changed_rows) given to their textures.
    void upload(globe_device::RenderDevice& device);
    /// The shown parts on the ground that have their texture, in z order, for the surface.
    std::vector<globe_tiles::GroundImage> ground_images() const;
    /// The culled parts at an altitude that have their texture: each into the depth slices
    /// it touches. lit: the lit look (the rows' light and relative fields).
    void build_draws(globe_device::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                     Vec3 eye, std::vector<globe_device::DepthSlice>& slices, long long frame_no,
                     bool lit);

    // memory
    /// The retired parts' buffers and own textures, and the files no part uses any more.
    void release_retired(globe_device::RenderDevice& device) override;
    /// Every buffer and texture is gone: the files are read again, the parts' own textures
    /// made again.
    void gpu_lost() override;
};

} // namespace mapglobe::globe_images
