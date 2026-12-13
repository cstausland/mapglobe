#include <mapglobe/core/globe_heights.hpp>

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_tile_store.hpp>

#include <lodepng.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace mapglobe::globe_heights {

namespace {

using ordered_json = nlohmann::ordered_json;

[[noreturn]] void refuse(const std::string& name, const std::string& what) {
    throw std::runtime_error("height source " + name + ": " + what);
}

std::string text_field(const ordered_json& entry, const char* key, const std::string& fallback,
                       const std::string& name) {
    const auto found = entry.find(key);
    if (found == entry.end()) {
        return fallback;
    }
    if (!found->is_string()) {
        refuse(name, std::string(key) + " is not a text");
    }
    return found->get<std::string>();
}

std::optional<double> number_field(const ordered_json& object, const char* key,
                                   const std::string& name) {
    const auto found = object.find(key);
    if (found == object.end() || found->is_null()) {
        return std::nullopt;
    }
    if (!found->is_number()) {
        refuse(name, std::string(key) + " is not a number");
    }
    return found->get<double>();
}

Coverage coverage_of(const ordered_json& entry, const std::string& name) {
    Coverage c;
    const auto found = entry.find("coverage");
    if (found == entry.end()) {
        return c;
    }
    if (!found->is_object()) {
        refuse(name, "coverage is not an object");
    }
    const ordered_json& cov = *found;
    if (const std::string datatype = text_field(cov, "datatype", "integer", name);
        datatype != "integer") {
        refuse(name, "a coverage of datatype '" + datatype +
                         "' (TIFF tiles) is not read; make it with 16-bit PNG tiles "
                         "(GDAL's TILE_FORMAT=PNG)");
    }
    c.scale = number_field(cov, "scale", name).value_or(1.0);
    c.offset = number_field(cov, "offset", name).value_or(0.0);
    c.data_null = number_field(cov, "data_null", name);
    const std::string cell = text_field(cov, "grid_cell_encoding", "grid-value-is-center", name);
    if (cell == "grid-value-is-center") {
        c.cell = CellEncoding::center;
    } else if (cell == "grid-value-is-area") {
        c.cell = CellEncoding::area;
    } else if (cell == "grid-value-is-corner") {
        c.cell = CellEncoding::corner;
    } else {
        refuse(name, "grid_cell_encoding '" + cell + "' is not grid-value-is-center, "
                     "grid-value-is-area or grid-value-is-corner");
    }
    if (!std::isfinite(c.scale) || c.scale == 0.0 || !std::isfinite(c.offset)) {
        refuse(name, "the coverage's scale and offset must be finite, and the scale not 0");
    }
    return c;
}

HeightSource source_of(const std::string& name, const ordered_json& entry) {
    if (!entry.is_object()) {
        refuse(name, "the entry is not an object");
    }
    HeightSource s;
    s.tile_set = globe_tiles::parse_tile_set(name, entry.dump());
    const int kind = s.tile_set.kind();
    if (kind != globe_tiles::KIND_MERCATOR && kind != globe_tiles::KIND_GEOGRAPHIC) {
        refuse(name, "its grid is not Web Mercator or EPSG:4326 (" +
                         (s.tile_set.projection.empty() ? std::string("no projection")
                                                        : s.tile_set.projection) +
                         "); make it into a package with GDAL first");
    }
    const std::string encoding = text_field(entry, "encoding", "", name);
    if (encoding == "terrarium") {
        s.encoding = Encoding::terrarium;
    } else if (encoding == "gpkg_coverage") {
        s.encoding = Encoding::gpkg_coverage;
        s.coverage = coverage_of(entry, name);
    } else if (encoding.empty()) {
        refuse(name, "no encoding (terrarium or gpkg_coverage)");
    } else {
        refuse(name, "encoding '" + encoding + "' is not terrarium or gpkg_coverage");
    }
    s.height_reference = text_field(entry, "height_reference", "msl", name);
    if (s.height_reference.empty()) {
        refuse(name, "height_reference is empty");
    }
    const std::string surface = text_field(entry, "surface", "terrain", name);
    if (surface == "terrain") {
        s.surface = Surface::terrain;
    } else if (surface == "surface") {
        s.surface = Surface::surface;
    } else {
        refuse(name, "surface '" + surface + "' is not terrain or surface");
    }
    s.no_data = number_field(entry, "no_data", name);
    return s;
}

[[noreturn]] void bad_tile(const std::string& what) {
    throw std::runtime_error("height tile: " + what);
}

/// The PNG's header, checked to be a tile_size square.
lodepng::State inspect(std::span<const std::uint8_t> png, int tile_size) {
    lodepng::State state;
    unsigned width = 0;
    unsigned height = 0;
    if (const unsigned error = lodepng_inspect(&width, &height, &state, png.data(), png.size())) {
        bad_tile(std::string("not a PNG file (") + lodepng_error_text(error) + ")");
    }
    if (width != static_cast<unsigned>(tile_size) || height != static_cast<unsigned>(tile_size)) {
        bad_tile(std::to_string(width) + " x " + std::to_string(height) +
                 " pixels in a tile set of " + std::to_string(tile_size) + "-pixel tiles");
    }
    return state;
}

std::vector<unsigned char> decode_as(std::span<const std::uint8_t> png, lodepng::State& state,
                                     LodePNGColorType type, unsigned bitdepth) {
    state.info_raw.colortype = type;
    state.info_raw.bitdepth = bitdepth;
    std::vector<unsigned char> pixels;
    unsigned width = 0;
    unsigned height = 0;
    if (const unsigned error = lodepng::decode(pixels, width, height, state, png.data(), png.size())) {
        bad_tile(std::string("the PNG could not be decoded (") + lodepng_error_text(error) + ")");
    }
    return pixels;
}

void find_bounds(HeightTile& tile) {
    for (const float h : tile.heights) {
        if (std::isnan(h)) {
            tile.complete = false;
        } else {
            if (std::isnan(tile.lowest) || h < tile.lowest) {
                tile.lowest = h;
            }
            if (std::isnan(tile.highest) || h > tile.highest) {
                tile.highest = h;
            }
        }
    }
}

} // namespace

std::vector<HeightSource> parse_height_sources(const std::string& text) {
    ordered_json data;
    try {
        data = ordered_json::parse(text);
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(std::string("heights.json: ") + e.what());
    }
    if (!data.is_object()) {
        throw std::runtime_error("heights.json: not an object of entries");
    }
    std::vector<HeightSource> result;
    for (auto it = data.begin(); it != data.end(); ++it) {
        result.push_back(source_of(it.key(), it.value()));
    }
    return result;
}

HeightSource parse_height_source(const std::string& name, const std::string& entry) {
    ordered_json data;
    try {
        data = ordered_json::parse(entry);
    } catch (const nlohmann::json::exception& e) {
        refuse(name, e.what());
    }
    return source_of(name, data);
}

HeightSource package_source(const std::string& path) {
    const tile_store::TileStore store = tile_store::TileStore::open(path, true);
    HeightSource s = parse_height_source(store.table(), store.entry());
    s.tile_set.packages = {path};
    s.tile_set.folder.clear(); // no folder, and no cache of its own
    return s;
}

HeightTile decode_terrarium(std::span<const std::uint8_t> png, int tile_size,
                            std::optional<double> no_data) {
    lodepng::State state = inspect(png, tile_size);
    const std::vector<unsigned char> rgb = decode_as(png, state, LCT_RGB, 8);
    HeightTile tile;
    tile.width = tile_size;
    tile.height = tile_size;
    tile.heights.resize(static_cast<std::size_t>(tile_size) * tile_size);
    for (std::size_t i = 0; i < tile.heights.size(); ++i) {
        // Exact in float32: whole metres up to 32768 and 1/256 m steps need 23 bits.
        const double h = rgb[3 * i] * 256.0 + rgb[3 * i + 1] + rgb[3 * i + 2] / 256.0 - 32768.0;
        tile.heights[i] = no_data && h == *no_data ? std::numeric_limits<float>::quiet_NaN()
                                                   : static_cast<float>(h);
    }
    find_bounds(tile);
    return tile;
}

HeightTile decode_coverage(std::span<const std::uint8_t> png, int tile_size,
                           const Coverage& coverage, double tile_scale, double tile_offset) {
    lodepng::State state = inspect(png, tile_size);
    const LodePNGColorMode& colour = state.info_png.color;
    if (colour.colortype != LCT_GREY || (colour.bitdepth != 8 && colour.bitdepth != 16)) {
        bad_tile("a coverage's tile must be 16-bit or 8-bit greyscale, without alpha (colour "
                 "type " + std::to_string(colour.colortype) + " with " +
                 std::to_string(colour.bitdepth) + " bits)");
    }
    // The values as they are: an 8-bit tile is not widened to 16 bits (GDAL reads it so).
    const bool wide = colour.bitdepth == 16;
    const std::vector<unsigned char> raw = decode_as(png, state, LCT_GREY, wide ? 16 : 8);
    HeightTile tile;
    tile.width = tile_size;
    tile.height = tile_size;
    tile.heights.resize(static_cast<std::size_t>(tile_size) * tile_size);
    for (std::size_t i = 0; i < tile.heights.size(); ++i) {
        const double value = wide ? (raw[2 * i] << 8 | raw[2 * i + 1]) : raw[i];
        tile.heights[i] =
            coverage.data_null && value == *coverage.data_null
                ? std::numeric_limits<float>::quiet_NaN()
                : static_cast<float>((value * tile_scale + tile_offset) * coverage.scale +
                                     coverage.offset);
    }
    find_bounds(tile);
    return tile;
}

HeightTile decode_height_tile(const HeightSource& source, std::span<const std::uint8_t> png,
                              double tile_scale, double tile_offset) {
    if (source.encoding == Encoding::terrarium) {
        return decode_terrarium(png, source.tile_set.tile_size, source.no_data);
    }
    return decode_coverage(png, source.tile_set.tile_size, source.coverage, tile_scale,
                           tile_offset);
}

// ----------------------------------------------------------------- asking for heights

namespace {

namespace gd = globe_device;
namespace gt = globe_tiles;

constexpr double PI = 3.14159265358979323846;
constexpr double NAN_D = std::numeric_limits<double>::quiet_NaN();
constexpr int MAX_IN_FLIGHT = 16;         // tile loads at a time, per prepare
constexpr std::size_t MAX_PROBLEMS = 100; // listed in a report; the rest are counted
constexpr double EDGE = 1e-9;             // degrees: an area's edge, as given or computed

[[noreturn]] void bad_request(const std::string& what) {
    throw std::invalid_argument("heights: " + what);
}

std::int64_t floor_div(std::int64_t a, std::int64_t b) {
    const std::int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

std::int64_t wrap(std::int64_t a, std::int64_t n) {
    const std::int64_t m = a % n;
    return m < 0 ? m + n : m;
}

/// A longitude in -180..180 (180 itself becomes -180).
double normal_lon(double lon) {
    return lon - 360.0 * std::floor((lon + 180.0) / 360.0);
}

std::uint64_t tile_key(std::int64_t x, std::int64_t y) {
    return (static_cast<std::uint64_t>(x) << 32) | static_cast<std::uint64_t>(y);
}

std::string size_text(std::int64_t bytes) {
    if (bytes < 1024) {
        return std::to_string(bytes) + " bytes";
    }
    char text[32];
    const bool mb = bytes >= 1024 * 1024;
    std::snprintf(text, sizeof text, mb ? "%.1f MB" : "%.1f KB",
                  static_cast<double>(bytes) / (mb ? 1024.0 * 1024.0 : 1024.0));
    return text;
}

std::string number(double value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.9g", value);
    return text;
}

/// One level of a source's grid, in pixels: u eastwards from 180W, v southwards from the
/// grid's top (90N, or Web Mercator's limit). Both grids are the whole world
/// (parse_height_source refuses others), so columns wrap.
struct Grid {
    bool mercator = false;
    std::int64_t tile = 256;
    std::int64_t columns = 1; // of tiles
    std::int64_t rows = 1;
    std::int64_t width = 0; // of pixels
    std::int64_t height = 0;
    double cell = 0.5; // where a pixel's value lies, from its top-left corner

    Grid(const HeightSource& s, int z) : Grid(s, z, s.tile_set.kind() == gt::KIND_MERCATOR) {}
    /// With the projection known (TileSet::kind() is slow for every point)
    Grid(const HeightSource& s, int z, bool web_mercator)
        : mercator(web_mercator), tile(s.tile_set.tile_size),
          columns(std::int64_t{s.tile_set.matrix_size_z0[0]} << z),
          rows(std::int64_t{s.tile_set.matrix_size_z0[1]} << z), width(columns * tile),
          height(rows * tile),
          cell(s.encoding == Encoding::gpkg_coverage && s.coverage.cell == CellEncoding::corner
                   ? 0.0
                   : 0.5) {}

    /// The grid has heights at this latitude (Web Mercator: up to its limit).
    bool has(double lat) const { return !mercator || std::abs(lat) <= gt::MERCATOR_LIMIT; }
    double u(double lon) const { return (lon + 180.0) / 360.0 * static_cast<double>(width); }
    double v(double lat) const {
        if (mercator) {
            return (PI - gt::mercator_y(lat)) / (2.0 * PI) * static_cast<double>(height);
        }
        return (90.0 - lat) / 180.0 * static_cast<double>(height);
    }
    double lon(double u) const { return u / static_cast<double>(width) * 360.0 - 180.0; }
    double lat(double v) const {
        const double t = std::clamp(v / static_cast<double>(height), 0.0, 1.0);
        if (mercator) {
            return std::atan(std::sinh(PI - 2.0 * PI * t)) * 180.0 / PI;
        }
        return 90.0 - 180.0 * t;
    }
};

/// Tiles x0..x1 (unwrapped: taken modulo the columns; fewer than all of them apart) by
/// y0..y1, and the pixels px0..px1 (unwrapped too) by py0..py1 among them.
struct Window {
    std::int64_t x0 = 0, x1 = -1, y0 = 0, y1 = -1;
    std::int64_t px0 = 0, px1 = -1, py0 = 0, py1 = -1;

    std::int64_t count() const { return x1 < x0 || y1 < y0 ? 0 : (x1 - x0 + 1) * (y1 - y0 + 1); }
    /// f(x, y, unwrapped x) for each tile.
    template <class F>
    void each(const Grid& g, F&& f) const {
        for (std::int64_t y = y0; y <= y1; ++y) {
            for (std::int64_t x = x0; x <= x1; ++x) {
                f(wrap(x, g.columns), y, x);
            }
        }
    }
};

/// The tiles with the pixels that bilinear samples at the pixel positions u0..u1 by v0..v1
/// read (those with a weight above 0), and pad pixels more around them.
Window pixel_window(const Grid& g, double u0, double u1, double v0, double v1, double pad) {
    Window w;
    w.px0 = static_cast<std::int64_t>(std::floor(u0 - g.cell - pad));
    w.px1 = static_cast<std::int64_t>(std::ceil(u1 - g.cell + pad));
    if (w.px1 - w.px0 + 1 >= g.width) {
        w.px0 = 0;
        w.px1 = g.width - 1;
    }
    w.py0 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(v0 - g.cell - pad)), 0,
                                     g.height - 1);
    w.py1 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::ceil(v1 - g.cell + pad)), 0,
                                     g.height - 1);
    w.x0 = floor_div(w.px0, g.tile);
    w.x1 = floor_div(w.px1, g.tile);
    w.y0 = w.py0 / g.tile;
    w.y1 = w.py1 / g.tile;
    return w;
}

/// An area with its east unwrapped: west <= east, east up to 540.
struct Area {
    double west = 0.0;
    double south = 0.0;
    double east = 0.0;
    double north = 0.0;
};

Window area_window(const Grid& g, const Area& a) {
    return pixel_window(g, g.u(a.west), g.u(a.east), g.v(a.north), g.v(a.south), 0.0);
}

/// A pixel's longer side on the ground (metres), the largest anywhere between the two
/// latitudes (degrees from the equator): east-west where it is nearest, and (EPSG:4326)
/// north-south where it is farthest.
double pixel_metres(const Grid& g, double near_lat, double far_lat) {
    const auto prime = [](double phi) { // N: the prime vertical's radius of curvature
        const double s = std::sin(phi);
        return globe_math::WGS84_A / std::sqrt(1.0 - globe_math::WGS84_E2 * s * s);
    };
    const auto meridian = [](double phi) { // M: the meridian's
        const double s = std::sin(phi);
        return globe_math::WGS84_A * (1.0 - globe_math::WGS84_E2) /
               std::pow(1.0 - globe_math::WGS84_E2 * s * s, 1.5);
    };
    const double near = std::min(near_lat, g.mercator ? gt::MERCATOR_LIMIT : 90.0) * PI / 180.0;
    const double east = 2.0 * PI / static_cast<double>(g.width) * prime(near) * std::cos(near);
    if (g.mercator) {
        return east; // its north-south side is shorter: M <= N
    }
    const double north = PI / static_cast<double>(g.height) * meridian(far_lat * PI / 180.0);
    return std::max(east, north);
}

int choose_level(const HeightSource& s, const Request& r, double near_lat, double far_lat) {
    const int lowest = s.tile_set.min_zoom;
    const int highest = std::max(s.tile_set.max_zoom, lowest);
    if (r.level >= 0) {
        return std::clamp(r.level, lowest, highest);
    }
    for (int z = lowest; z <= highest; ++z) {
        if (pixel_metres(Grid(s, z), near_lat, far_lat) <= r.detail_m * (1.0 + 1e-9)) {
            return z;
        }
    }
    return highest;
}

struct Loaded {
    enum class State : std::uint8_t {
        data,       // decoded: tile
        no_data,    // the source has none here
        missing,    // not to be had now
        not_needed, // earlier sources have heights wherever it would be used
    };
    State state = State::missing;
    std::shared_ptr<const HeightTile> tile;
    /// missing: coarser tiles stand in for it, and none of those have NaN (or no data).
    bool covered = false;
};
using State = Loaded::State;
using TileMap = std::unordered_map<std::uint64_t, Loaded>;

/// A source's tiles in a prepare: at its level, and the coarser ones that stand in.
struct SourceTiles {
    int index = 0; // in the layer's sources
    HeightSource source;
    int level = 0;
    bool ellipsoid = false;   // its heights are above the ellipsoid
    bool needs_geoid = false; // to convert them, or to find the sea
    bool mercator = false;    // Web Mercator (else EPSG:4326)
    std::map<int, TileMap, std::greater<>> levels;
};

struct Prepared {
    std::optional<Area> area; // an area's request; points: none
    Reference reference = Reference::ellipsoid;
    Sea sea = Sea::surface;
    std::vector<SourceTiles> sources;
    std::shared_ptr<const globe_geoid::Geoid> geoid;
    Report report;
};

/// One source's height at a point, as the source has it, interpolated in its pixel grid;
/// NaN where it has no data. Where a tile is missing, a coarser level answers.
/// unprepared: a tile it needs at its level is not in the prepare.
double source_height(const SourceTiles& st, double lon, double lat, bool& unprepared) {
    const HeightSource& s = st.source;
    if (!Grid(s, st.level, st.mercator).has(lat)) {
        return NAN_D;
    }
    for (const auto& [level, tiles] : st.levels) {
        const Grid g(s, level, st.mercator);
        const double fu = g.u(lon) - g.cell;
        const double fv = g.v(lat) - g.cell;
        const double i = std::floor(fu);
        const double j = std::floor(fv);
        const double ax = fu - i;
        const double ay = fv - j;
        const std::int64_t columns[2] = {wrap(static_cast<std::int64_t>(i), g.width),
                                         wrap(static_cast<std::int64_t>(i) + 1, g.width)};
        const std::int64_t rows[2] = {
            std::clamp<std::int64_t>(static_cast<std::int64_t>(j), 0, g.height - 1),
            std::clamp<std::int64_t>(static_cast<std::int64_t>(j) + 1, 0, g.height - 1)};
        const double wx[2] = {1.0 - ax, ax};
        const double wy[2] = {1.0 - ay, ay};
        double sum = 0.0;
        bool coarser = false;
        bool none = false;
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) {
                const double weight = wx[a] * wy[b];
                if (weight == 0.0) {
                    continue;
                }
                const auto found = tiles.find(tile_key(columns[a] / g.tile, rows[b] / g.tile));
                if (found == tiles.end() || found->second.state == State::not_needed) {
                    if (level == st.level) {
                        unprepared = true;
                        return NAN_D;
                    }
                    coarser = true; // not loaded at this level: a coarser one may have it
                    continue;
                }
                const Loaded& loaded = found->second;
                if (loaded.state == State::missing) {
                    coarser = true;
                } else if (loaded.state == State::no_data) {
                    none = true;
                } else {
                    const float h = loaded.tile->at(static_cast<int>(columns[a] % g.tile),
                                                    static_cast<int>(rows[b] % g.tile));
                    if (std::isnan(h)) {
                        none = true;
                    } else {
                        sum += weight * h;
                    }
                }
            }
        }
        if (!coarser) {
            return none ? NAN_D : sum;
        }
    }
    return NAN_D; // missing at every level
}

/// A source's height at a point, above what the prepare asked for.
double convert(const Prepared& p, const SourceTiles& st, double h, double lon, double lat) {
    if (!st.needs_geoid) {
        // The same reference; the sea at 0 (a source above the ellipsoid needs the geoid)
        return p.sea == Sea::surface && !st.ellipsoid ? std::max(h, 0.0) : h;
    }
    const double n = p.geoid->height(lon, lat);
    double above_sea = st.ellipsoid ? h - n : h;
    if (p.sea == Sea::surface) {
        above_sea = std::max(above_sea, 0.0);
    }
    return p.reference == Reference::ellipsoid ? above_sea + n : above_sea;
}

/// The height at a point from the first `count` sources (all: -1), converted.
double height_at(const Prepared& p, double lon, double lat, bool& unprepared,
                 std::size_t count = static_cast<std::size_t>(-1)) {
    const double x = normal_lon(lon);
    for (std::size_t k = 0; k < p.sources.size() && k < count; ++k) {
        const SourceTiles& st = p.sources[k];
        const double h = source_height(st, x, lat, unprepared);
        if (unprepared) {
            return NAN_D;
        }
        if (!std::isnan(h)) {
            return convert(p, st, h, lon, lat);
        }
    }
    return NAN_D;
}

bool in_area(const Area& a, double lon, double lat) {
    if (lat < a.south - EDGE || lat > a.north + EDGE) {
        return false;
    }
    for (const double shift : {-360.0, 0.0, 360.0}) {
        if (lon + shift >= a.west - EDGE && lon + shift <= a.east + EDGE) {
            return true;
        }
    }
    return false;
}

Area unwrap(const std::array<double, 4>& area, const char* what) {
    const auto [west, south, east, north] = area;
    for (const double value : area) {
        if (!std::isfinite(value)) {
            bad_request(std::string(what) + " has an edge that is not a number");
        }
    }
    if (west < -180.0 || west > 180.0 || east < -180.0 || east > 180.0) {
        bad_request(std::string(what) + "'s west and east must be in -180..180 (an east below the "
                    "west crosses 180)");
    }
    if (south < -90.0 || north > 90.0 || south > north) {
        bad_request(std::string(what) + "'s south and north must be in -90..90, the south not "
                    "above the north");
    }
    return Area{west, south, east >= west ? east : east + 360.0, north};
}

/// What need() works out for a request.
struct Plan {
    std::vector<int> sources; // indices into the layer's sources
    std::vector<int> levels;
    std::optional<Area> area;
    Need need;
};

class Job;

} // namespace

struct Heights::Impl : std::enable_shared_from_this<Heights::Impl> {
    Impl(gd::Host& host_, std::vector<HeightSource> sources_, std::string root_,
         std::shared_ptr<const globe_geoid::Geoid> geoid_)
        : host(host_), sources(std::move(sources_)), root(std::move(root_)),
          geoid_grid(std::move(geoid_)) {}

    gd::Host& host;
    const std::vector<HeightSource> sources;
    const std::string root;
    // The geoid: given when the layer is made, or later, once (set_geoid)
    mutable std::mutex geoid_mutex;
    std::shared_ptr<const globe_geoid::Geoid> geoid_grid;
    std::shared_ptr<const globe_geoid::Geoid> geoid() const {
        const std::lock_guard lock(geoid_mutex);
        return geoid_grid;
    }

    struct Entry {
        std::shared_ptr<const Prepared> ready; // when finished
        std::shared_ptr<Job> job;              // while under way
        Need need;
    };
    /// A decoded tile: the source, its level, the tile, and where it came from (a store
    /// file or a folder's file; a download is its cache's, or "url " and its URL without
    /// a cache).
    using Shared = std::tuple<int, int, std::uint64_t, std::string>;
    /// A look at one place for a tile under way (its Shared, with the kind of place: a
    /// cache is read, and downloaded into, under one name).
    using Pending = std::tuple<int, int, std::uint64_t, int, std::string>;
    /// What a look at a place gave, for every prepare that waited for it.
    struct Outcome {
        enum class Kind {
            tile,     // decoded
            absent,   // not there: look further
            no_data,  // the source does not have it
            failed,   // could not be read or downloaded
            bad_tile, // bytes that do not decode
        };
        Kind kind = Kind::absent;
        std::shared_ptr<const HeightTile> tile;
        std::string error;
        bool downloaded = false;
    };
    using Waiter = std::function<void(const Outcome&)>;

    mutable std::mutex mutex;
    std::condition_variable finished;
    std::string user_agent = "MapGlobe/0.1";
    Handle next_handle = 1;
    std::map<Handle, Entry> handles;
    std::map<Shared, std::weak_ptr<const HeightTile>> shared;
    std::map<Pending, std::vector<Waiter>> pending;

    Plan plan(const Request& r) const;
    std::shared_ptr<const Prepared> ready(Handle handle) const;

    /// Look at a place for a tile (start asks the Host), and tell waiter what it gave, on
    /// the Host's thread. Prepares that look at the same place at once share one look: a
    /// tile is read, downloaded and decoded once.
    void look(const Pending& key, const std::function<void(gd::BytesCallback)>& start,
              Waiter waiter) {
        {
            std::lock_guard lock(mutex);
            std::vector<Waiter>& waiters = pending[key];
            waiters.push_back(std::move(waiter));
            if (waiters.size() > 1) {
                return; // under way
            }
        }
        start([weak = weak_from_this(), key](gd::BytesAnswer answer) {
            if (const std::shared_ptr<Impl> impl = weak.lock()) {
                impl->answered(key, std::move(answer));
            }
        });
    }

    void answered(const Pending& key, gd::BytesAnswer answer) {
        using Result = gd::BytesAnswer::Result;
        auto outcome = std::make_shared<Outcome>();
        outcome->downloaded = answer.downloaded;
        switch (answer.result) {
        case Result::bytes: {
            // Decoded off the Host's thread where it has workers
            const HeightSource& s = sources[static_cast<std::size_t>(std::get<0>(key))];
            host.work(
                [outcome, encoding = s.encoding, size = s.tile_set.tile_size, no_data = s.no_data,
                 coverage = s.coverage, data = std::move(answer.data),
                 values = answer.coverage]() mutable {
                    try {
                        if (encoding == Encoding::terrarium) {
                            outcome->tile = std::make_shared<const HeightTile>(
                                decode_terrarium(data, size, no_data));
                        } else {
                            double tile_scale = 1.0;
                            double tile_offset = 0.0;
                            if (values) { // the file's own (a package made with GDAL)
                                coverage.scale = values->scale;
                                coverage.offset = values->offset;
                                coverage.data_null = values->data_null;
                                tile_scale = values->tile_scale;
                                tile_offset = values->tile_offset;
                            }
                            outcome->tile = std::make_shared<const HeightTile>(
                                decode_coverage(data, size, coverage, tile_scale, tile_offset));
                        }
                        outcome->kind = Outcome::Kind::tile;
                    } catch (const std::exception& e) {
                        outcome->kind = Outcome::Kind::bad_tile;
                        outcome->error = e.what();
                    }
                },
                [weak = weak_from_this(), key, outcome] {
                    if (const std::shared_ptr<Impl> impl = weak.lock()) {
                        impl->looked(key, *outcome);
                    }
                });
            return;
        }
        case Result::absent:
            outcome->kind = Outcome::Kind::absent;
            break;
        case Result::no_data:
            outcome->kind = Outcome::Kind::no_data;
            break;
        case Result::failed:
            outcome->kind = Outcome::Kind::failed;
            outcome->error = answer.error;
            break;
        }
        looked(key, *outcome);
    }

    void looked(const Pending& key, const Outcome& outcome) {
        std::vector<Waiter> waiters;
        {
            std::lock_guard lock(mutex);
            const auto found = pending.find(key);
            if (found != pending.end()) {
                waiters = std::move(found->second);
                pending.erase(found);
            }
            const std::string& origin = std::get<4>(key);
            if (outcome.tile && !origin.empty()) {
                shared[{std::get<0>(key), std::get<1>(key), std::get<2>(key), origin}] =
                    outcome.tile;
            }
        }
        for (const Waiter& waiter : waiters) {
            waiter(outcome);
        }
    }

    std::shared_ptr<const HeightTile> shared_tile(const Shared& key) {
        std::lock_guard lock(mutex);
        const auto found = shared.find(key);
        return found == shared.end() ? nullptr : found->second.lock();
    }
    void share_tile(const Shared& key, const std::shared_ptr<const HeightTile>& tile) {
        std::lock_guard lock(mutex);
        shared[key] = tile;
    }
    void sweep() {
        std::lock_guard lock(mutex);
        std::erase_if(shared, [](const auto& item) { return item.second.expired(); });
    }
};

Plan Heights::Impl::plan(const Request& r) const {
    Plan plan;
    // What and where
    const bool has_points = !r.lon.empty() || !r.lat.empty();
    if (r.area && has_points) {
        bad_request("a request has an area or points, not both");
    }
    if (!r.area && !has_points) {
        bad_request("a request needs an area or points");
    }
    double near_lat = 90.0;
    double far_lat = 0.0;
    if (r.area) {
        plan.area = unwrap(*r.area, "the area");
        const Area& a = *plan.area;
        near_lat = a.south <= 0.0 && a.north >= 0.0 ? 0.0
                                                    : std::min(std::abs(a.south), std::abs(a.north));
        far_lat = std::max(std::abs(a.south), std::abs(a.north));
    } else {
        if (r.lon.size() != r.lat.size()) {
            bad_request("lon and lat differ in length (" + std::to_string(r.lon.size()) + " and " +
                        std::to_string(r.lat.size()) + ")");
        }
        for (std::size_t i = 0; i < r.lon.size(); ++i) {
            if (!std::isfinite(r.lon[i]) || !std::isfinite(r.lat[i])) {
                bad_request("point " + std::to_string(i) + " is not a number");
            }
            if (r.lat[i] < -90.0 || r.lat[i] > 90.0) {
                bad_request("point " + std::to_string(i) + "'s latitude " + number(r.lat[i]) +
                            " is outside -90..90");
            }
            near_lat = std::min(near_lat, std::abs(r.lat[i]));
            far_lat = std::max(far_lat, std::abs(r.lat[i]));
        }
    }
    // The detail
    if (r.level < 0 && !(std::isfinite(r.detail_m) && r.detail_m > 0.0)) {
        bad_request("a request needs a detail (detail_m above 0) or a level (0 or more)");
    }
    if (r.budget_bytes <= 0) {
        bad_request("the budget must be above 0 bytes");
    }
    // The sources
    if (r.sources.empty()) {
        for (const Surface surface : {r.surface, Surface::terrain}) {
            for (std::size_t i = 0; i < sources.size(); ++i) {
                if (sources[i].surface == surface &&
                    std::find(plan.sources.begin(), plan.sources.end(), static_cast<int>(i)) ==
                        plan.sources.end()) {
                    plan.sources.push_back(static_cast<int>(i));
                }
            }
        }
        if (plan.sources.empty()) {
            bad_request(std::string("there is no height source of ") +
                        (r.surface == Surface::terrain ? "the terrain" : "the surface"));
        }
    } else {
        for (const std::string& name : r.sources) {
            const auto found = std::find_if(sources.begin(), sources.end(), [&](const auto& s) {
                return s.tile_set.name == name;
            });
            if (found == sources.end()) {
                bad_request("there is no height source '" + name + "'");
            }
            const int index = static_cast<int>(found - sources.begin());
            if (std::find(plan.sources.begin(), plan.sources.end(), index) != plan.sources.end()) {
                bad_request("the height source '" + name + "' is named twice");
            }
            plan.sources.push_back(index);
        }
    }
    // The geoid
    const bool want_ellipsoid = r.reference == Reference::ellipsoid;
    const bool have_geoid = geoid() != nullptr;
    for (const int index : plan.sources) {
        const HeightSource& s = sources[static_cast<std::size_t>(index)];
        const bool ellipsoid = s.height_reference == "ellipsoid";
        if ((ellipsoid != want_ellipsoid || (ellipsoid && r.sea == Sea::surface)) && !have_geoid) {
            bad_request("the heights of '" + s.tile_set.name + "' are above " +
                        (ellipsoid ? "the ellipsoid" : s.height_reference) +
                        ", and converting them needs the geoid, which this layer was not given");
        }
    }
    // The levels and tiles (rules 3 and 4)
    double bytes = 0.0;
    for (const int index : plan.sources) {
        const HeightSource& s = sources[static_cast<std::size_t>(index)];
        const int level = choose_level(s, r, near_lat, far_lat);
        const Grid g(s, level);
        std::int64_t tiles = 0;
        if (plan.area) {
            tiles = area_window(g, *plan.area).count();
        } else {
            std::unordered_set<std::uint64_t> keys;
            for (std::size_t i = 0; i < r.lon.size(); ++i) {
                if (g.has(r.lat[i])) {
                    const double u = g.u(normal_lon(r.lon[i]));
                    const double v = g.v(r.lat[i]);
                    pixel_window(g, u, u, v, v, 0.0).each(g, [&](std::int64_t x, std::int64_t y,
                                                                 std::int64_t) {
                        keys.insert(tile_key(x, y));
                    });
                }
            }
            tiles = static_cast<std::int64_t>(keys.size());
        }
        plan.levels.push_back(level);
        plan.need.sources.push_back(
            SourceNeed{s.tile_set.name, level, pixel_metres(g, near_lat, far_lat), tiles});
        plan.need.tiles += tiles;
        bytes += static_cast<double>(tiles) * static_cast<double>(g.tile * g.tile) * 4.0;
    }
    plan.need.bytes = bytes >= 9.0e18 ? std::numeric_limits<std::int64_t>::max()
                                      : static_cast<std::int64_t>(bytes);
    return plan;
}

std::shared_ptr<const Prepared> Heights::Impl::ready(Handle handle) const {
    std::lock_guard lock(mutex);
    const auto found = handles.find(handle);
    if (found == handles.end()) {
        bad_request("no prepare has the handle " + std::to_string(handle));
    }
    if (!found->second.ready) {
        bad_request("the prepare " + std::to_string(handle) + " has not finished");
    }
    if (!found->second.ready->report.ok) {
        bad_request("the prepare " + std::to_string(handle) +
                    " failed: " + found->second.ready->report.error);
    }
    return found->second.ready;
}

namespace {

/// A prepare under way. It lives on the Host's thread: it reads the tiles of each source in
/// turn, the reading order of the tile store for each (packages, cache, folder, URL), and
/// with Missing::coarser the coarser tiles that stand in for missing ones.
class Job : public std::enable_shared_from_this<Job> {
    using Outcome = Heights::Impl::Outcome;

public:
    Job(const std::shared_ptr<Heights::Impl>& impl, Handle handle, Request request, Plan plan,
        Done done)
        : owner_(impl), host_(impl->host), root_(impl->root), handle_(handle),
          request_(std::move(request)), plan_(std::move(plan)), done_(std::move(done)) {
        std::lock_guard lock(impl->mutex);
        user_agent_ = impl->user_agent;
    }

    std::atomic<bool> cancelled{false};

    void start() {
        const std::shared_ptr<Heights::Impl> impl = owner_.lock();
        if (!impl || cancelled) {
            return;
        }
        prepared_ = std::make_shared<Prepared>();
        Prepared& p = *prepared_;
        p.area = plan_.area;
        p.reference = request_.reference;
        p.sea = request_.sea;
        p.report.need = plan_.need;
        const bool want_ellipsoid = request_.reference == Reference::ellipsoid;
        bool geoid_used = false;
        for (std::size_t k = 0; k < plan_.sources.size(); ++k) {
            SourceTiles st;
            st.index = plan_.sources[k];
            st.source = impl->sources[static_cast<std::size_t>(st.index)];
            st.level = plan_.levels[k];
            st.ellipsoid = st.source.height_reference == "ellipsoid";
            st.needs_geoid = st.ellipsoid != want_ellipsoid ||
                             (st.ellipsoid && request_.sea == Sea::surface);
            st.mercator = st.source.tile_set.kind() == gt::KIND_MERCATOR;
            geoid_used = geoid_used || st.needs_geoid;
            const gt::TileSet& ts = st.source.tile_set;
            SourceReport sr;
            sr.name = ts.name;
            sr.title = ts.title;
            sr.attribution = ts.attribution;
            sr.height_reference = st.source.height_reference;
            sr.encoding = st.source.encoding;
            sr.surface = st.source.surface;
            sr.level = st.level;
            sr.pixel_m = plan_.need.sources[k].pixel_m;
            p.report.sources.push_back(std::move(sr));
            places_.push_back(places_of(ts));
            not_downloaded_.push_back(0);
            p.sources.push_back(std::move(st));
        }
        if (geoid_used) {
            p.geoid = impl->geoid(); // the plan saw it, and it never goes
            p.report.geoid = p.geoid->title();
        }
        if (plan_.need.bytes > request_.budget_bytes) {
            finish(false, "it would need " + std::to_string(plan_.need.tiles) + " tiles, " +
                              size_text(plan_.need.bytes) + ", over its budget of " +
                              size_text(request_.budget_bytes));
            return;
        }
        level_ = p.sources.front().level;
        enqueue_source();
        advance();
    }

private:
    struct Place {
        enum class Kind { store, folder, url } kind;
        std::string path; // a store file, or the cache downloads go into
    };
    struct Load {
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::size_t step = 0; // the place to look next
    };
    /// A missing tile at its source's level, while coarser ones are found to stand in.
    struct Standin {
        std::uint64_t key = 0;
        std::int64_t x = 0;
        std::int64_t y = 0;
        bool found = false;
        bool complete = true;
    };

    std::vector<Place> places_of(const gt::TileSet& ts) const {
        std::vector<Place> places;
        for (const std::string& package : ts.packages) {
            const std::filesystem::path path(std::u8string(package.begin(), package.end()));
            const bool absolute = path.is_absolute() || path.has_root_directory();
            places.push_back(
                {Place::Kind::store, root_.empty() || absolute ? package : root_ + "/" + package});
        }
        const std::string cache = ts.cache_path(root_);
        if (request_.network != Network::packages) {
            if (!cache.empty()) {
                places.push_back({Place::Kind::store, cache});
            }
            if (!root_.empty() && !ts.folder.empty()) {
                places.push_back({Place::Kind::folder, ""});
            }
        }
        if (request_.network == Network::download && !ts.url_template.empty()) {
            places.push_back({Place::Kind::url, cache});
        }
        return places;
    }

    SourceTiles& source() { return prepared_->sources[stage_]; }

    gd::StoreTile store_tile(const std::string& store, std::int64_t x, std::int64_t y) {
        const gt::TileSet& ts = source().source.tile_set;
        gd::StoreTile tile;
        tile.store = store;
        tile.name = ts.name;
        tile.entry = gt::tile_set_entry(ts);
        tile.z = level_;
        tile.x = static_cast<int>(x);
        tile.y = static_cast<int>(y);
        tile.cache_days = ts.cache_days;
        tile.cache_mb = ts.cache_mb;
        return tile;
    }

    void problem(const std::string& what) {
        if (prepared_->report.problems.size() < MAX_PROBLEMS) {
            prepared_->report.problems.push_back(what);
        } else {
            problems_more_ += 1;
        }
    }

    std::string tile_name(const Load& load) const {
        return prepared_->sources[stage_].source.tile_set.name + " " + std::to_string(level_) +
               "/" + std::to_string(load.x) + "/" + std::to_string(load.y);
    }

    void record(const Load& load, Loaded loaded) {
        source().levels[level_][tile_key(load.x, load.y)] = std::move(loaded);
    }

    /// Look for the tile at its next place, or say what it is when there is none.
    void issue(Load load) {
        const std::shared_ptr<Heights::Impl> impl = owner_.lock();
        if (!impl) {
            return;
        }
        const SourceTiles& st = source();
        const gt::TileSet& ts = st.source.tile_set;
        const std::vector<Place>& places = places_[stage_];
        while (load.step < places.size()) {
            const Place& place = places[load.step];
            if (place.kind == Place::Kind::url && !host_.can_download()) {
                not_downloaded_[stage_] += 1;
                load.step += 1;
                continue;
            }
            const int x = static_cast<int>(load.x);
            const int y = static_cast<int>(load.y);
            const std::string url =
                place.kind == Place::Kind::url ? ts.tile_url(level_, x, y) : std::string();
            std::string origin = place.path;
            if (place.kind == Place::Kind::folder) {
                origin = ts.tile_path(root_, level_, x, y);
            } else if (place.kind == Place::Kind::url && origin.empty()) {
                origin = "url " + url; // no cache to keep it in
            }
            // A tile from the same place that another prepare holds
            if (!origin.empty()) {
                if (auto tile =
                        impl->shared_tile({st.index, level_, tile_key(load.x, load.y), origin})) {
                    used_store(place, origin);
                    record(load, Loaded{State::data, std::move(tile), false});
                    return;
                }
            }
            std::function<void(gd::BytesCallback)> start;
            if (place.kind == Place::Kind::store) {
                start = [&host = host_, tile = store_tile(place.path, load.x, load.y)](
                            gd::BytesCallback done) { host.read_tile_bytes(tile, std::move(done)); };
            } else if (place.kind == Place::Kind::folder) {
                start = [&host = host_, origin](gd::BytesCallback done) {
                    host.read_file_bytes(origin, std::move(done));
                };
            } else {
                start = [&host = host_, url, agent = user_agent_,
                         tile = store_tile(place.path, load.x, load.y)](gd::BytesCallback done) {
                    host.fetch_tile_bytes(url, agent, tile, std::move(done));
                };
            }
            in_flight_ += 1;
            impl->look({st.index, level_, tile_key(load.x, load.y), static_cast<int>(place.kind),
                        origin},
                       start,
                       [self = shared_from_this(), load, place, origin](const Outcome& outcome) {
                           self->looked(load, place, origin, outcome);
                       });
            return;
        }
        // Nowhere: a source with a URL could have it (missing); one without has no data here
        record(load, Loaded{ts.url_template.empty() ? State::no_data : State::missing, {}, false});
    }

    void used_store(const Place& place, const std::string& origin) {
        if (place.kind == Place::Kind::store) {
            std::vector<std::string>& stores = prepared_->report.sources[stage_].stores;
            if (std::find(stores.begin(), stores.end(), origin) == stores.end()) {
                stores.push_back(origin);
            }
        }
    }

    /// What a look at a place gave for the tile.
    void looked(Load load, const Place& place, const std::string& origin, const Outcome& outcome) {
        in_flight_ -= 1;
        if (cancelled || finished_) {
            return;
        }
        using Kind = Outcome::Kind;
        switch (outcome.kind) {
        case Kind::tile:
            used_store(place, origin);
            if (outcome.downloaded) {
                prepared_->report.sources[stage_].downloaded = true;
            }
            record(load, Loaded{State::data, outcome.tile, false});
            break;
        case Kind::absent:
            load.step += 1;
            issue(load);
            break;
        case Kind::no_data:
            record(load, Loaded{State::no_data, {}, false});
            break;
        case Kind::failed:
            problem(tile_name(load) + ": " + outcome.error);
            if (place.kind == Place::Kind::url) {
                record(load, Loaded{State::missing, {}, false});
            } else {
                load.step += 1; // an unreadable file: the next place
                issue(load);
            }
            break;
        case Kind::bad_tile:
            problem(tile_name(load) + ": " + outcome.error);
            record(load, Loaded{State::missing, {}, false});
            break;
        }
        advance();
    }

    /// Issue what is waiting, and when nothing is, go on to what comes next.
    void advance() {
        if (advancing_) {
            return; // the loop below goes on with it
        }
        advancing_ = true;
        while (!cancelled && !finished_) {
            if (!queue_.empty() && in_flight_ < MAX_IN_FLIGHT) {
                const Load load = queue_.front();
                queue_.pop_front();
                issue(load);
            } else if (queue_.empty() && in_flight_ == 0) {
                if (!next()) {
                    break;
                }
            } else {
                break; // answers to come
            }
        }
        advancing_ = false;
    }

    /// The tiles of the current source at its level: an area's, or the points' that no
    /// earlier source has a height for. A later source's tile is not loaded where earlier
    /// ones have heights all over the part of the area it would be used for.
    void enqueue_source() {
        SourceTiles& st = source();
        const Grid g(st.source, st.level);
        TileMap& tiles = st.levels[st.level];
        if (plan_.area) {
            area_window(g, *plan_.area).each(g, [&](std::int64_t x, std::int64_t y, std::int64_t) {
                if (stage_ > 0 && covered_before(g, x, y)) {
                    tiles[tile_key(x, y)] = Loaded{State::not_needed, {}, false};
                } else {
                    queue_.push_back({x, y, 0});
                }
            });
            return;
        }
        std::unordered_set<std::uint64_t> keys;
        for (std::size_t i = 0; i < request_.lon.size(); ++i) {
            const double lon = request_.lon[i];
            const double lat = request_.lat[i];
            if (!g.has(lat)) {
                continue;
            }
            if (stage_ > 0) {
                bool unprepared = false;
                if (!std::isnan(height_at(*prepared_, lon, lat, unprepared, stage_))) {
                    continue;
                }
            }
            const double u = g.u(normal_lon(lon));
            const double v = g.v(lat);
            pixel_window(g, u, u, v, v, 0.0).each(g, [&](std::int64_t x, std::int64_t y,
                                                         std::int64_t) {
                if (keys.insert(tile_key(x, y)).second) {
                    queue_.push_back({x, y, 0});
                }
            });
        }
    }

    /// Earlier sources have heights wherever the tile (x, y) of the grid g would be used in
    /// the area: one of them has its tiles there, each with no NaN (or with coarser ones
    /// standing in that have none), or not needed itself.
    bool covered_before(const Grid& g, std::int64_t x, std::int64_t y) const {
        const Area& area = *plan_.area;
        // Where samples read the tile: its pixels and one more around them
        const double west = g.lon(static_cast<double>(x * g.tile - 1));
        const double east = g.lon(static_cast<double>((x + 1) * g.tile + 1));
        const double north = g.lat(static_cast<double>(y * g.tile - 1));
        const double south = g.lat(static_cast<double>((y + 1) * g.tile + 1));
        const double s = std::max(south, area.south);
        const double n = std::min(north, area.north);
        if (s > n) {
            return true;
        }
        std::vector<Area> parts;
        for (const double shift : {-360.0, 0.0, 360.0}) {
            const double w = std::max(west + shift, area.west);
            const double e = std::min(east + shift, area.east);
            if (w <= e) {
                parts.push_back({w, s, e, n});
            }
        }
        for (std::size_t j = 0; j < stage_; ++j) {
            const SourceTiles& earlier = prepared_->sources[j];
            const Grid ge(earlier.source, earlier.level);
            if (!ge.has(s) || !ge.has(n)) {
                continue;
            }
            const auto at_level = earlier.levels.find(earlier.level);
            if (at_level == earlier.levels.end()) {
                continue;
            }
            bool all = true;
            for (const Area& part : parts) {
                area_window(ge, part).each(ge, [&](std::int64_t ex, std::int64_t ey,
                                                   std::int64_t) {
                    if (!all) {
                        return;
                    }
                    const auto found = at_level->second.find(tile_key(ex, ey));
                    if (found == at_level->second.end()) {
                        all = false;
                        return;
                    }
                    const Loaded& l = found->second;
                    all = (l.state == State::data && l.tile->complete) ||
                          (l.state == State::missing && l.covered) ||
                          l.state == State::not_needed;
                });
                if (!all) {
                    break;
                }
            }
            if (all) {
                return true;
            }
        }
        return false;
    }

    /// The tiles at `level` that points in the missing tile's footprint read, and two
    /// pixels more around it.
    Window standin_window(const Standin& s, int level) const {
        const SourceTiles& st = prepared_->sources[stage_];
        const Grid g(st.source, level);
        const double scale = std::ldexp(1.0, st.level - level);
        const double t = static_cast<double>(g.tile);
        return pixel_window(g, static_cast<double>(s.x) * t / scale,
                            static_cast<double>(s.x + 1) * t / scale,
                            static_cast<double>(s.y) * t / scale,
                            static_cast<double>(s.y + 1) * t / scale, 2.0);
    }

    /// Queue the tiles at level_ that the stand-ins not yet found need.
    void enqueue_standins() {
        const SourceTiles& st = source();
        const Grid g(st.source, level_);
        const auto at_level = st.levels.find(level_);
        std::unordered_set<std::uint64_t> keys;
        for (const Standin& s : standins_) {
            if (s.found) {
                continue;
            }
            standin_window(s, level_).each(g, [&](std::int64_t x, std::int64_t y, std::int64_t) {
                const std::uint64_t key = tile_key(x, y);
                const bool loaded = at_level != st.levels.end() && at_level->second.contains(key);
                if (!loaded && keys.insert(key).second) {
                    queue_.push_back({x, y, 0});
                }
            });
        }
    }

    /// Which stand-ins level_ gives: those whose tiles there are none of them missing.
    void check_standins() {
        const SourceTiles& st = source();
        const Grid g(st.source, level_);
        const auto at_level = st.levels.find(level_);
        for (Standin& s : standins_) {
            if (s.found) {
                continue;
            }
            bool found = true;
            bool complete = true;
            standin_window(s, level_).each(g, [&](std::int64_t x, std::int64_t y, std::int64_t) {
                const Loaded* l = nullptr;
                if (at_level != st.levels.end()) {
                    const auto it = at_level->second.find(tile_key(x, y));
                    l = it == at_level->second.end() ? nullptr : &it->second;
                }
                if (l == nullptr || l->state == State::missing) {
                    found = false;
                } else if (l->state == State::no_data ||
                           (l->state == State::data && !l->tile->complete)) {
                    complete = false;
                }
            });
            // A level that is used where it has its tiles must have no NaN there either
            s.complete = s.complete && complete;
            s.found = found;
        }
    }

    /// The loads queued have all been answered: go on. False when the prepare has finished.
    bool next() {
        while (true) {
            SourceTiles& st = source();
            const int lowest = st.source.tile_set.min_zoom;
            if (!substituting_) {
                std::vector<Standin> missing;
                for (const auto& [key, loaded] : st.levels[st.level]) {
                    if (loaded.state == State::missing) {
                        missing.push_back({key, static_cast<std::int64_t>(key >> 32),
                                           static_cast<std::int64_t>(key & 0xffffffffu)});
                    }
                }
                if (!missing.empty()) {
                    if (request_.missing == Missing::fail) {
                        finish(false, missing_error(missing.size()));
                        return false;
                    }
                    if (st.level > lowest) {
                        substituting_ = true;
                        standins_ = std::move(missing);
                        level_ = st.level - 1;
                        enqueue_standins();
                        if (!queue_.empty()) {
                            return true;
                        }
                        continue; // all there already: look at them
                    }
                }
            } else {
                check_standins();
                const bool more = std::any_of(standins_.begin(), standins_.end(),
                                              [](const Standin& s) { return !s.found; });
                if (more && level_ > lowest) {
                    level_ -= 1;
                    enqueue_standins();
                    if (!queue_.empty()) {
                        return true;
                    }
                    continue;
                }
                TileMap& tiles = st.levels[st.level];
                for (const Standin& s : standins_) {
                    tiles[s.key].covered = s.found && s.complete;
                }
                standins_.clear();
                substituting_ = false;
            }
            // This source is done: the next one
            stage_ += 1;
            if (stage_ == prepared_->sources.size()) {
                finish(true, "");
                return false;
            }
            level_ = source().level;
            enqueue_source();
            if (!queue_.empty()) {
                return true;
            }
        }
    }

    std::string missing_error(std::size_t count) const {
        const SourceTiles& st = prepared_->sources[stage_];
        std::string why;
        if (request_.network == Network::packages) {
            why = "not in its packages, and the request reads packages only";
        } else if (request_.network == Network::offline) {
            why = "not in its packages or cache, and the request is offline";
        } else if (st.source.tile_set.url_template.empty()) {
            why = "not to be had";
        } else if (!host_.can_download()) {
            why = "not on the disk, and this Host does not download";
        } else {
            why = "not downloaded (see the problems)";
        }
        return std::to_string(count) + (count == 1 ? " tile" : " tiles") + " of " +
               st.source.tile_set.name + " at level " + std::to_string(st.level) +
               (count == 1 ? " is" : " are") + " missing: " + why +
               " (with missing coarser, coarser tiles stand in)";
    }

    void finish(bool ok, const std::string& error) {
        if (finished_) {
            return;
        }
        finished_ = true;
        queue_.clear();
        Prepared& p = *prepared_;
        Report& r = p.report;
        r.finished = true;
        r.ok = ok;
        r.error = error;
        for (std::size_t k = 0; k < p.sources.size(); ++k) {
            SourceTiles& st = p.sources[k];
            SourceReport& sr = r.sources[k];
            for (const auto& [level, tiles] : st.levels) {
                bool used = false;
                for (const auto& [key, loaded] : tiles) {
                    used = used || loaded.state == State::data;
                    if (level == st.level) {
                        sr.tiles_used += loaded.state == State::data ? 1 : 0;
                        sr.tiles_no_data += loaded.state == State::no_data ? 1 : 0;
                        sr.tiles_missing += loaded.state == State::missing ? 1 : 0;
                        sr.tiles_not_needed += loaded.state == State::not_needed ? 1 : 0;
                    }
                }
                if (used) {
                    sr.levels_used.push_back(level);
                }
            }
            if (not_downloaded_[k] > 0) {
                problem(sr.name + ": " + std::to_string(not_downloaded_[k]) +
                        " tiles not on the disk were not downloaded: this Host does not "
                        "download");
            }
            if (!ok) {
                st.levels.clear(); // let go of the tiles
            }
        }
        if (problems_more_ > 0) {
            r.problems.push_back("and " + std::to_string(problems_more_) + " more problems");
        }
        const std::shared_ptr<Heights::Impl> impl = owner_.lock();
        if (!impl) {
            return;
        }
        {
            std::lock_guard lock(impl->mutex);
            const auto found = impl->handles.find(handle_);
            if (found == impl->handles.end()) {
                return; // released meanwhile
            }
            found->second.ready = prepared_;
            found->second.job.reset();
        }
        impl->finished.notify_all();
        if (!ok) {
            impl->sweep();
        }
        if (done_) {
            done_(handle_, r);
        }
    }

    std::weak_ptr<Heights::Impl> owner_;
    gd::Host& host_;
    std::string root_;
    Handle handle_;
    Request request_;
    Plan plan_;
    Done done_;
    std::string user_agent_;
    std::shared_ptr<Prepared> prepared_;
    std::vector<std::vector<Place>> places_; // per source
    std::vector<int> not_downloaded_;        // per source: tiles a URL had, not asked for
    std::size_t stage_ = 0;                  // the source being loaded
    int level_ = 0;                          // the level being loaded
    bool substituting_ = false;
    std::vector<Standin> standins_;
    std::deque<Load> queue_;
    int in_flight_ = 0;
    bool advancing_ = false;
    bool finished_ = false;
    std::size_t problems_more_ = 0;
};

} // namespace

Heights::Heights(globe_device::Host& host, std::vector<HeightSource> sources,
                 std::string store_root, std::shared_ptr<const globe_geoid::Geoid> geoid)
    : impl_(std::make_shared<Impl>(host, std::move(sources), std::move(store_root),
                                   std::move(geoid))) {
    std::set<std::string> names;
    for (const HeightSource& s : impl_->sources) {
        if (!names.insert(s.tile_set.name).second) {
            bad_request("two height sources are named '" + s.tile_set.name + "'");
        }
    }
}

Heights::~Heights() {
    std::lock_guard lock(impl_->mutex);
    for (auto& [handle, entry] : impl_->handles) {
        if (entry.job) {
            entry.job->cancelled = true;
        }
    }
}

const std::vector<HeightSource>& Heights::sources() const {
    return impl_->sources;
}

void Heights::set_user_agent(const std::string& user_agent) {
    std::lock_guard lock(impl_->mutex);
    impl_->user_agent = user_agent;
}

Need Heights::need(const Request& request) const {
    return impl_->plan(request).need;
}

Handle Heights::prepare(const Request& request, Done done) {
    Plan plan = impl_->plan(request);
    Need need = plan.need;
    Handle handle = 0;
    std::shared_ptr<Job> job;
    {
        std::lock_guard lock(impl_->mutex);
        handle = impl_->next_handle++;
    }
    job = std::make_shared<Job>(impl_, handle, request, std::move(plan), std::move(done));
    {
        std::lock_guard lock(impl_->mutex);
        impl_->handles[handle] = Impl::Entry{nullptr, job, std::move(need)};
    }
    impl_->host.post([job] { job->start(); });
    return handle;
}

Handle Heights::prepare_and_wait(const Request& request) {
    const Handle handle = prepare(request);
    const auto finished = [&] {
        const auto found = impl_->handles.find(handle);
        return found == impl_->handles.end() || found->second.ready != nullptr;
    };
    while (true) {
        {
            std::lock_guard lock(impl_->mutex);
            if (finished()) {
                return handle;
            }
        }
        if (!impl_->host.pump()) {
            // A Host with a thread of its own: wait for it (and look again now and then)
            std::unique_lock lock(impl_->mutex);
            impl_->finished.wait_for(lock, std::chrono::milliseconds(20), finished);
        }
    }
}

void Heights::release(Handle handle) {
    Impl::Entry entry;
    {
        std::lock_guard lock(impl_->mutex);
        const auto found = impl_->handles.find(handle);
        if (found == impl_->handles.end()) {
            return;
        }
        entry = std::move(found->second);
        impl_->handles.erase(found);
    }
    if (entry.job) {
        entry.job->cancelled = true;
    }
    entry = {}; // the tiles go, unless another prepare holds them
    impl_->sweep();
}

Report Heights::report(Handle handle) const {
    std::lock_guard lock(impl_->mutex);
    const auto found = impl_->handles.find(handle);
    if (found == impl_->handles.end()) {
        bad_request("no prepare has the handle " + std::to_string(handle));
    }
    if (found->second.ready) {
        return found->second.ready->report;
    }
    Report r;
    r.need = found->second.need;
    return r;
}

namespace {

void check_point(const Prepared& p, double lon, double lat) {
    if (!std::isfinite(lon) || !std::isfinite(lat)) {
        bad_request("a point is not a number");
    }
    if (lat < -90.0 || lat > 90.0 || (p.area && !in_area(*p.area, normal_lon(lon), lat))) {
        throw std::out_of_range("heights: the point (" + number(lon) + ", " + number(lat) +
                                ") is outside what was prepared");
    }
}

double prepared_height(const Prepared& p, double lon, double lat) {
    check_point(p, lon, lat);
    bool unprepared = false;
    const double h = height_at(p, lon, lat, unprepared);
    if (unprepared) {
        throw std::out_of_range("heights: the point (" + number(lon) + ", " + number(lat) +
                                ") is outside what was prepared");
    }
    return h;
}

} // namespace

void Heights::sample(Handle handle, std::span<const double> lon, std::span<const double> lat,
                     std::span<double> out) const {
    if (lon.size() != lat.size() || lon.size() != out.size()) {
        bad_request("lon, lat and out differ in length");
    }
    const std::shared_ptr<const Prepared> p = impl_->ready(handle);
    for (std::size_t i = 0; i < lon.size(); ++i) {
        out[i] = prepared_height(*p, lon[i], lat[i]);
    }
}

std::vector<float> Heights::grid(Handle handle, std::array<double, 4> area, int columns,
                                 int rows) const {
    if (columns < 1 || rows < 1) {
        bad_request("a grid needs a column and a row at least");
    }
    const Area a = unwrap(area, "the grid's area");
    const std::shared_ptr<const Prepared> p = impl_->ready(handle);
    std::vector<float> out(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows));
    for (int row = 0; row < rows; ++row) {
        const double lat = rows == 1 ? (a.south + a.north) / 2.0
                           : row == rows - 1
                               ? a.south
                               : a.north - (a.north - a.south) * row / (rows - 1);
        for (int column = 0; column < columns; ++column) {
            const double lon = columns == 1 ? (a.west + a.east) / 2.0
                               : column == columns - 1
                                   ? a.east
                                   : a.west + (a.east - a.west) * column / (columns - 1);
            out[static_cast<std::size_t>(row) * columns + column] =
                static_cast<float>(prepared_height(*p, lon > 180.0 ? lon - 360.0 : lon, lat));
        }
    }
    return out;
}

std::array<double, 2> Heights::lowest_highest(Handle handle, std::array<double, 4> area) const {
    const Area a = unwrap(area, "the area");
    const std::shared_ptr<const Prepared> p = impl_->ready(handle);
    const auto outside = [&] {
        throw std::out_of_range("heights: the area (" + number(area[0]) + ", " +
                                number(area[1]) + ", " + number(area[2]) + ", " +
                                number(area[3]) + ") is not all in what was prepared");
    };
    if (p->area && (!in_area(*p->area, a.west, a.south) || !in_area(*p->area, a.east, a.north) ||
                    a.east - a.west > p->area->east - p->area->west + EDGE)) {
        outside();
    }
    double lowest = NAN_D;
    double highest = NAN_D;
    std::optional<std::array<double, 2>> geoid; // its range over the area, once
    for (const SourceTiles& st : p->sources) {
        double low = std::numeric_limits<double>::infinity();
        double high = -std::numeric_limits<double>::infinity();
        for (const auto& [level, tiles] : st.levels) {
            const Grid g(st.source, level, st.mercator);
            const Window w = area_window(g, a);
            w.each(g, [&](std::int64_t x, std::int64_t y, std::int64_t unwrapped_x) {
                const auto found = tiles.find(tile_key(x, y));
                if (found == tiles.end()) {
                    if (level == st.level) {
                        outside();
                    }
                    return;
                }
                const Loaded& l = found->second;
                if (l.state != State::data || std::isnan(l.tile->lowest)) {
                    return;
                }
                // The window's pixels in this tile
                const std::int64_t c0 = std::max(w.px0 - unwrapped_x * g.tile, std::int64_t{0});
                const std::int64_t c1 = std::min(w.px1 - unwrapped_x * g.tile, g.tile - 1);
                const std::int64_t r0 = std::max(w.py0 - y * g.tile, std::int64_t{0});
                const std::int64_t r1 = std::min(w.py1 - y * g.tile, g.tile - 1);
                if (c0 == 0 && r0 == 0 && c1 == g.tile - 1 && r1 == g.tile - 1) {
                    low = std::min(low, static_cast<double>(l.tile->lowest));
                    high = std::max(high, static_cast<double>(l.tile->highest));
                    return;
                }
                for (std::int64_t r = r0; r <= r1; ++r) {
                    for (std::int64_t c = c0; c <= c1; ++c) {
                        const float h = l.tile->at(static_cast<int>(c), static_cast<int>(r));
                        if (!std::isnan(h)) {
                            low = std::min(low, static_cast<double>(h));
                            high = std::max(high, static_cast<double>(h));
                        }
                    }
                }
            });
        }
        if (low > high) {
            continue; // nothing of this source there
        }
        if (!st.needs_geoid) {
            if (p->sea == Sea::surface && !st.ellipsoid) {
                low = std::max(low, 0.0);
                high = std::max(high, 0.0);
            }
        } else {
            if (!geoid) {
                geoid = p->geoid->range(area[0], area[1], area[2], area[3]);
            }
            const auto [geoid_low, geoid_high] = *geoid;
            if (st.ellipsoid) { // above the sea: h - N
                low -= geoid_high;
                high -= geoid_low;
            }
            if (p->sea == Sea::surface) {
                low = std::max(low, 0.0);
                high = std::max(high, 0.0);
            }
            if (p->reference == Reference::ellipsoid) {
                low += geoid_low;
                high += geoid_high;
            }
        }
        lowest = std::isnan(lowest) ? low : std::min(lowest, low);
        highest = std::isnan(highest) ? high : std::max(highest, high);
    }
    return {lowest, highest};
}

void Heights::set_geoid(std::shared_ptr<const globe_geoid::Geoid> geoid) {
    if (!geoid) {
        bad_request("no geoid given");
    }
    const std::lock_guard lock(impl_->geoid_mutex);
    if (impl_->geoid_grid) {
        bad_request("this layer has a geoid already");
    }
    impl_->geoid_grid = std::move(geoid);
}

bool Heights::has_geoid() const {
    return impl_->geoid() != nullptr;
}

void Heights::geoid_height(std::span<const double> lon, std::span<const double> lat,
                           std::span<double> out) const {
    const std::shared_ptr<const globe_geoid::Geoid> geoid = impl_->geoid();
    if (!geoid) {
        bad_request("this layer was given no geoid");
    }
    geoid->heights(lon, lat, out);
}

std::array<double, 2> Heights::geoid_range(std::array<double, 4> area) const {
    const std::shared_ptr<const globe_geoid::Geoid> geoid = impl_->geoid();
    if (!geoid) {
        bad_request("this layer was given no geoid");
    }
    return geoid->range(area[0], area[1], area[2], area[3]);
}

} // namespace mapglobe::globe_heights
