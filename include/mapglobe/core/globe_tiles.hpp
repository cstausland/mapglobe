// GlobeTiles: the globe's surface tiles and the imagery layers on them.
//
// The surface is a quadtree of geographic tiles (two at level 0). Each frame selects the
// tiles to draw by their screen-space error, and each selected tile draws its imagery
// layers, bottom first: a geographic layer from its own pyramid, a Web Mercator layer as
// one draw per Mercator tile that covers it and its cap colour beyond 85.05, a polar layer
// (EPSG:3413, 3031, 3575, ...) at its pole's cap, one draw per polar tile. Imagery comes
// from local files first, then from the tile set's URL, through the Host, and is uploaded
// a few textures a frame.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_shadows.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace mapglobe::globe_tiles {

constexpr int GRID = 33;                 // vertices along a tile edge
constexpr int MAX_LEVEL = 21;            // about 10 m tiles
constexpr int MIN_LEVEL = 2;             // always split down to 45 degree tiles
constexpr double MAX_TEXTURE_SSE = 1.5;  // texels per screen pixel before a tile is split
constexpr double MAX_GEOMETRY_SSE = 0.5; // mesh chord error in pixels before a split
constexpr int MAX_IN_FLIGHT_FILES = 12;  // file reads at a time, per layer
constexpr int MAX_IN_FLIGHT_URLS = 6;    // downloads at a time, per layer
constexpr int MAX_ATTEMPTS = 5;          // download attempts before a tile is missing
constexpr int UPLOADS_PER_FRAME = 24;    // texture uploads per frame
constexpr int TEXTURE_BUDGET = 400;      // imagery textures kept on the GPU
constexpr int MESH_BUDGET = 1500;        // tile meshes kept on the GPU
constexpr double SKIRT_INSET = 1e-4;      // terrain skirts' texture coordinates inside the tile

/// degrees(atan(sinh(pi))) = 85.0511287798...
extern const double MERCATOR_LIMIT;
constexpr double MERCATOR_HALF = 20037508.342789244; // metres, EPSG:3857
constexpr double DEFAULT_FEATHER = 1.5; // degrees before the Mercator limit to fade over

constexpr int KIND_UNSUPPORTED = 0;
constexpr int KIND_GEOGRAPHIC = 1;
constexpr int KIND_MERCATOR = 2;
constexpr int KIND_POLAR = 3; // drawn only at its pole's cap (SurfaceTiles::cap_from())

constexpr int STATE_NONE = 0;
constexpr int STATE_REQUESTED = 1;
constexpr int STATE_DECODED = 2;
constexpr int STATE_LOADED = 3;
constexpr int STATE_MISSING = 4;
constexpr int STATE_WAITING = 5; // a download failed; try again at retry_at

constexpr int SOURCE_FILE = 1;
constexpr int SOURCE_URL = 2;
constexpr int SOURCE_STORE = 3; // a store file (docs/tile-store.md)

using Rgba = std::array<double, 4>;
constexpr Rgba DEFAULT_BACKGROUND = {0.455, 0.639, 0.773, 1.0}; // Natural Earth's sea

/// "#rrggbb" or "#aarrggbb" (leading and trailing spaces allowed, "#" optional) ->
/// (r, g, b, a) in 0..1, or nothing if it is not a colour.
std::optional<Rgba> parse_colour(const std::string& text);

/// Web Mercator y (ln tan(pi/4 + lat/2), so +-pi at the limit) of a latitude in
/// degrees, clamped to the limit.
double mercator_y(double lat);

/// A polar projection the globe draws (on WGS 84): stereographic with a latitude of true
/// scale, or Lambert azimuthal equal-area, at the north or the south pole. From the pole,
/// rho = k * f(colatitude); x = rho sin(lon - lon0), y = -sign * rho cos(lon - lon0).
struct PolarProjection {
    bool equal_area = false; // Lambert azimuthal equal-area; else stereographic
    double sign = 1.0;       // +1 the north pole, -1 the south pole
    double lon0 = 0.0;       // the central meridian (degrees)
    double lat_ts = 90.0;    // stereographic: the latitude of true scale (degrees, signed)
    double k = 0.0;          // a m_c / t_c (stereographic), a (equal-area)
};

/// EPSG:3413, 3995, 3031, 3976 (stereographic) and 3571 to 3576 (equal-area) -> their
/// projection; any other -> nothing.
std::optional<PolarProjection> polar_projection(const std::string& projection);
/// A point (degrees) in a polar projection, metres (x, y). The same sums as surface.frag's,
/// in float64.
std::array<double, 2> polar_xy(const PolarProjection& p, double lon, double lat);

/// The quadkey of a tile, as Bing Maps numbers them: a digit 0 to 3 for each level, the
/// quarter of the tile above (1 to the right, 2 down; row 0 the top). So a tile's key begins
/// with the key of the one above it. Level 0, the whole map, has the empty key.
std::string quadkey(int z, int x, int y);

/// One entry of basemaps.json.
struct TileSet {
    std::string name;
    std::string title;
    std::string projection;
    double top_left[2] = {0.0, 0.0};
    double resolution_z0 = 0.0;
    int matrix_size_z0[2] = {1, 1};
    int tile_size = 256;
    int min_zoom = 0;
    int max_zoom = 0;
    std::string folder;
    std::string extension; // basemaps.json calls it "format"
    /// {z}, {x} and {y} (row 0 the top), and also {-y} (row 0 the bottom, as TMS), {quadkey}
    /// or {q} (the three as one text, quadkey()), {s} (one of the subdomains) and {apikey}
    /// (api_key).
    std::string url_template;
    /// The entry's "subdomains" (a list, or a text of one-letter names, "abc"); none means
    /// a, b and c.
    std::vector<std::string> subdomains;
    /// What {apikey} becomes. Never part of the entry: an application gives it (it may
    /// keep a user's keys in its config), so it is not written to a basemaps file or to
    /// a store file with the entry.
    std::string api_key;
    std::string background_color;
    std::string north_fill_color;
    std::string south_fill_color;
    std::string attribution;
    // The tile store (docs/tile-store.md, section 4)
    std::vector<std::string> packages;   // offline packages, relative to the root
    std::optional<double> cache_days;    // how long a download may be kept; none: for good
    std::optional<double> cache_mb;      // the cache's size limit; none: no limit
    bool offline_allowed = false;        // areas may be downloaded ahead into a package
    std::string entry;                   // the whole entry, as JSON text (a store keeps it)

    /// KIND_GEOGRAPHIC, KIND_MERCATOR, KIND_POLAR, or KIND_UNSUPPORTED (shown only on the
    /// 2D map).
    int kind() const;
    bool is_geographic_pyramid() const;
    /// The local file of a tile ("/" separated), or "" when there is no local folder.
    std::string tile_path(const std::string& root, int z, int x, int y) const;
    /// The URL of a tile (url_template filled in; the key percent-encoded). {quadkey} stays
    /// as it is where the grid is not one tile at level 0: quadkeys cannot tell its tiles apart.
    std::string tile_url(int z, int x, int y) const;
    /// The tile set's cache file, <root>/<folder>.gpkg ("/" separated), or "" when there
    /// is no root or folder.
    std::string cache_path(const std::string& root) const;
};

/// basemaps.json text -> its tile sets, in the file's order. Throws on bad JSON.
std::vector<TileSet> parse_tile_sets(const std::string& text);
/// One entry of basemaps.json (a JSON object's text) -> its tile set. Throws on bad JSON.
TileSet parse_tile_set(const std::string& name, const std::string& entry);
/// The tile set's entry as JSON text: the one it was read from, or one made from its
/// fields (for a tile set made in code).
std::string tile_set_entry(const TileSet& tile_set);
/// The tile set of that name, or null.
const TileSet* find_tile_set(const std::vector<TileSet>& sets, const std::string& name);

// ----------------------------------------------------------------- mesh kernels

/// numpy's linspace(start, stop, num): start + i * step, the last exactly stop.
std::vector<double> linspace(double start, double stop, int num);
/// Vertex indices of the four edges of an n x n grid: top, right, bottom, left.
std::array<std::vector<int>, 4> edge_indices(int n);
/// The triangle list for an n x n grid plus four skirts (shared by all tiles).
std::vector<std::uint16_t> build_indices(int n);

struct TileMesh {
    Vec3 centre;                 // float64; the vertices are relative to it
    std::vector<float> vertices; // SURFACE_VERTEX_FLOATS (9) per vertex
    std::size_t count() const { return vertices.size() / 9; }
    // On terrain (build_terrain_mesh): the grid's points in float64, for the bounds, the
    // ground's lowest and highest in them, and the skirts' depth
    std::vector<Vec3> points;
    double lowest = 0.0;
    double highest = 0.0;
    double skirt = 0.0;
};
/// Vertices relative to the centre: position, normal, u (east fraction), v (south
/// fraction) and the Web Mercator fraction from the north edge. Grid vertices first
/// (row 0 is the north edge), then four skirts hanging `skirt_depth` below.
TileMesh build_tile_mesh(double west, double east, double south, double north, int n,
                         double skirt_depth);

/// The longitudes and latitudes of an n x n tile grid and one step around it: n + 2 of
/// each, from one step west and one step north (latitudes at most to the poles).
std::array<std::vector<double>, 2> mesh_ring(double west, double east, double south,
                                             double north, int n);
/// build_tile_mesh on the ground: heights above the ellipsoid at the
/// points of mesh_ring, (n + 2) x (n + 2) row by row. Each vertex's normal is made from its
/// four neighbours (across the tile's edges too, so neighbours' normals agree); where they
/// meet at a pole, the ellipsoid's. The skirts hang straight down (the ellipsoid's
/// normal), skirt_depth plus the ground's range in the tile below each edge vertex, with
/// their texture coordinates SKIRT_INSET inside the tile.
TileMesh build_terrain_mesh(double west, double east, double south, double north, int n,
                            std::span<const double> heights, double skirt_depth);

/// The average colour of the top and of the bottom pixel row of an RGBA image, each
/// (r, g, b, 1) in 0..1.
std::array<Rgba, 2> edge_row_colours(std::span<const std::uint8_t> rgba, int width, int height);

/// A point of a terrain mesh's surface and the normal there.
struct GroundPoint {
    Vec3 point;
    Vec3 normal;
};

/// A terrain mesh's grid as the GPU draws it: its vertices' float32 offsets from the
/// centre, and their normals. What lies on the ground is draped on its triangles.
/// Grid coordinates: x in mesh steps east of the west edge, y south of the
/// north edge. A cell (c, r) is two triangles split from its north-east to its south-west
/// corner (build_indices): the north-west one where x - c + y - r <= 1.
struct TerrainGrid {
    double west = 0.0;
    double east = 0.0;
    double south = 0.0;
    double north = 0.0;
    int n = 0;
    Vec3 centre;
    std::vector<std::array<float, 3>> offsets; // n x n, row 0 the north edge
    std::vector<std::array<float, 3>> normals;
    double skirt = 0.0;    // the mesh's skirt depth
    long long version = 0; // each mesh made has its own

    /// The grid of a mesh from build_terrain_mesh.
    static TerrainGrid of_mesh(const TileMesh& mesh, double west, double east, double south,
                               double north, int n);
    /// Vertex i as drawn.
    Vec3 vertex(std::size_t i) const;
    /// Grid coordinates of a longitude and latitude (the longitude as given, not wrapped).
    double grid_x(double lon) const { return (lon - west) / (east - west) * (n - 1); }
    double grid_y(double lat) const { return (north - lat) / (north - south) * (n - 1); }
    /// The surface at grid coordinates (x, y) on the triangle of cell (c, r), its
    /// north-west half or not: exactly in that triangle's plane. Outside it, the plane goes
    /// on. The normal is interpolated from the vertices'.
    GroundPoint on_triangle(double x, double y, int c, int r, bool north_west) const;
    /// The surface at grid coordinates (x, y), on the triangle that holds them (clamped to
    /// the tile).
    GroundPoint at(double x, double y) const;
};

/// What is draped on one tile's ground for one set: its draw's
/// buffers, made for the tile's grid version. Owner: the tile; its buffers are freed with
/// its mesh, or when unused for DRAPE_KEEP_FRAMES.
struct Drape {
    std::uint64_t set = 0; // the set's serial
    long long grid_version = 0;
    long long last_frame = 0;
    int buffer = 0;       // instances (lines) or vertices (fills)
    int index_buffer = 0; // fills
    int count = 0;        // instances or indices; 0: nothing in the tile
    // Fills: each side's skirt (indices into buffer), and the skirts drawn now: those of
    // the sides that may crack (bits 1 << SIDE_...) in skirt_buffer
    std::array<std::vector<std::uint32_t>, 4> skirts;
    int sides = 0;
    int skirt_buffer = 0;
    int skirt_count = 0;
    // Lines of an object's set: the rows, for picking (globe_picking)
    std::vector<float> rows;
};
constexpr long long DRAPE_KEEP_FRAMES = 120;
// Drapes made in one frame (lines and fills together): about 20 microseconds each, so a
// frame that needs all of them anew (a jump back to tiles still meshed) spreads them
constexpr int DRAPES_PER_FRAME = 200;
// A tile's sides, as drape_fill and crack_sides number them
constexpr int SIDE_NORTH = 0;
constexpr int SIDE_SOUTH = 1;
constexpr int SIDE_WEST = 2;
constexpr int SIDE_EAST = 3;

// ----------------------------------------------------------------- tiles and layers

/// A node of the surface quadtree. Owner: its parent, or SurfaceTiles for the roots.
class SurfaceTile {
public:
    SurfaceTile(int z, int x, int y, SurfaceTile* parent);

    int z;
    int x;
    int y;
    double west;
    double east;
    double north;
    double south;
    SurfaceTile* parent;
    std::vector<std::unique_ptr<SurfaceTile>> children; // empty, or four
    bool bounds_ready = false;
    double cx = 0.0;
    double cy = 0.0;
    double cz = 0.0;
    double radius = 0.0;
    std::optional<Vec3> horizon;
    double distance = 0.0;
    int mesh = 0;
    std::optional<Vec3> centre;
    long long last_frame = 0;
    // Terrain: what the bounds, and the mesh when it has one, were made
    // from; the ground's range in the bounds; the mesh's skirt depth
    globe_terrain::TileSource heights;
    double lowest = 0.0;
    double highest = 0.0;
    // Before it has heights of its own: the highest ground its bounds allow for (the
    // highest drawn so far), so that its hills may rise into view and it is drawn
    double assumed_highest = -std::numeric_limits<double>::infinity();
    double skirt = 0.0;
    bool mesh_stale = false; // made from heights that better ones have replaced
    std::shared_ptr<const TerrainGrid> grid; // the terrain mesh's, while it has one
    std::vector<Drape> drapes;
    long long drawn_frame = 0; // the last frame that drew it
    // The last frame that drew it or tiles inside it, and the finest heights (a TileSource's
    // z) those were drawn with
    long long cover_frame = 0;
    int cover_level = -1;

    /// Bounds of the tile on the ellipsoid.
    void compute_bounds();
    /// Bounds of the tile's ground between two heights above the ellipsoid.
    void compute_bounds(double low, double high);
    /// Bounds of a mesh's grid points, whose heights lie between low and high.
    void bounds_from(std::span<const Vec3> points, double low, double high);
    void split();
    /// The latitude in this tile closest to the equator (degrees, >= 0).
    double equator_side_latitude() const;
};

class ImageryLayer;

/// One tile of an imagery layer: its loading state and, once loaded, its texture.
class ImageryTile {
public:
    ImageryTile(std::weak_ptr<ImageryLayer> layer, int z, int x, int y);

    std::weak_ptr<ImageryLayer> layer; // a late answer may come after the layer is gone
    bool has_url = false;              // the layer's tile set has a URL template
    int z;
    int x;
    int y;
    int state = STATE_NONE;
    int source = 0;
    bool file_checked = false;
    int next_source = 0; // a store layer's next source: packages, cache, folder, URL
    int attempts = 0;
    double retry_at = 0.0;
    int texture = 0;
    globe_device::RequestId request_id = 0;
    std::vector<std::uint8_t> pixels; // decoded, until uploaded
    int width = 0;
    int height = 0;
    long long last_frame = 0;
    long long want_frame = 0;
    long long missed_frame = 0; // the last frame that drew another tile in its place
    double priority = 0.0;
};

/// One tile set drawn on the globe. Owner: SurfaceTiles (and whoever set the layers).
class ImageryLayer : public std::enable_shared_from_this<ImageryLayer> {
public:
    ImageryLayer(std::string layer_id, TileSet tile_set, std::string root);

    std::string layer_id;
    TileSet tile_set;
    std::string root;
    // The tile store (docs/tile-store.md, section 2). With neither, the layer reads its
    // folder and saves downloads there, as before the store.
    std::vector<std::string> packages; // offline packages (paths), read first, in order
    std::string cache;                 // the cache file, read next, and downloads go there
    int kind;
    bool visible = true;
    double opacity = 1.0;
    double shading = 1.0; // how strongly the relief shades it in the lit look, 0 to 1
    std::vector<std::shared_ptr<ImageryTile>> tiles; // in the order first asked for
    int files_in_flight = 0; // reads and downloads are counted apart, so slow downloads
    int urls_in_flight = 0;  // never hold up local files
    std::optional<Rgba> background;
    std::optional<Rgba> cap_north;
    std::optional<Rgba> cap_south;
    std::optional<Rgba> auto_cap_north;
    std::optional<Rgba> auto_cap_south;
    std::optional<PolarProjection> polar; // a KIND_POLAR layer's projection

    /// The tile (z, x, y), made when first asked for.
    ImageryTile& tile(int z, int x, int y);
    std::shared_ptr<ImageryTile> tile_ptr(int z, int x, int y);
    void clear_tiles();
    /// The layer reads store files (packages or a cache).
    bool has_store() const { return !packages.empty() || !cache.empty(); }
    /// (north, south) colours for the caps beyond the Mercator limit: set in
    /// basemaps.json, else the average edge rows of the zoom 0 tile, else `fallback`.
    std::array<Rgba, 2> cap_colours(const Rgba& fallback) const;
    /// One cap's colour (set in basemaps.json, else the zoom 0 tile's edge row), or nothing
    /// while there is none.
    std::optional<Rgba> cap_colour(bool north) const;

private:
    std::map<std::tuple<int, int, int>, std::shared_ptr<ImageryTile>> index_;
};

/// One draw of a surface tile, before it becomes a DrawCommand and a uniform row.
struct DrawSpec {
    int texture = 0;
    int mode = 0;
    double opacity = 1.0;
    double shading = 1.0; // the layer's (ImageryLayer::shading); 1 for the fill
    double s_scale = 1.0;
    double s_offset = 0.0;
    double t_scale = 1.0;
    double t_offset = 0.0;
    std::array<double, 4> clip = {-1.0, 2.0, -1.0, 2.0};
    double limit = 0.0;
    Rgba fill = DEFAULT_BACKGROUND;
    Rgba cap_north = DEFAULT_BACKGROUND;
    Rgba cap_south = DEFAULT_BACKGROUND;
    int level = 0;
    /// A Web Mercator draw turns into cap_north or cap_south (when not transparent) over the
    /// fade band, instead of fading out.
    bool to_caps = false;
    /// A polar draw: the projection (k, lon0, sign, equal-area 0 or 1), and its texture's
    /// top left corner (projected metres) and 1 / its size (metres).
    std::array<double, 4> polar = {0.0, 0.0, 0.0, 0.0};
    std::array<double, 4> place = {0.0, 0.0, 0.0, 0.0};
};

/// An image on the ground (globe_images), drawn on each surface tile under it after the
/// tile's imagery. to_image: a homography (3 x 3, row by row) from longitude and latitude to
/// the image's s, t (fractions from its top left), w above 0 over the image; bounds: west,
/// south, east, north, west in -180 to 180 and east up to west + 360.
/// A grid (globe_grids), mode SURFACE_MODE_GRID: to_image's first two rows take longitude
/// and latitude to the draw's s, t (s from the longitude only, t from the latitude only);
/// constants: the draw's floats 28 to 43; with a seam (a lon/lat frame: its s goes round
/// in the shader), drawn once on a tile, its longitudes taken from the turn that has the
/// tile's middle in seam to seam + 360.
struct GroundImage {
    int texture = 0;
    double opacity = 1.0;
    std::array<double, 9> to_image{};
    std::array<double, 4> bounds{};
    int mode = globe_device::SURFACE_MODE_IMAGE;
    std::array<double, 16> constants{};
    std::optional<double> seam;
};

/// What tile selection and culling need from the camera, computed once per frame.
class SelectionContext {
public:
    SelectionContext(const globe_camera::GlobeCamera& camera, double near_plane, double far_plane);

    double ex;
    double ey;
    double ez;
    double lon;
    double lat;
    double height; // the eye's, above the ellipsoid
    std::array<std::array<double, 4>, 6> planes;
    double sx;
    double sy;
    double sz;
    double vh2;
    double sse_factor;

    bool sphere_visible(const SurfaceTile& tile) const;
    bool occluded(const SurfaceTile& tile) const;
    /// sphere_visible and not occluded, for many bounding spheres at once (horizon points
    /// NaN for none).
    std::vector<bool> visible_spheres(std::span<const Vec3> centres, std::span<const double> radii,
                                      std::span<const Vec3> horizons) const;
    /// Distance from the eye to the nearest point of the tile's lon/lat rectangle, at the
    /// height in the tile's ground range nearest the eye's.
    double distance_to(const SurfaceTile& tile) const;
};

/// The loading of imagery tiles, shared by the globe (SurfaceTiles) and a 2D map:
/// the tiles wanted, their requests to the Host in the reading order (docs/tile-store.md,
/// section 2: the packages, the cache, the folder, the URL), the answers and the retries.
/// A tile that is wanted is asked for at the next issue_requests(), the coarse levels first,
/// at most max_in_flight_files reads and max_in_flight_urls downloads at a time per layer.
/// A decoded tile waits in `decoded` for its user (a texture upload, an image).
class ImageryRequests {
public:
    std::map<globe_device::RequestId, std::shared_ptr<ImageryTile>> requests;
    globe_device::RequestId next_request = 1;
    std::vector<std::shared_ptr<ImageryTile>> wanted;
    std::vector<std::shared_ptr<ImageryTile>> decoded;
    std::string user_agent = "MapGlobe/0.1";
    bool download_enabled = true;                  // off: only local files; the rest waits
    int max_in_flight_files = MAX_IN_FLIGHT_FILES; // per layer (tests lift these)
    int max_in_flight_urls = MAX_IN_FLIGHT_URLS;

    /// Ask for the tile at the next issue_requests(), once per frame_no; distance orders
    /// the tiles of a level (nearest first). A tile waiting for its retry is asked for again
    /// once retry_at has passed.
    void want(const std::shared_ptr<ImageryTile>& imagery, long long frame_no, double distance,
              double now);
    void issue_requests(globe_device::Host& host);
    bool image_ready(globe_device::RequestId request_id, int width, int height,
                     std::span<const std::uint8_t> rgba);
    /// A missing (or unreadable) local file falls back to the next source; a download that
    /// is missing is given up; other download failures are tried again later.
    bool image_failed(globe_device::RequestId request_id, bool missing, double retry_after,
                      double now);
    /// A store file says the server does not have the tile: it is missing.
    bool tile_missing(globe_device::RequestId request_id);

private:
    /// The next request of a tile of a layer with store files (docs/tile-store.md).
    void issue_store_request(globe_device::Host& host, ImageryLayer& layer,
                             const std::shared_ptr<ImageryTile>& imagery);
    void finished(ImageryTile& imagery);
};

/// The surface quadtree and the imagery layers on it; it loads their tiles as an
/// ImageryRequests. Owner: GlobeScene.
class SurfaceTiles : public ImageryRequests {
public:
    SurfaceTiles();

    std::vector<std::unique_ptr<SurfaceTile>> roots;
    std::vector<std::shared_ptr<ImageryLayer>> layers;  // bottom first
    std::vector<std::shared_ptr<ImageryLayer>> visible; // the layers shown this frame
    std::vector<std::shared_ptr<ImageryLayer>> retired; // their GPU resources go next frame
    std::vector<SurfaceTile*> meshed;
    /// The imagery tiles the last frame wanted but had not loaded, each once: it drew an
    /// ancestor, or nothing, in their place. Their states tell why (still loading, waiting
    /// for a retry, missing); for a host that must know when a view is complete.
    std::vector<std::shared_ptr<ImageryTile>> missed;
    int loaded_count = 0;
    int index_buffer = 0;
    int index_count = 0;
    double feather = DEFAULT_FEATHER;
    /// The poles as the shared test cases were recorded (by the first version): Web
    /// Mercator layers fade out to what is under them, and polar layers are not drawn.
    bool recorded_poles = false;
    /// The lit look: each draw's row carries its tile's centre (ECEF) and its layer's
    /// shading (floats 48 to 51, surface.vert's Draw.light); without it they stay 0, as
    /// in the shared test cases.
    bool lit = false;
    int texture_budget = TEXTURE_BUDGET;
    std::vector<double> texel_error;
    std::vector<double> chord_error;
    std::vector<double> skirt_depth;
    int last_draw_count = 0;
    int last_tile_count = 0;
    int last_max_level = 0;
    int last_mesh_builds = 0; // meshes made in the last frame (new, or on better heights)
    /// The ground: the meshes' heights, and splitting for its detail.
    /// Null, or without a layer: the ellipsoid.
    const globe_terrain::HeightStore* heights = nullptr;
    /// The last frame's tiles, with their view depths (the nearest and farthest of their
    /// bounding spheres, as the slices use them): what lies on the ground is draped on them.
    std::vector<SurfaceTile*> drawn;
    std::vector<double> drawn_nearest;
    std::vector<double> drawn_farthest;
    std::vector<int> drawn_cracks; // with terrain: crack_sides of each
    long long drawn_frame = 0;
    /// The tiles the last selection would have drawn but drew finer ones for, until their
    /// own heights come (zooming out): the height store prepares them as if drawn.
    std::vector<SurfaceTile*> held_for;
    int drape_budget = 0;        // drapes still to be made this frame (build_draws sets it)
    bool drapes_wanted = false;  // some were not made this frame: draw again
    std::uint64_t drawn_signature = 0; // changes with the tiles drawn and their meshes
    long long grid_versions = 0;
    /// The images on the ground, in z order (the scene sets them before build_draws).
    std::vector<GroundImage> ground_images;

    // layers
    /// Replace the layer stack (bottom first). Layers no longer in it give up their GPU
    /// resources at the next frame.
    void set_layers(const std::vector<std::shared_ptr<ImageryLayer>>& new_layers);
    ImageryLayer* layer(const std::string& layer_id) const;
    std::vector<std::shared_ptr<ImageryLayer>> visible_layers() const;
    /// The imagery level whose pixels match the surface tile's (about 256 across).
    int layer_level(const ImageryLayer& layer, const SurfaceTile& tile) const;
    /// The latitude (degrees from the equator, towards the pole) where polar layers start:
    /// twice the feather before the Mercator limit. They fade in over the first feather, so
    /// they are whole where Web Mercator layers start to turn into their cap colour.
    double cap_from() const;
    /// The polar layer has a part of its cap in the tile.
    bool reaches_cap(const ImageryLayer& layer, const SurfaceTile& tile) const;

    // selection
    /// The surface tiles to draw this frame, in no particular order.
    std::vector<SurfaceTile*> select(const SelectionContext& ctx, long long frame_no);
    bool should_refine(const SurfaceTile& tile, const SelectionContext& ctx) const;
    /// With terrain: tiles inside it, drawn in the last frame with finer heights than it has
    /// now, are drawn again in its place until its own heights come, so that zooming out
    /// does not show coarser ground, or sea level, meanwhile (as imagery keeps an ancestor's
    /// picture while a tile's own loads).
    bool holds_finer(const SurfaceTile& tile) const;

    // imagery for a tile
    /// The loaded imagery tile (z, x, y) or its nearest loaded ancestor, or null. Asks for
    /// every tile on the way that is not loaded yet.
    ImageryTile* loaded_ancestor(ImageryLayer& layer, int z, long long x, long long y,
                                 long long frame_no, double distance, double now);
    std::vector<DrawSpec> geographic_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                           long long frame_no, double now);
    /// A Web Mercator layer's draws: one per Mercator tile, and its cap colour beyond the
    /// limit once it has one.
    std::vector<DrawSpec> mercator_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                         long long frame_no, double now);
    /// A polar layer's draws: one per polar tile over the tile's part of the cap.
    std::vector<DrawSpec> polar_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                      long long frame_no, double now);
    std::vector<DrawSpec> layer_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                      long long frame_no, double now);
    /// The fill under all layers.
    DrawSpec fill_spec() const;

    // requests (the rest is ImageryRequests')
    void upload_decoded(globe_device::RenderDevice& device, int budget);
    bool has_pending_uploads() const { return !decoded.empty(); }
    int in_flight() const;
    bool is_idle() const { return in_flight() == 0 && decoded.empty(); }

    // drawing
    void ensure_shared(globe_device::RenderDevice& device);
    /// Make the tile's mesh (again), from the heights it follows.
    void make_mesh(globe_device::RenderDevice& device, SurfaceTile& tile);
    /// Better heights for the tile: new bounds now, and its mesh is made again when drawn.
    void follow_heights(SurfaceTile& tile) const;
    /// All draws of one surface tile, bottom first: the fill, the layers, the images on the
    /// ground (image_specs).
    std::vector<DrawSpec> tile_specs(const SurfaceTile& tile, long long frame_no, double now);
    /// A draw for each image on the ground that has a part in the tile (once for each of the
    /// tile's longitudes, a turn either way, that does): SURFACE_MODE_IMAGE, its homography
    /// from the tile's u, v (east and south fractions) to the image's s, t in fill,
    /// cap_north and cap_south. A grid's: SURFACE_MODE_GRID, s, t from u, v in tex_s and
    /// tex_t, its constants in clip, fill, cap_north and cap_south.
    std::vector<DrawSpec> image_specs(const SurfaceTile& tile) const;
    /// Add the tiles' draws and uniform rows to each depth slice their bounding spheres
    /// touch. height_gap: a lower bound of the distance from the eye to the surface.
    void build_draws(globe_device::RenderDevice& device, const std::vector<SurfaceTile*>& tiles,
                     const globe_camera::GlobeCamera& camera,
                     std::vector<globe_device::DepthSlice>& slices, double height_gap,
                     long long frame_no, double now);
    /// Floats 16..47 of a surface draw's uniform block (see surface.vert).
    std::array<double, 32> spec_row(const DrawSpec& spec, const SurfaceTile& tile) const;
    /// The tiles the last frame drew, as shadow casters: their meshes.
    std::vector<globe_shadows::Caster> shadow_casters() const;
    /// The tile the last frame drew at (lon, lat), or null.
    const SurfaceTile* drawn_at(double lon, double lat) const;
    /// The surface the last frame drew at (lon, lat), where it drew a terrain mesh there.
    std::optional<GroundPoint> drawn_ground(double lon, double lat) const;
    /// The distance along a ray (origin, unit direction) to the first terrain mesh the last
    /// frame drew that it meets, or nothing.
    std::optional<double> ray_ground(Vec3 origin, Vec3 direction) const;
    /// The distance from a point to the nearest terrain mesh the last frame drew, if below
    /// `within`; else `within` (for the near plane: slopes nearer than the ground below).
    double nearest_ground(Vec3 point, double within) const;
    /// The sides of a tile the last frame drew (bits 1 << SIDE_...) where the ground may
    /// crack: the tile drawn beyond has another level, heights of another level or layer,
    /// or no terrain mesh. Elsewhere the meshes' edges are the same.
    int crack_sides(const SurfaceTile& tile) const;
    /// A drawn tile's drape of a set, for the tile's grid now. One not made yet is made by
    /// make(Drape&) (its buffers and count) while drape_budget lasts; past it, the drape
    /// made on the tile's previous grid stands in (or none: null), and drapes_wanted is
    /// set. A tile holds one drape per set.
    template <class Make>
    Drape* find_drape(globe_device::RenderDevice& device, SurfaceTile& tile, std::uint64_t set,
                      Make&& make);
    /// Free the tile's drapes' buffers (all, or those unused since before `before`).
    static void release_drapes(globe_device::RenderDevice& device, SurfaceTile& tile,
                               long long before = std::numeric_limits<long long>::max());
    static void destroy_drape(globe_device::RenderDevice& device, Drape& drape);

    // memory
    void evict(globe_device::RenderDevice& device, long long frame_no);
    void release_layer(globe_device::RenderDevice& device, ImageryLayer& layer);
    void release_retired(globe_device::RenderDevice& device);
    /// The device was replaced: forget every handle. Data is reloaded as needed.
    void gpu_lost();

private:
    void visit(SurfaceTile& tile, const SelectionContext& ctx, std::vector<SurfaceTile*>& result);
    /// Inside a tile that holds finer ones: the tiles the last frame drew there.
    void visit_held(SurfaceTile& tile, const SelectionContext& ctx,
                    std::vector<SurfaceTile*>& result);
};

template <class Make>
Drape* SurfaceTiles::find_drape(globe_device::RenderDevice& device, SurfaceTile& tile,
                                std::uint64_t set, Make&& make) {
    Drape* older = nullptr;
    for (Drape& d : tile.drapes) {
        if (d.set == set) {
            if (d.grid_version == tile.grid->version) {
                return &d;
            }
            older = &d;
        }
    }
    if (drape_budget <= 0) {
        drapes_wanted = true;
        return older;
    }
    drape_budget -= 1;
    Drape made;
    made.set = set;
    made.grid_version = tile.grid->version;
    make(made);
    if (older != nullptr) {
        destroy_drape(device, *older);
        *older = std::move(made);
        return older;
    }
    tile.drapes.push_back(std::move(made));
    return &tile.drapes.back();
}

} // namespace mapglobe::globe_tiles
