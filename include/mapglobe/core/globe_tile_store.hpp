// GlobeTileStore: the tile store, one GeoPackage file per tile set (docs/tile-store.md).
//
// A TileStore is one SQLite connection to one file. It has no threads, and one thread at
// a time uses it: the Host gives each reading thread its own, and each cache file one
// writer (docs/tile-store.md, section 5). The rules of what is kept, and for how long,
// are here (section 4). Other programs can write the same format with their own code.

#pragma once

#include <mapglobe/core/globe_tiles.hpp>

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace mapglobe::tile_store {

constexpr int FORMAT = 1;                         // MapGlobe's tables (section 3.2)
constexpr std::int64_t DAY = 86400;               // seconds
constexpr int MISSING_DAYS = 30;                  // a 404 or 410 is believed this long
constexpr double TRIM_TO = 0.9;                   // a trimmed cache keeps 90% of its limit
constexpr std::int64_t MEGABYTE = 1024 * 1024;    // cache_mb, as Windows counts file sizes
constexpr int BUSY_TIMEOUT_MS = 5000;             // waiting for another writer
constexpr int BATCH_ITEMS = 64;                   // a writer's transaction: at most this many
constexpr double BATCH_SECONDS = 0.5;             // items, or this long after the first
constexpr std::int32_t APPLICATION_ID = 0x47504B47; // "GPKG"
constexpr int USER_VERSION = 10400;               // GeoPackage 1.4.0
extern const char* const EXTENSION;               // "mapglobe_tile_store"

/// A store file's kind (section 2): a cache, written by the downloader and kept by the
/// rules, or an offline package, read-only and never expired.
enum class Kind { cache, package };
const char* kind_text(Kind kind);

/// A store file that cannot be made, opened, read or written; or one that is not a tile
/// set's.
class StoreError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// TileStore::create: the file is there already. Another program (or the other view in
/// this one) may have made it a moment ago: open it instead.
class StoreExists : public StoreError {
public:
    using StoreError::StoreError;
};

// ----------------------------------------------------------------- the format

struct CrsDefinition {
    int code = 0;
    std::string name;
    std::string wkt; // WKT 1, as GeoPackage's gpkg_spatial_ref_sys has it
};
/// The definition of EPSG:code that MapGlobe bundles (section 3.1), or nothing.
std::optional<CrsDefinition> bundled_crs(int code);
/// "EPSG:3857" (in any case) -> 3857; the aliases EPSG:900913 and EPSG:3785 -> 3857, and
/// CRS:84 -> 4326; anything else -> 0.
int epsg_code(const std::string& projection);
/// The bounds of a tile set's matrix: min_x, min_y, max_x, max_y (section 3.1).
std::array<double, 4> matrix_bounds(const globe_tiles::TileSet& tile_set);
/// Whether two tile sets have the same grid: projection, top left corner, resolution,
/// matrix size and tile size.
bool same_grid(const globe_tiles::TileSet& a, const globe_tiles::TileSet& b);
/// "png", "jpg" or "webp" from the bytes' signature, or "".
std::string image_type(std::span<const std::uint8_t> data);
/// An image's width and height from its header (PNG, JPEG, WebP), or nothing.
std::optional<std::array<int, 2>> image_size(std::span<const std::uint8_t> data);

// ----------------------------------------------------------------- the rules (section 4)

/// What MapGlobe's table keeps of a stored tile. Times are Unix seconds.
struct TileInfo {
    std::optional<std::int64_t> downloaded; // none: not downloaded into this file
    std::optional<std::string> etag;
    std::optional<std::int64_t> expires;
    std::int64_t used = 0;
};

/// A cache tile downloaded more than cache_days ago (none: kept for good).
bool expired(const TileInfo& info, std::optional<double> cache_days, std::int64_t now);
/// A 404 or 410 checked at `checked` still holds (MISSING_DAYS).
bool still_missing(std::int64_t checked, std::int64_t now);
/// A tile last used at `used` should have its use set to now (a day or more ago).
bool use_is_old(std::int64_t used, std::int64_t now);
/// When a downloaded tile goes stale, from the answer's headers: now + max-age when
/// Cache-Control gives one, else the Expires date, else nothing.
std::optional<std::int64_t> expires_from(const std::string& cache_control,
                                         const std::string& expires, std::int64_t now);
/// An HTTP date in its preferred form ("Sun, 06 Nov 1994 08:49:37 GMT") -> Unix seconds.
/// The obsolete forms give nothing.
std::optional<std::int64_t> parse_http_date(const std::string& text);

// ----------------------------------------------------------------- the store

struct TileKey {
    int z = 0;
    int x = 0;
    int y = 0;
    auto operator<=>(const TileKey&) const = default;
};

/// A tile to store, with what the server said about it.
struct TileWrite {
    TileKey key;
    std::vector<std::uint8_t> data;
    std::optional<std::int64_t> downloaded;
    std::optional<std::string> etag;
    std::optional<std::int64_t> expires;
};

/// What a writer writes in one transaction.
struct Batch {
    std::vector<TileWrite> tiles;
    std::vector<TileKey> missing; // the server said 404 or 410
    std::vector<TileKey> used;    // read, with an old use (use_is_old)

    std::size_t size() const { return tiles.size() + missing.size() + used.size(); }
    bool empty() const { return size() == 0; }
};

enum class Found {
    absent,  // not in the file: look further (section 2's reading order)
    tile,    // here: data and info
    expired, // here, but past cache_days: not shown, downloaded again (info only)
    missing, // the server does not have it (still_missing): not asked for
};

/// A gridded coverage's values (in globe_device, for the Host's answers).
using CoverageValues = globe_device::CoverageValues;

struct ReadResult {
    Found found = Found::absent;
    std::vector<std::uint8_t> data; // Found::tile
    TileInfo info;                  // Found::tile and Found::expired
    std::int64_t checked = 0;       // Found::missing
    /// A tile of a gridded coverage made elsewhere (section 3.3): how its values become
    /// heights. Nothing for other tiles.
    std::optional<CoverageValues> coverage;
};

/// Counts of what convert_folder and import_mbtiles stored and left out.
struct ConvertReport {
    std::int64_t tiles = 0;
    std::vector<std::string> skipped; // files that are not tiles, with the reason
};

class TileStore {
public:
    /// Make a new store file for a tile set: its table is named after it, and MapGlobe's
    /// table keeps its entry (tile_set.entry). Throws StoreExists if the file is there (an
    /// empty one is made), and StoreError if it cannot be written or the name is reserved
    /// (gpkg_, sqlite_, rtree_, mapglobe_). Two programs may make the same file at once:
    /// each takes the write lock and then looks, so the second gets StoreExists. The file
    /// stays empty until the commit.
    static TileStore create(const std::string& path, const globe_tiles::TileSet& tile_set,
                            Kind kind, std::int64_t now);
    /// Open a store file: MapGlobe's, or a GeoPackage made elsewhere (read-only, as a
    /// package, section 3.3). table: the tile table, when the file has more than one.
    /// Throws StoreError if it cannot be opened or is not a tile set's GeoPackage.
    static TileStore open(const std::string& path, bool read_only, const std::string& table = "");
    /// A store file's bytes, read-only (the browser's offline packages).
    static TileStore open_bytes(std::span<const std::uint8_t> bytes, const std::string& table = "");

    TileStore(TileStore&&) noexcept;
    TileStore& operator=(TileStore&&) noexcept;
    ~TileStore();

    const std::string& path() const;
    /// The tile table (the tile set's name in MapGlobe's files).
    const std::string& table() const;
    Kind kind() const;
    bool read_only() const;
    /// The file has MapGlobe's tables (section 3.2).
    bool mapglobe_file() const;
    /// The tile table is a gridded coverage (heights) made elsewhere (section 3.3).
    bool coverage() const;
    /// The tile set's entry (JSON text): stored, or made from the GeoPackage's tables.
    const std::string& entry() const;
    /// The tile set of the entry, named after the table.
    globe_tiles::TileSet tile_set() const;

    /// Look up a tile. cache_days: the tile set's (packages never expire). In a gridded
    /// coverage made elsewhere (heights), a tile that is absent inside the file's bounds and
    /// zoom levels is Found::missing: GDAL does not write tiles that are all no data.
    ReadResult read(const TileKey& key, std::optional<double> cache_days, std::int64_t now);
    /// Write a batch in one transaction; the tiles' and the uses' time is `now`.
    void write(const Batch& batch, std::int64_t now);
    /// basemaps.json's entry for this file's tile set wins over the stored one. False
    /// (and nothing changes) when the grid differs: then the file is not that tile set's.
    /// A changed url_template clears the missing list.
    bool update_entry(const globe_tiles::TileSet& tile_set);
    /// Delete the tiles downloaded more than cache_days ago; returns how many.
    std::int64_t purge(double cache_days, std::int64_t now);
    /// Delete the least recently used tiles until TRIM_TO of max_bytes is left, if the
    /// tiles take more than max_bytes; returns how many.
    std::int64_t trim(std::int64_t max_bytes);
    std::int64_t tile_count();
    /// The number of tiles at each zoom level that has any.
    std::map<int, std::int64_t> zoom_counts();
    std::int64_t tile_bytes(); // the sum of the tile_data lengths
    std::int64_t missing_count();
    /// Checkpoint and leave WAL mode: a finished package, one file to copy.
    void finish();

    struct Impl; // the connection and what was read of the file (in the .cpp)

private:
    explicit TileStore(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

/// A z/y/x folder into a new store file: a cache whose tiles were downloaded at
/// their files' modification times when the tile set has a URL, else a package.
ConvertReport convert_folder(const std::string& folder, const globe_tiles::TileSet& tile_set,
                             const std::string& path, std::int64_t now);
/// An MBTiles file into a new package named `name` (section 3.4).
ConvertReport import_mbtiles(const std::string& mbtiles, const std::string& name,
                             const std::string& path, std::int64_t now);

} // namespace mapglobe::tile_store
