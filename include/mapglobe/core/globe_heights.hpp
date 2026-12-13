// GlobeHeights: the height layer. It has no
// view in it: it uses the tile sets, the tile store, the Host and the geoid, and
// nothing of the scene, the camera or the GPU.
//
// The height sources and the decoding of their tiles; asking for heights
// (Heights: need, prepare, sample, grid, lowest_highest, report, geoid_height).
//
// A height source is an entry like a basemap's, listed in heights.json next to
// basemaps.json, with its store files in heights/ beside it. Besides a basemap's fields an
// entry says:
//   encoding          "terrarium" (PNG, red x 256 + green + blue / 256 - 32768 metres) or
//                     "gpkg_coverage" (GeoPackage's elevation extension, 16-bit PNG tiles);
//   height_reference  "ellipsoid", or the geoid the heights are above ("egm2008", "egm96",
//                     "nn2000" ...), or "msl" when that is not known (the default);
//   surface           "terrain" (the bare ground; the default) or "surface" (with
//                     buildings and trees);
//   no_data           a height that means no data, for an encoding without its own;
//   coverage          gpkg_coverage only: {"scale", "offset", "data_null",
//                     "grid_cell_encoding"}. A GeoPackage made elsewhere (with GDAL) has
//                     them in its own tables, and the tile store puts them in the entry it
//                     makes for it (docs/tile-store.md, section 3.3).

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_heights {

enum class Encoding { terrarium, gpkg_coverage };
enum class Surface { terrain, surface };

/// Where a pixel's value lies (GeoPackage's grid_cell_encoding): at its centre, for its
/// whole area (also sampled at its centre), or at its top-left corner.
enum class CellEncoding { center, area, corner };

/// How a gpkg_coverage tile's 16-bit values become heights, as GeoPackage's elevation
/// extension and GDAL have it: (value x tile scale + tile offset) x scale + offset, and a
/// value equal to data_null (compared before any scaling) is no data.
struct Coverage {
    double scale = 1.0;
    double offset = 0.0;
    std::optional<double> data_null;
    CellEncoding cell = CellEncoding::center;
};

struct HeightSource {
    globe_tiles::TileSet tile_set; // the grid, the URL and the store's fields, as a basemap's
    Encoding encoding = Encoding::terrarium;
    std::string height_reference = "msl";
    Surface surface = Surface::terrain;
    std::optional<double> no_data;
    Coverage coverage; // gpkg_coverage only
};

/// heights.json text -> its sources, in the file's order. Throws std::runtime_error naming
/// the source for an entry that is not a height source (see parse_height_source).
std::vector<HeightSource> parse_height_sources(const std::string& text);
/// One entry (a JSON object's text) -> its source. Throws std::runtime_error ("height
/// source <name>: ...") for bad JSON, a missing or unknown encoding, an unknown surface or
/// grid_cell_encoding, a float coverage, or a grid that is not Web Mercator or EPSG:4326
/// (the same scope as imagery).
HeightSource parse_height_source(const std::string& name, const std::string& entry);

/// A store file as a height source of its own: its tile set's entry (for a GeoPackage made
/// elsewhere, made from its tables; docs/tile-store.md, section 3.3), named after its
/// table, with the file as its one package and no folder. A URL in the entry is kept: a
/// tile that is not in the file is then missing, not no data. Throws
/// tile_store::StoreError when the file cannot be opened, and as parse_height_source when
/// its entry is not a height source's.
HeightSource package_source(const std::string& path);

/// A decoded tile: its heights in metres, row by row from the top, as the source gives
/// them (not yet above the ellipsoid, and with the sea as the source has it). NaN where
/// there is no data.
struct HeightTile {
    int width = 0;
    int height = 0;
    std::vector<float> heights;
    /// The lowest and highest of its heights that are not NaN; NaN when all are.
    float lowest = std::numeric_limits<float>::quiet_NaN();
    float highest = std::numeric_limits<float>::quiet_NaN();
    bool complete = true; // no NaN in it

    float at(int column, int row) const {
        return heights[static_cast<std::size_t>(row) * width + column];
    }
};

/// A Terrarium PNG (any colour type; red, green and blue are used) -> its heights. A height
/// equal to no_data is NaN. Throws std::runtime_error ("height tile: ...") for bytes that
/// are not a PNG, or a tile that is not tile_size pixels square.
HeightTile decode_terrarium(std::span<const std::uint8_t> png, int tile_size,
                            std::optional<double> no_data = std::nullopt);
/// A gridded coverage's PNG (greyscale, 16 or 8 bits; its values are used as they are, as
/// GDAL reads them) -> its heights, with the tile's own scale and offset (the tile
/// store's ReadResult) and the coverage's. Throws std::runtime_error ("height tile: ...")
/// for bytes that are not a PNG, a PNG with colour or alpha, or a tile that is not
/// tile_size pixels square.
HeightTile decode_coverage(std::span<const std::uint8_t> png, int tile_size,
                           const Coverage& coverage, double tile_scale = 1.0,
                           double tile_offset = 0.0);
/// The source's decoder for a tile of it.
HeightTile decode_height_tile(const HeightSource& source, std::span<const std::uint8_t> png,
                              double tile_scale = 1.0, double tile_offset = 0.0);

// ----------------------------------------------------------------- asking for heights

/// Where the detail asked for is not to be had: fail, or take the best there is.
enum class Missing { fail, coarser };
/// Where tiles may come from: as the entries and the store allow, including
/// downloads; packages and caches; packages only (the same numbers anywhere, any time).
enum class Network { download, offline, packages };
/// What the heights are above.
enum class Reference { ellipsoid, msl };
/// The sea: heights below mean sea level raised to it, or as the source has them.
enum class Sea { surface, floor };

/// A prepare's memory, unless the request says otherwise: decoded tiles, 4 bytes a sample.
constexpr std::int64_t DEFAULT_BUDGET = std::int64_t{512} << 20;

struct Request {
    /// The sources by name, the most detailed first. Empty: the layer's own order, with
    /// the sources of the surface asked for (terrain: the terrain sources; surface: the
    /// surface sources, then the terrain ones).
    std::vector<std::string> sources;
    Surface surface = Surface::terrain;
    /// One of the two: an area (west, south, east, north in degrees; an east below the
    /// west crosses 180), or points (copied: the prepare is asynchronous).
    std::optional<std::array<double, 4>> area;
    std::vector<double> lon;
    std::vector<double> lat;
    /// The detail: metres on the ground per sample, or a level (>= 0, before
    /// detail_m).
    double detail_m = 0.0;
    int level = -1;
    Missing missing = Missing::fail;
    Network network = Network::download;
    Reference reference = Reference::ellipsoid;
    Sea sea = Sea::surface;
    /// The most memory the prepare may hold; one that would need more fails before it
    /// starts.
    std::int64_t budget_bytes = DEFAULT_BUDGET;
};

/// What a request would need of one source.
struct SourceNeed {
    std::string name;
    int level = 0;        // the level it would use
    double pixel_m = 0.0; // the level's pixel on the ground, its longer side, at the request's
                          // latitude nearest the equator
    std::int64_t tiles = 0;
};

/// What a request would need: tiles at the levels chosen, and the memory of them decoded.
/// An upper bound: a later source's tiles are loaded only where an earlier one has no data.
struct Need {
    std::int64_t tiles = 0;
    std::int64_t bytes = 0;
    std::vector<SourceNeed> sources;
};

/// What made a prepare's answer, per source.
struct SourceReport {
    std::string name;
    std::string title;
    std::string attribution;
    std::string height_reference; // as the source claims it
    Encoding encoding = Encoding::terrarium;
    Surface surface = Surface::terrain;
    int level = 0;
    double pixel_m = 0.0;
    std::vector<int> levels_used;   // the level, then coarser ones that stood in (coarser)
    int tiles_used = 0;             // at the level, with data
    int tiles_no_data = 0;          // the source has none there
    int tiles_missing = 0;          // not to be had now: not fetched, or failed
    int tiles_not_needed = 0;       // an earlier source has data all over them
    std::vector<std::string> stores; // the store files that gave tiles
    bool downloaded = false;
};

struct Report {
    bool finished = false; // false while the prepare is under way
    bool ok = false;
    std::string error;     // why it failed
    Need need;
    std::vector<SourceReport> sources;
    std::string geoid;     // the geoid grid's title, when heights were converted with it
    std::vector<std::string> problems; // tiles that could not be read or decoded, and why
};

using Handle = std::int64_t;
/// Called once when a prepare has finished (ok or not), on the Host's thread; not when the
/// handle was released before.
using Done = std::function<void(Handle, const Report&)>;

/// The height layer: heights where they are asked for, at the detail asked for, from the
/// sources in their order, with no view in it.
///
/// Asking has two steps: prepare (asynchronous: the tiles are read, downloaded when
/// allowed, and decoded on the Host's thread) and sample (at once, from what a prepare made
/// ready, on any thread). A decoded tile is in memory once, whoever uses it, and stays while
/// a handle holds it.
class Heights {
public:
    /// sources: in their order, the most detailed first. store_root: the folder of their
    /// store files (heights/, beside heights.json); packages are relative to it (unless
    /// their paths are absolute), and a source with a URL has its cache there; "" for
    /// none. geoid: for converting heights between the ellipsoid and mean sea level; a
    /// request that needs it fails without it.
    Heights(globe_device::Host& host, std::vector<HeightSource> sources, std::string store_root,
            std::shared_ptr<const globe_geoid::Geoid> geoid);
    ~Heights();
    Heights(const Heights&) = delete;
    Heights& operator=(const Heights&) = delete;

    const std::vector<HeightSource>& sources() const;
    /// The User-Agent of downloads ("MapGlobe/0.1" unless set).
    void set_user_agent(const std::string& user_agent);

    /// What a request would need, at once: it reads nothing. (How much of it is
    /// not on the disk: prepare it offline with coarser, and read tiles_missing.) Throws
    /// std::invalid_argument for a request that is not one (no area or points, both, a
    /// latitude outside -90..90, an unknown source, no detail, heights to convert and no
    /// geoid).
    Need need(const Request& request) const;
    /// Start a prepare; any thread. done is called once, on the Host's thread, when it has
    /// finished. Throws std::invalid_argument as need(). A prepare whose need is over its
    /// budget fails before it reads anything; with Missing::fail, one fails at the first
    /// source with a tile missing at its level.
    Handle prepare(const Request& request, Done done = {});
    /// prepare, and wait until it has finished: pumps a Host without a thread of its own
    /// (FileHost), else waits for the Host's thread. Never on the Host's own thread (the GUI
    /// thread of the Qt Host) nor in the browser.
    Handle prepare_and_wait(const Request& request);
    /// Let go of what the prepare holds. The handle is unknown afterwards.
    void release(Handle handle);
    /// The report; finished is false while the prepare is under way. Throws
    /// std::invalid_argument for an unknown handle.
    Report report(Handle handle) const;

    /// Heights at the points (degrees): out[i] for (lon[i], lat[i]), in metres above the
    /// request's reference; NaN where no source has data. Any thread, several at once.
    /// What was prepared: an area's points; for points, any point whose tiles were prepared
    /// (the points given, and others near them). Throws std::invalid_argument for sizes
    /// that differ, a point that is not a number, an unknown handle or one that has not
    /// finished well, and std::out_of_range for a point outside what was prepared.
    void sample(Handle handle, std::span<const double> lon, std::span<const double> lat,
                std::span<double> out) const;
    /// A grid of samples over an area (west, south, east, north): columns x rows, row by
    /// row from the north, each from the west; the corners are the area's corners (one
    /// column or row: its middle).
    std::vector<float> grid(Handle handle, std::array<double, 4> area, int columns,
                            int rows) const;
    /// True bounds of what sample() returns in an area of what was prepared:
    /// lowest and highest, NaN when nothing there has data.
    std::array<double, 2> lowest_highest(Handle handle, std::array<double, 4> area) const;
    /// Give a layer made without a geoid its geoid, once: the browser fetches the grid
    /// after the view has made its layer. Until then, requests that need it
    /// are refused, as without one. Any thread. Throws std::invalid_argument for none, or
    /// when the layer has one already.
    void set_geoid(std::shared_ptr<const globe_geoid::Geoid> geoid);
    /// The layer has a geoid (given when it was made, or by set_geoid).
    bool has_geoid() const;
    /// The geoid's height above the ellipsoid at the points. Throws
    /// std::invalid_argument without a geoid.
    void geoid_height(std::span<const double> lon, std::span<const double> lat,
                      std::span<double> out) const;
    /// The geoid's lowest and highest height above the ellipsoid over an area (west, south,
    /// east, north; an east below the west crosses 180): true bounds of geoid_height in it.
    /// Throws std::invalid_argument without a geoid.
    std::array<double, 2> geoid_range(std::array<double, 4> area) const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace mapglobe::globe_heights
