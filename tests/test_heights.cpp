// GlobeHeights: the
// height sources (heights.json and the entries of packages), the decoding of Terrarium and
// gridded coverage tiles, the test packages (one made as GDAL makes them, GeoPackage's
// elevation extension, and one made by MapGlobe's store), and asking for heights with the
// file-only Host, with no scene. Last, the view's height store on the layer
// (globe_terrain), and the scene telling it what it draws.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_file_host.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_picking.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_terrain.hpp>
#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include "test_files.hpp"

#include <doctest/doctest.h>
#include <lodepng.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace gh = mapglobe::globe_heights;
namespace gt = mapglobe::globe_tiles;
namespace st = mapglobe::tile_store;
using test_files::Bytes;
using test_files::Db;
using test_files::TempDir;

constexpr std::int64_t NOW = 1780000000;
const std::string M = "20037508.342789244"; // half of Web Mercator's width

// A Web Mercator source of 4-pixel tiles, zoom 0 and 1, with the fields given after.
std::string mercator_entry(const std::string& more) {
    return R"({"title": "Made-up heights", "projection": "EPSG:3857", "top_left": [-)" + M + ", " +
           M + R"(], "resolution_z0": 10018754.171394622, "matrix_size_z0": [1, 1],
           "tile_size": 4, "min_zoom": 0, "max_zoom": 1, "format": "png")" +
           (more.empty() ? "" : ", " + more) + "}";
}

Bytes encode(const std::vector<unsigned char>& raw, unsigned size, LodePNGColorType type,
             unsigned bitdepth) {
    lodepng::State state;
    state.info_raw.colortype = type;
    state.info_raw.bitdepth = bitdepth;
    state.info_png.color.colortype = type;
    state.info_png.color.bitdepth = bitdepth;
    state.encoder.auto_convert = 0;
    std::vector<unsigned char> png;
    REQUIRE(lodepng::encode(png, raw, size, size, state) == 0);
    return {png.begin(), png.end()};
}

// A Terrarium tile of the heights (row by row), encoded as Tilezen's formats.md says:
// v += 32768, r = floor(v / 256), g = floor(v % 256), b = floor((v - floor(v)) x 256).
Bytes terrarium_png(unsigned size, const std::vector<double>& heights, bool alpha = false) {
    std::vector<unsigned char> raw;
    for (const double h : heights) {
        const double v = h + 32768.0;
        raw.push_back(static_cast<unsigned char>(std::floor(v / 256.0)));
        raw.push_back(static_cast<unsigned char>(std::fmod(std::floor(v), 256.0)));
        raw.push_back(static_cast<unsigned char>(std::floor((v - std::floor(v)) * 256.0)));
        if (alpha) {
            raw.push_back(255);
        }
    }
    return encode(raw, size, alpha ? LCT_RGBA : LCT_RGB, 8);
}

// A greyscale tile of the values (row by row), 16 or 8 bits.
Bytes grey_png(unsigned size, const std::vector<unsigned>& values, unsigned bitdepth = 16) {
    std::vector<unsigned char> raw;
    for (const unsigned v : values) {
        if (bitdepth == 16) {
            raw.push_back(static_cast<unsigned char>(v >> 8));
        }
        raw.push_back(static_cast<unsigned char>(v & 0xFF));
    }
    return encode(raw, size, LCT_GREY, bitdepth);
}

template <typename F>
std::string error_of(F&& f) {
    try {
        f();
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "(no error)";
}

// The tile's values: first, first + 1, ... with 65535 (no data) last.
Bytes grid_values(unsigned first) {
    std::vector<unsigned> values;
    for (unsigned i = 0; i < 15; ++i) {
        values.push_back(first + i);
    }
    values.push_back(65535);
    return grey_png(4, values);
}

/// A GeoPackage of heights as GDAL makes one (GeoPackage's elevation extension, 16-bit PNG
/// tiles): Web Mercator, 4-pixel tiles at zoom 0 and 1, in the table "dem". Its values give
/// (value x tile scale + tile offset) x 0.5 - 100 metres; 65535 is no data.
void make_coverage_gpkg(Db& db, const std::string& datatype = "integer") {
    db.exec("PRAGMA application_id = 1196444487; PRAGMA user_version = 10200;"
            "CREATE TABLE gpkg_spatial_ref_sys (srs_name TEXT NOT NULL, srs_id INTEGER NOT NULL "
            "PRIMARY KEY, organization TEXT NOT NULL, organization_coordsys_id INTEGER NOT NULL, "
            "definition TEXT NOT NULL, description TEXT);"
            "CREATE TABLE gpkg_contents (table_name TEXT NOT NULL PRIMARY KEY, data_type TEXT NOT "
            "NULL, identifier TEXT UNIQUE, description TEXT DEFAULT '', last_change DATETIME, "
            "min_x DOUBLE, min_y DOUBLE, max_x DOUBLE, max_y DOUBLE, srs_id INTEGER);"
            "CREATE TABLE gpkg_tile_matrix_set (table_name TEXT NOT NULL PRIMARY KEY, srs_id "
            "INTEGER NOT NULL, min_x DOUBLE NOT NULL, min_y DOUBLE NOT NULL, max_x DOUBLE NOT "
            "NULL, max_y DOUBLE NOT NULL);"
            "CREATE TABLE gpkg_tile_matrix (table_name TEXT NOT NULL, zoom_level INTEGER NOT NULL, "
            "matrix_width INTEGER NOT NULL, matrix_height INTEGER NOT NULL, tile_width INTEGER NOT "
            "NULL, tile_height INTEGER NOT NULL, pixel_x_size DOUBLE NOT NULL, pixel_y_size DOUBLE "
            "NOT NULL, PRIMARY KEY (table_name, zoom_level));"
            "CREATE TABLE gpkg_2d_gridded_coverage_ancillary (id INTEGER PRIMARY KEY "
            "AUTOINCREMENT NOT NULL, tile_matrix_set_name TEXT NOT NULL UNIQUE, datatype TEXT NOT "
            "NULL DEFAULT 'integer', scale REAL NOT NULL DEFAULT 1.0, offset REAL NOT NULL "
            "DEFAULT 0.0, precision REAL DEFAULT 1.0, data_null REAL, grid_cell_encoding TEXT "
            "DEFAULT 'grid-value-is-center', uom TEXT, field_name TEXT DEFAULT 'Height', "
            "quantity_definition TEXT DEFAULT 'Height');"
            "CREATE TABLE gpkg_2d_gridded_tile_ancillary (id INTEGER PRIMARY KEY AUTOINCREMENT "
            "NOT NULL, tpudt_name TEXT NOT NULL, tpudt_id INTEGER NOT NULL, scale REAL NOT NULL "
            "DEFAULT 1.0, offset REAL NOT NULL DEFAULT 0.0, min REAL DEFAULT NULL, max REAL "
            "DEFAULT NULL, mean REAL DEFAULT NULL, std_dev REAL DEFAULT NULL, UNIQUE (tpudt_name, "
            "tpudt_id));"
            "CREATE TABLE gpkg_extensions (table_name TEXT, column_name TEXT, extension_name TEXT "
            "NOT NULL, definition TEXT NOT NULL, scope TEXT NOT NULL);"
            "INSERT INTO gpkg_spatial_ref_sys VALUES ('WGS 84 / Pseudo-Mercator', 3857, 'EPSG', "
            "3857, 'PROJCS[...]', NULL);");
    db.exec("INSERT INTO gpkg_contents VALUES ('dem', '2d-gridded-coverage', 'Made-up heights', "
            "'', '2026-01-01T00:00:00.000Z', -" + M + ", -" + M + ", " + M + ", " + M + ", 3857);"
            "INSERT INTO gpkg_tile_matrix_set VALUES ('dem', 3857, -" + M + ", -" + M + ", " + M +
            ", " + M + ");"
            "INSERT INTO gpkg_tile_matrix VALUES ('dem', 0, 1, 1, 4, 4, 10018754.171394622, "
            "10018754.171394622);"
            "INSERT INTO gpkg_tile_matrix VALUES ('dem', 1, 2, 2, 4, 4, 5009377.085697311, "
            "5009377.085697311);"
            "CREATE TABLE dem (id INTEGER PRIMARY KEY AUTOINCREMENT, zoom_level INTEGER NOT NULL, "
            "tile_column INTEGER NOT NULL, tile_row INTEGER NOT NULL, tile_data BLOB NOT NULL, "
            "UNIQUE (zoom_level, tile_column, tile_row));"
            "INSERT INTO gpkg_2d_gridded_coverage_ancillary (tile_matrix_set_name, datatype, "
            "scale, offset, data_null, grid_cell_encoding, uom) VALUES ('dem', '" + datatype +
            "', 0.5, -100, 65535, 'grid-value-is-area', 'm');"
            "INSERT INTO gpkg_extensions VALUES ('gpkg_2d_gridded_coverage_ancillary', NULL, "
            "'gpkg_2d_gridded_coverage', 'http://docs.opengeospatial.org/is/17-066r1/"
            "17-066r1.html', 'read-write');"
            "INSERT INTO gpkg_extensions VALUES ('gpkg_2d_gridded_tile_ancillary', NULL, "
            "'gpkg_2d_gridded_coverage', 'http://docs.opengeospatial.org/is/17-066r1/"
            "17-066r1.html', 'read-write');"
            "INSERT INTO gpkg_extensions VALUES ('dem', 'tile_data', 'gpkg_2d_gridded_coverage', "
            "'http://docs.opengeospatial.org/is/17-066r1/17-066r1.html', 'read-write');");
    // Zoom 0 (id 1) has no tile ancillary row: scale 1, offset 0. Zoom 1's tile 1/0 (id 2)
    // has scale 2 and offset 10, as GDAL writes for a tile whose values it squeezed.
    db.insert_tile("dem", 0, 0, 0, grid_values(300));
    db.insert_tile("dem", 1, 1, 0, grid_values(100));
    db.exec("INSERT INTO gpkg_2d_gridded_tile_ancillary (tpudt_name, tpudt_id, scale, offset) "
            "VALUES ('dem', 2, 2.0, 10.0)");
}

} // namespace

TEST_CASE("heights: the bundled heights.json is AWS's Terrarium tiles") {
    std::ifstream file(MAPGLOBE_REPOSITORY_DIR "/data/heights.json", std::ios::binary);
    REQUIRE(file.good());
    std::ostringstream text;
    text << file.rdbuf();
    const std::vector<gh::HeightSource> sources = gh::parse_height_sources(text.str());
    REQUIRE(sources.size() == 1);
    const gh::HeightSource& aws = sources[0];
    CHECK(aws.tile_set.name == "aws_terrarium");
    CHECK(aws.tile_set.kind() == gt::KIND_MERCATOR);
    CHECK(aws.tile_set.tile_size == 256);
    CHECK(aws.tile_set.max_zoom == 15);
    CHECK(aws.tile_set.tile_url(15, 17360, 9529) ==
          "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/15/17360/9529.png");
    CHECK(aws.tile_set.offline_allowed);
    CHECK(aws.encoding == gh::Encoding::terrarium);
    CHECK(aws.height_reference == "msl");
    CHECK(aws.surface == gh::Surface::terrain);
    CHECK(!aws.no_data);
    CHECK(aws.tile_set.attribution.find("Norway terrain data © Kartverket") != std::string::npos);
}

TEST_CASE("heights: what an entry must say") {
    const auto source = [](const std::string& more) {
        return gh::parse_height_source("test", mercator_entry(more));
    };
    const gh::HeightSource s = source(R"("encoding": "gpkg_coverage", "height_reference":
        "nn2000", "surface": "surface", "no_data": -9999, "coverage": {"scale": 0.1, "offset":
        -500, "data_null": 0, "grid_cell_encoding": "grid-value-is-corner"})");
    CHECK(s.encoding == gh::Encoding::gpkg_coverage);
    CHECK(s.height_reference == "nn2000");
    CHECK(s.surface == gh::Surface::surface);
    CHECK(s.no_data == -9999.0);
    CHECK(s.coverage.scale == 0.1);
    CHECK(s.coverage.offset == -500.0);
    CHECK(s.coverage.data_null == 0.0);
    CHECK(s.coverage.cell == gh::CellEncoding::corner);
    // The defaults
    const gh::HeightSource d = source(R"("encoding": "gpkg_coverage")");
    CHECK(d.height_reference == "msl");
    CHECK(d.surface == gh::Surface::terrain);
    CHECK(d.coverage.scale == 1.0);
    CHECK(d.coverage.offset == 0.0);
    CHECK(!d.coverage.data_null);
    CHECK(d.coverage.cell == gh::CellEncoding::center);
    // EPSG:4326, 2 x 1 tiles at zoom 0
    CHECK(gh::parse_height_source("geo", R"({"projection": "EPSG:4326", "top_left": [-180, 90],
        "resolution_z0": 0.703125, "matrix_size_z0": [2, 1], "tile_size": 256,
        "encoding": "terrarium"})").tile_set.kind() == gt::KIND_GEOGRAPHIC);

    CHECK(error_of([&] { source(""); }) ==
          "height source test: no encoding (terrarium or gpkg_coverage)");
    CHECK(error_of([&] { source(R"("encoding": "mapbox")"); }) ==
          "height source test: encoding 'mapbox' is not terrarium or gpkg_coverage");
    CHECK(error_of([&] { source(R"("encoding": "terrarium", "surface": "dsm")"); }) ==
          "height source test: surface 'dsm' is not terrain or surface");
    CHECK(error_of([&] { source(R"("encoding": "terrarium", "height_reference": 5)"); }) ==
          "height source test: height_reference is not a text");
    CHECK(error_of([&] { source(R"("encoding": "terrarium", "no_data": "none")"); }) ==
          "height source test: no_data is not a number");
    CHECK(error_of([&] { source(R"("encoding": "gpkg_coverage", "coverage": {"datatype": "float"})"); }) ==
          "height source test: a coverage of datatype 'float' (TIFF tiles) is not read; make it "
          "with 16-bit PNG tiles (GDAL's TILE_FORMAT=PNG)");
    CHECK(error_of([&] {
              source(R"("encoding": "gpkg_coverage", "coverage": {"grid_cell_encoding": "x"})");
          }) == "height source test: grid_cell_encoding 'x' is not grid-value-is-center, "
                "grid-value-is-area or grid-value-is-corner");
    CHECK(error_of([&] { source(R"("encoding": "gpkg_coverage", "coverage": {"scale": 0})"); }) ==
          "height source test: the coverage's scale and offset must be finite, and the scale "
          "not 0");
    CHECK(error_of([&] {
              gh::parse_height_source("utm", R"({"projection": "EPSG:25833", "top_left": [0, 0],
                  "resolution_z0": 100, "encoding": "terrarium"})");
          }) == "height source utm: its grid is not Web Mercator or EPSG:4326 (EPSG:25833); make "
                "it into a package with GDAL first");
    CHECK(error_of([] { gh::parse_height_sources("[1]"); }) == "heights.json: not an object of entries");
    CHECK(error_of([] { gh::parse_height_sources(R"({"a": 1})"); }) ==
          "height source a: the entry is not an object");
}

TEST_CASE("heights: Terrarium tiles") {
    // Tilezen's example (2523.266 m is rgb(137, 219, 68), 2523.265625 m), the ends of its
    // range, sea level, and steps of 1/256 m.
    const std::vector<double> heights = {2523.265625, -11000.0, 8902.0, 0.0,
                                         -0.00390625, 0.5,      1.25,   -32768.0,
                                         100.0,       101.0,    102.0,  103.0,
                                         -432.75,     8848.86328125, 7.0, 8.0};
    const Bytes png = terrarium_png(4, heights);
    const gh::HeightTile tile = gh::decode_terrarium(png, 4);
    REQUIRE(tile.width == 4);
    REQUIRE(tile.height == 4);
    for (std::size_t i = 0; i < heights.size(); ++i) {
        CHECK(tile.heights[i] == static_cast<float>(heights[i]));
    }
    CHECK(tile.at(1, 0) == -11000.0f);
    CHECK(tile.at(1, 3) == 8848.86328125f);
    CHECK(tile.lowest == -32768.0f);
    CHECK(tile.highest == 8902.0f);
    // An RGBA tile is read the same (its alpha unused); no_data gives NaN.
    const gh::HeightTile with_alpha = gh::decode_terrarium(terrarium_png(4, heights, true), 4, -32768.0);
    CHECK(std::isnan(with_alpha.at(3, 1)));
    CHECK(with_alpha.at(0, 0) == 2523.265625f);
    CHECK(with_alpha.lowest == -11000.0f);
    // Wrong tiles
    CHECK(error_of([&] { gh::decode_terrarium(png, 256); }) ==
          "height tile: 4 x 4 pixels in a tile set of 256-pixel tiles");
    CHECK(error_of([] { gh::decode_terrarium(Bytes{1, 2, 3}, 4); }).rfind("height tile: not a PNG file (", 0) == 0);
}

TEST_CASE("heights: gridded coverage tiles") {
    gh::Coverage coverage;
    coverage.scale = 0.5;
    coverage.offset = -100.0;
    coverage.data_null = 65535.0;
    std::vector<unsigned> values;
    for (unsigned i = 0; i < 16; ++i) {
        values.push_back(1000 * i);
    }
    values[5] = 65535;
    // (value x 2 + 10) x 0.5 - 100: the tile's scale and offset first, then the coverage's
    const gh::HeightTile tile = gh::decode_coverage(grey_png(4, values), 4, coverage, 2.0, 10.0);
    CHECK(tile.at(0, 0) == -95.0f);
    CHECK(tile.at(3, 0) == 2905.0f);
    CHECK(std::isnan(tile.at(1, 1))); // 65535, before any scaling
    CHECK(tile.at(3, 3) == 14905.0f);
    CHECK(tile.lowest == -95.0f);
    CHECK(tile.highest == 14905.0f);
    // 8 bits: the values as they are, not widened
    const gh::HeightTile narrow = gh::decode_coverage(grey_png(4, std::vector<unsigned>(16, 200), 8), 4, coverage);
    CHECK(narrow.at(2, 2) == 0.0f); // 200 x 0.5 - 100
    // No data everywhere: no lowest or highest
    const gh::HeightTile empty = gh::decode_coverage(grey_png(4, std::vector<unsigned>(16, 65535)), 4, coverage);
    CHECK(std::isnan(empty.lowest));
    CHECK(std::isnan(empty.highest));
    CHECK(error_of([] { gh::decode_coverage(terrarium_png(4, std::vector<double>(16, 0.0)), 4, {}); }) ==
          "height tile: a coverage's tile must be 16-bit or 8-bit greyscale, without alpha "
          "(colour type 2 with 8 bits)");
    // The source's decoder
    gh::HeightSource source = gh::parse_height_source("t", mercator_entry(R"("encoding": "terrarium")"));
    CHECK(gh::decode_height_tile(source, terrarium_png(4, std::vector<double>(16, 42.5))).at(3, 3) == 42.5f);
    source.encoding = gh::Encoding::gpkg_coverage;
    source.coverage = coverage;
    CHECK(gh::decode_height_tile(source, grey_png(4, values), 2.0, 10.0).at(3, 0) == 2905.0f);
}

TEST_CASE("heights: a GeoPackage of heights made with GDAL (the elevation extension)") {
    TempDir dir("heights_gdal");
    const std::string path = dir.file("dem.gpkg");
    {
        Db db(path, true);
        make_coverage_gpkg(db);
    }
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(store.table() == "dem");
    CHECK(store.kind() == st::Kind::package);
    CHECK(store.coverage());
    // The entry it makes says what the height layer needs
    const gh::HeightSource source = gh::parse_height_source(store.table(), store.entry());
    CHECK(source.tile_set.title == "Made-up heights");
    CHECK(source.tile_set.kind() == gt::KIND_MERCATOR);
    CHECK(source.tile_set.tile_size == 4);
    CHECK(source.tile_set.max_zoom == 1);
    CHECK(source.encoding == gh::Encoding::gpkg_coverage);
    CHECK(source.coverage.scale == 0.5);
    CHECK(source.coverage.offset == -100.0);
    CHECK(source.coverage.data_null == 65535.0);
    CHECK(source.coverage.cell == gh::CellEncoding::area);
    CHECK(source.height_reference == "msl");

    // Zoom 0: no row of its own, so the tile's scale is 1 and its offset 0
    st::ReadResult top = store.read({0, 0, 0}, std::nullopt, NOW);
    REQUIRE(top.found == st::Found::tile);
    REQUIRE(top.coverage);
    CHECK(top.coverage->scale == 0.5);
    CHECK(top.coverage->offset == -100.0);
    CHECK(top.coverage->data_null == 65535.0);
    CHECK(top.coverage->tile_scale == 1.0);
    CHECK(top.coverage->tile_offset == 0.0);
    const gh::HeightTile t0 = gh::decode_height_tile(source, top.data, top.coverage->tile_scale,
                                                     top.coverage->tile_offset);
    CHECK(t0.at(0, 0) == 50.0f);       // 300 x 0.5 - 100
    CHECK(t0.at(2, 3) == 57.0f);       // 314
    CHECK(std::isnan(t0.at(3, 3)));    // 65535
    // Zoom 1, tile 1/0: its own scale 2 and offset 10
    st::ReadResult tile = store.read({1, 1, 0}, std::nullopt, NOW);
    REQUIRE(tile.coverage);
    CHECK(tile.coverage->tile_scale == 2.0);
    CHECK(tile.coverage->tile_offset == 10.0);
    CHECK(gh::decode_height_tile(source, tile.data, 2.0, 10.0).at(1, 0) == 6.0f); // (101 x 2 + 10) x 0.5 - 100
    // A tile GDAL left out (all of it no data) is missing: the file has no data there
    CHECK(store.read({1, 0, 0}, std::nullopt, NOW).found == st::Found::missing);
    // Outside its zoom levels, absent
    CHECK(store.read({2, 0, 0}, std::nullopt, NOW).found == st::Found::absent);
}

TEST_CASE("heights: a coverage of float (TIFF) tiles is opened, but not taken as heights") {
    TempDir dir("heights_float");
    const std::string path = dir.file("float.gpkg");
    {
        Db db(path, true);
        make_coverage_gpkg(db, "float");
    }
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(error_of([&] { gh::parse_height_source(store.table(), store.entry()); }) ==
          "height source dem: a coverage of datatype 'float' (TIFF tiles) is not read; make it "
          "with 16-bit PNG tiles (GDAL's TILE_FORMAT=PNG)");
}

TEST_CASE("heights: a package of Terrarium tiles made by MapGlobe's store keeps the entry") {
    TempDir dir("heights_terrarium");
    const std::string path = dir.file("terrarium.gpkg");
    const gh::HeightSource source = gh::parse_height_source(
        "made_up", mercator_entry(R"("encoding": "terrarium", "height_reference": "egm96")"));
    {
        st::TileStore store = st::TileStore::create(path, source.tile_set, st::Kind::package, NOW);
        st::Batch batch;
        st::TileWrite w;
        w.key = {1, 1, 1};
        w.data = terrarium_png(4, std::vector<double>(16, 1234.5));
        batch.tiles.push_back(w);
        store.write(batch, NOW);
        store.finish();
    }
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(!store.coverage());
    const gh::HeightSource again = gh::parse_height_source(store.table(), store.entry());
    CHECK(again.encoding == gh::Encoding::terrarium);
    CHECK(again.height_reference == "egm96");
    const st::ReadResult tile = store.read({1, 1, 1}, std::nullopt, NOW);
    REQUIRE(tile.found == st::Found::tile);
    CHECK(!tile.coverage);
    CHECK(gh::decode_height_tile(again, tile.data).at(2, 1) == 1234.5f);
}

// ----------------------------------------------------------------- asking for heights
//
// A made-up world in store files, read with the file-only Host (no scene is made):
//   fine:   EPSG:4326, 4-pixel tiles, zoom 0 to 2 (8 x 4, 16 x 8 and 32 x 16 pixels, of 45,
//           22.5 and 11.25 degrees), a URL (so a tile that is nowhere is missing), heights
//           above mean sea level. Its package has zoom 0 and 1, and zoom 2 in the west
//           (x 0 to 3) but for tile 1/1, which is in its cache; tile 2/2 has a pixel of no
//           data (column 9, row 9).
//   coarse: zoom 0 and 1, no URL (a tile that is nowhere has no data), with heights below
//           the sea too; tile 1/3/1 is left out.
//   ell:    zoom 0 and 1, 450 m above the ellipsoid everywhere.

namespace {

namespace gd = mapglobe::globe_device;
namespace gg = mapglobe::globe_geoid;
using mapglobe::globe_file_host::FileHost;

constexpr double PI = 3.14159265358979323846;
constexpr double NO_DATA = -10000.0;
constexpr double ELL_HEIGHT = 450.0;

std::string geo_entry(int max_zoom, const std::string& more) {
    return R"({"projection": "EPSG:4326", "top_left": [-180, 90], "resolution_z0": 45,
        "matrix_size_z0": [2, 1], "tile_size": 4, "min_zoom": 0, "max_zoom": )" +
           std::to_string(max_zoom) + R"(, "format": "png", )" + more + "}";
}

// The heights at a pixel (column, row) of a level. Between pixel centres the bilinear
// interpolation gives the same sums (a + b x + c y + d x y is what it reproduces).
double fine_height(int z, double c, double r) {
    return 1000.0 * z + 10.0 * c + r + c * r;
}
double coarse_height(int z, double c, double r) {
    return 100.0 * z + 10.0 * c - 20.0 * r;
}

// A point's position among the pixel centres of level z (column, row).
std::array<double, 2> position(int z, double lon, double lat) {
    const double width = 8.0 * (1 << z);
    return {(lon + 180.0) / 360.0 * width - 0.5, (90.0 - lat) / 180.0 * width / 2.0 - 0.5};
}
double fine_at(int z, double lon, double lat) {
    const auto [c, r] = position(z, lon, lat);
    return fine_height(z, c, r);
}
double coarse_at(int z, double lon, double lat) {
    const auto [c, r] = position(z, lon, lat);
    return coarse_height(z, c, r);
}
// The centre of pixel (column, row) of level z: lon, lat
std::array<double, 2> centre(int z, int column, int row) {
    const double step = 45.0 / (1 << z);
    return {-180.0 + (column + 0.5) * step, 90.0 - (row + 0.5) * step};
}

template <typename F>
Bytes height_tile(F heights, int z, int x, int y, int hole_column = -1, int hole_row = -1) {
    std::vector<double> values;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            values.push_back(column == hole_column && row == hole_row
                                 ? NO_DATA
                                 : heights(z, x * 4 + column, y * 4 + row));
        }
    }
    return terrarium_png(4, values);
}

struct Tile {
    int z;
    int x;
    int y;
    Bytes data;
};

void write_store(const std::string& path, const gh::HeightSource& source, st::Kind kind,
                 const std::vector<Tile>& tiles) {
    st::TileStore store = st::TileStore::create(path, source.tile_set, kind, NOW);
    st::Batch batch;
    for (const Tile& t : tiles) {
        st::TileWrite w;
        w.key = {t.z, t.x, t.y};
        w.data = t.data;
        w.downloaded = NOW;
        batch.tiles.push_back(w);
    }
    store.write(batch, NOW);
    store.finish();
}

// An 8 x 5 geoid (45 degrees a step): 490 + 5 x row + column / 2 metres (row 0 at 90N,
// column 0 at 0E).
std::shared_ptr<const gg::Geoid> small_geoid() {
    lodepng::State state;
    state.info_raw.colortype = LCT_GREY;
    state.info_raw.bitdepth = 16;
    state.info_png.color.colortype = LCT_GREY;
    state.info_png.color.bitdepth = 16;
    state.encoder.auto_convert = 0;
    REQUIRE(lodepng_add_text(&state.info_png, "Title", "small") == 0);
    REQUIRE(lodepng_add_text(&state.info_png, "Offset", "-10") == 0);
    REQUIRE(lodepng_add_text(&state.info_png, "Scale", "0.5") == 0);
    std::vector<unsigned char> raw;
    for (int row = 0; row < 5; ++row) {
        for (int column = 0; column < 8; ++column) {
            const int value = 1000 + 10 * row + column;
            raw.push_back(static_cast<unsigned char>(value >> 8));
            raw.push_back(static_cast<unsigned char>(value & 0xFF));
        }
    }
    std::vector<unsigned char> png;
    REQUIRE(lodepng::encode(png, raw, 8, 5, state) == 0);
    return std::make_shared<const gg::Geoid>(gg::Geoid::decode(Bytes(png.begin(), png.end())));
}

struct World {
    std::string root;
    std::vector<gh::HeightSource> sources; // fine, coarse, ell
    std::shared_ptr<const gg::Geoid> geoid = small_geoid();

    std::string file(const std::string& name) const { return root + "/" + name; }
};

World make_world(const TempDir& dir) {
    World w;
    w.root = dir.path().generic_string();
    const gh::HeightSource fine = gh::parse_height_source("fine", geo_entry(2, R"(
        "title": "Fine heights", "attribution": "Made up", "encoding": "terrarium",
        "no_data": -10000, "folder": "fine", "packages": ["fine_package.gpkg"],
        "url_template": "https://example.invalid/fine/{z}/{x}/{y}.png")"));
    std::vector<Tile> tiles;
    for (int x = 0; x < 2; ++x) {
        tiles.push_back({0, x, 0, height_tile(fine_height, 0, x, 0)});
    }
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) {
            tiles.push_back({1, x, y, height_tile(fine_height, 1, x, y)});
        }
    }
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            if (x == 2 && y == 2) {
                tiles.push_back({2, x, y, height_tile(fine_height, 2, x, y, 1, 1)});
            } else if (x != 1 || y != 1) {
                tiles.push_back({2, x, y, height_tile(fine_height, 2, x, y)});
            }
        }
    }
    write_store(w.file("fine_package.gpkg"), fine, st::Kind::package, tiles);
    write_store(w.file("fine.gpkg"), fine, st::Kind::cache, {{2, 1, 1, height_tile(fine_height, 2, 1, 1)}});

    const gh::HeightSource coarse = gh::parse_height_source("coarse", geo_entry(1, R"(
        "title": "Coarse heights", "attribution": "Also made up", "encoding": "terrarium",
        "packages": ["coarse.gpkg"])"));
    tiles.clear();
    for (int x = 0; x < 2; ++x) {
        tiles.push_back({0, x, 0, height_tile(coarse_height, 0, x, 0)});
    }
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) {
            if (x != 3 || y != 1) {
                tiles.push_back({1, x, y, height_tile(coarse_height, 1, x, y)});
            }
        }
    }
    write_store(w.file("coarse.gpkg"), coarse, st::Kind::package, tiles);

    const gh::HeightSource ell = gh::parse_height_source("ell", geo_entry(1, R"(
        "encoding": "terrarium", "height_reference": "ellipsoid", "packages": ["ell.gpkg"])"));
    const auto flat = [](int, double, double) { return ELL_HEIGHT; };
    tiles.clear();
    for (int x = 0; x < 2; ++x) {
        tiles.push_back({0, x, 0, height_tile(flat, 0, x, 0)});
    }
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) {
            tiles.push_back({1, x, y, height_tile(flat, 1, x, y)});
        }
    }
    write_store(w.file("ell.gpkg"), ell, st::Kind::package, tiles);
    w.sources = {fine, coarse, ell};
    return w;
}

// A file-only Host that counts what it is asked, and downloads the fine source's tiles
// when downloads is set.
class CountingHost : public FileHost {
public:
    bool downloads = false;
    int redraws = 0;
    void request_redraw() override { ++redraws; }
    std::map<std::string, int> reads; // store file -> reads
    int fetches = 0;
    std::string last_url;

    int all_reads() const {
        int n = 0;
        for (const auto& [store, count] : reads) {
            n += count;
        }
        return n;
    }
    bool can_download() const override { return downloads; }
    void read_tile_bytes(const gd::StoreTile& tile, gd::BytesCallback done) override {
        reads[tile.store] += 1;
        FileHost::read_tile_bytes(tile, std::move(done));
    }
    void fetch_tile_bytes(const std::string& url, const std::string& /*user_agent*/,
                          const gd::StoreTile& tile, gd::BytesCallback done) override {
        fetches += 1;
        last_url = url;
        post([tile, done = std::move(done)] {
            gd::BytesAnswer answer;
            answer.result = gd::BytesAnswer::Result::bytes;
            answer.data = height_tile(fine_height, tile.z, tile.x, tile.y);
            answer.downloaded = true;
            done(std::move(answer));
        });
    }
};

double one(const gh::Heights& heights, gh::Handle handle, double lon, double lat) {
    const std::array<double, 1> x = {lon};
    const std::array<double, 1> y = {lat};
    std::array<double, 1> out = {0.0};
    heights.sample(handle, x, y, out);
    return out[0];
}

double geoid_at(const gh::Heights& heights, double lon, double lat) {
    const std::array<double, 1> x = {lon};
    const std::array<double, 1> y = {lat};
    std::array<double, 1> out = {0.0};
    heights.geoid_height(x, y, out);
    return out[0];
}

template <typename E, typename F>
std::string thrown(F&& f) {
    try {
        f();
    } catch (const E& e) {
        return e.what();
    }
    return "(nothing thrown)";
}

gh::Request area_request(std::vector<std::string> sources, std::array<double, 4> area, int level) {
    gh::Request r;
    r.sources = std::move(sources);
    r.area = area;
    r.level = level;
    r.reference = gh::Reference::msl;
    r.sea = gh::Sea::floor;
    return r;
}

const std::array<double, 4> WEST = {-170.0, -80.0, -10.0, 80.0}; // the fine source's zoom 2

} // namespace

TEST_CASE("heights layer: samples at pixel centres, between them, across tile edges and 180") {
    TempDir dir("heights_layer_samples");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const gh::Handle h = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    const gh::Report report = heights.report(h);
    REQUIRE(report.ok);
    CHECK(report.finished);
    CHECK(report.error.empty());
    CHECK(report.problems.empty());
    CHECK(report.geoid.empty()); // nothing converted

    // At pixel centres: the heights as encoded
    for (int column = 1; column < 15; column += 3) {
        for (int row = 1; row < 15; row += 2) {
            const auto [lon, lat] = centre(2, column, row);
            INFO(column << ", " << row);
            CHECK(one(heights, h, lon, lat) == fine_height(2, column, row));
        }
    }
    // Between them: the bilinear values, and NaN where a pixel with weight has no data
    const std::vector<float> grid = heights.grid(h, WEST, 23, 19);
    REQUIRE(grid.size() == 23u * 19u);
    for (int row = 0; row < 19; ++row) {
        for (int column = 0; column < 23; ++column) {
            const double lon = -170.0 + 160.0 * column / 22.0;
            const double lat = 80.0 - 160.0 * row / 18.0;
            const auto [c, r] = position(2, lon, lat);
            const float got = grid[static_cast<std::size_t>(row) * 23 + column];
            INFO(lon << ", " << lat);
            if (c > 8.0 && c < 10.0 && r > 8.0 && r < 10.0) {
                CHECK(std::isnan(got));
            } else {
                CHECK(std::abs(got - fine_height(2, c, r)) < 1e-3);
            }
        }
    }
    CHECK(one(heights, h, -112.5, 11.25) == 2097.25); // the middle of four pixel centres
    // Across tile edges (x 0 | 1 at 135W; y 0 | 1 at 45N): continuous
    for (const double lat : {30.0, 45.0, 52.3}) {
        for (const double lon : {-135.0 - 1e-9, -135.0, -135.0 + 1e-9}) {
            CHECK(std::abs(one(heights, h, lon, lat) - fine_at(2, -135.0, lat)) < 1e-6);
        }
    }
    CHECK(std::abs(one(heights, h, -100.0, 45.0 + 1e-9) - one(heights, h, -100.0, 45.0 - 1e-9)) < 1e-6);

    // Across 180, and at the pole (zoom 1; an area that crosses 180)
    const gh::Handle wide = heights.prepare_and_wait(area_request({"fine"}, {170.0, -10.0, -170.0, 90.0}, 1));
    REQUIRE(heights.report(wide).ok);
    const double across = (fine_height(1, 15, 3) + fine_height(1, 0, 3) + fine_height(1, 15, 4) +
                           fine_height(1, 0, 4)) / 4.0;
    CHECK(one(heights, wide, 180.0, 0.0) == across);
    CHECK(one(heights, wide, -180.0, 0.0) == across);
    CHECK(std::abs(one(heights, wide, 179.999, 0.0) - one(heights, wide, -179.999, 0.0)) < 0.1);
    CHECK(one(heights, wide, 180.0, 90.0) == (fine_height(1, 15, 0) + fine_height(1, 0, 0)) / 2.0);
    const gh::Report wide_report = heights.report(wide);
    CHECK(wide_report.sources[0].tiles_used == 4); // x 3 and 0, y 0 and 1
}

TEST_CASE("heights layer: two sources in order, with a hole and missing tiles") {
    TempDir dir("heights_layer_two");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    gh::Request r = area_request({"fine", "coarse"}, {-170.0, -60.0, 60.0, 60.0}, 2);

    // Missing fail (the default): the fine source's zoom 2 east of 0 is nowhere here
    const gh::Handle failed = heights.prepare_and_wait(r);
    const gh::Report no = heights.report(failed);
    CHECK(no.finished);
    CHECK(!no.ok);
    CHECK(no.error == "8 tiles of fine at level 2 are missing: not on the disk, and this Host "
                      "does not download (with missing coarser, coarser tiles stand in)");
    CHECK(no.sources[0].tiles_missing == 8);
    CHECK(no.sources[0].tiles_used == 16);
    CHECK(no.sources[1].tiles_used == 0); // never reached
    REQUIRE(!no.problems.empty());
    CHECK(no.problems.back() ==
          "fine: 8 tiles not on the disk were not downloaded: this Host does not download");
    CHECK(thrown<std::invalid_argument>([&] { one(heights, failed, 0.0, 0.0); }) ==
          "heights: the prepare " + std::to_string(failed) + " failed: " + no.error);

    // Missing coarser: the fine source's zoom 1 stands in, before the coarse source
    r.missing = gh::Missing::coarser;
    const gh::Handle h = heights.prepare_and_wait(r);
    const gh::Report report = heights.report(h);
    REQUIRE(report.ok);
    CHECK(std::abs(one(heights, h, 30.0, 10.0) - fine_at(1, 30.0, 10.0)) < 1e-9);
    CHECK(std::abs(one(heights, h, -150.0, 30.0) - fine_at(2, -150.0, 30.0)) < 1e-9);
    // The hole: the coarse source answers there
    const auto [hole_lon, hole_lat] = centre(2, 9, 9);
    CHECK(one(heights, h, hole_lon, hole_lat) == 57.5);
    CHECK(coarse_at(1, hole_lon, hole_lat) == 57.5);

    REQUIRE(report.sources.size() == 2);
    const gh::SourceReport& fine = report.sources[0];
    CHECK(fine.name == "fine");
    CHECK(fine.title == "Fine heights");
    CHECK(fine.attribution == "Made up");
    CHECK(fine.height_reference == "msl");
    CHECK(fine.level == 2);
    CHECK(fine.levels_used == std::vector<int>{2, 1});
    CHECK(fine.tiles_used == 16);
    CHECK(fine.tiles_missing == 8);
    CHECK(fine.tiles_no_data == 0);
    CHECK(fine.stores == std::vector<std::string>{world.file("fine_package.gpkg"), world.file("fine.gpkg")});
    CHECK(!fine.downloaded);
    const gh::SourceReport& coarse = report.sources[1];
    CHECK(coarse.level == 1); // its finest
    CHECK(coarse.tiles_used == 4); // around the hole
    CHECK(coarse.tiles_not_needed == 4);
    CHECK(coarse.tiles_used + coarse.tiles_not_needed + coarse.tiles_no_data == 8);
    CHECK(coarse.stores == std::vector<std::string>{world.file("coarse.gpkg")});

    // No source has data: NaN (the coarse source's tile 1/3/1 is not in its package)
    const gh::Handle none = heights.prepare_and_wait(area_request({"coarse"}, {100.0, -80.0, 170.0, -10.0}, 1));
    REQUIRE(heights.report(none).ok);
    CHECK(heights.report(none).sources[0].tiles_no_data == 1);
    CHECK(std::isnan(one(heights, none, 135.0, -45.0)));
}

TEST_CASE("heights layer: fail or coarser, and where the tiles may come from") {
    TempDir dir("heights_layer_network");
    const World world = make_world(dir);
    CountingHost host;
    host.downloads = true;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const std::array<double, 4> tile_1_1 = {-125.0, 10.0, -100.0, 35.0}; // only in the cache
    const auto [lon, lat] = centre(2, 5, 5);

    // Packages only: the cache is never read, nothing is downloaded
    gh::Request r = area_request({"fine"}, tile_1_1, 2);
    r.network = gh::Network::packages;
    const gh::Handle failed = heights.prepare_and_wait(r);
    CHECK(heights.report(failed).error ==
          "1 tile of fine at level 2 is missing: not in its packages, and the request reads "
          "packages only (with missing coarser, coarser tiles stand in)");
    r.missing = gh::Missing::coarser;
    const gh::Handle coarser = heights.prepare_and_wait(r);
    const gh::Report coarser_report = heights.report(coarser);
    REQUIRE(coarser_report.ok);
    CHECK(coarser_report.sources[0].levels_used == std::vector<int>{1});
    CHECK(coarser_report.sources[0].tiles_missing == 1);
    CHECK(std::abs(one(heights, coarser, lon, lat) - fine_at(1, lon, lat)) < 1e-9);
    CHECK(host.reads[world.file("fine.gpkg")] == 0);
    CHECK(host.fetches == 0);

    // Offline: packages and caches, never a download
    r.network = gh::Network::offline;
    r.missing = gh::Missing::fail;
    const gh::Handle offline = heights.prepare_and_wait(r);
    REQUIRE(heights.report(offline).ok);
    CHECK(one(heights, offline, lon, lat) == fine_height(2, 5, 5));
    CHECK(host.reads[world.file("fine.gpkg")] == 1);
    CHECK(heights.report(offline).sources[0].stores == std::vector<std::string>{world.file("fine.gpkg")});
    const std::array<double, 4> tile_4_1 = {25.0, 10.0, 35.0, 35.0}; // nowhere
    r.area = tile_4_1;
    CHECK(!heights.report(heights.prepare_and_wait(r)).ok);
    CHECK(host.fetches == 0);

    // Download: as the entry and the store allow
    r.network = gh::Network::download;
    const gh::Handle downloaded = heights.prepare_and_wait(r);
    const gh::Report report = heights.report(downloaded);
    REQUIRE(report.ok);
    CHECK(host.fetches == 1);
    CHECK(host.last_url == "https://example.invalid/fine/2/4/1.png");
    CHECK(report.sources[0].downloaded);
    const auto [east_lon, east_lat] = centre(2, 18, 5);
    CHECK(one(heights, downloaded, east_lon, east_lat) == fine_height(2, 18, 5));
}

TEST_CASE("heights layer: above the ellipsoid or the sea, and the sea's surface or floor") {
    TempDir dir("heights_layer_reference");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const std::vector<double> lon = {-150.0, -100.0, -30.0, -20.5};
    const std::vector<double> lat = {60.0, 10.0, -30.0, -70.1};
    const auto points = [&](const std::string& source, gh::Reference reference, gh::Sea sea) {
        gh::Request r;
        r.sources = {source};
        r.lon = lon;
        r.lat = lat;
        r.level = 2;
        r.reference = reference;
        r.sea = sea;
        const gh::Handle h = heights.prepare_and_wait(r);
        REQUIRE(heights.report(h).ok);
        std::vector<double> out(lon.size());
        heights.sample(h, lon, lat, out);
        return std::pair{out, heights.report(h)};
    };
    std::vector<double> geoid(lon.size());
    heights.geoid_height(lon, lat, geoid);
    CHECK(geoid[0] == world.geoid->height(lon[0], lat[0]));

    // msl and ellipsoid differ by the geoid's height
    const auto [msl, msl_report] = points("fine", gh::Reference::msl, gh::Sea::floor);
    const auto [ell, ell_report] = points("fine", gh::Reference::ellipsoid, gh::Sea::floor);
    for (std::size_t i = 0; i < lon.size(); ++i) {
        CHECK(std::abs(ell[i] - msl[i] - geoid[i]) < 1e-9);
    }
    CHECK(msl_report.geoid.empty());
    CHECK(ell_report.geoid == "small");

    // The sea: the coarse source's pixel 0/7 of zoom 1 is 40 m below it
    const auto [sea_lon, sea_lat] = centre(1, 0, 7);
    gh::Request r;
    r.sources = {"coarse"};
    r.lon = {sea_lon};
    r.lat = {sea_lat};
    r.level = 1;
    const double n = geoid_at(heights, sea_lon, sea_lat);
    for (const auto& [reference, sea, expected] :
         {std::tuple{gh::Reference::msl, gh::Sea::floor, -40.0},
          std::tuple{gh::Reference::msl, gh::Sea::surface, 0.0},
          std::tuple{gh::Reference::ellipsoid, gh::Sea::floor, -40.0 + n},
          std::tuple{gh::Reference::ellipsoid, gh::Sea::surface, n}}) {
        r.reference = reference;
        r.sea = sea;
        const gh::Handle h = heights.prepare_and_wait(r);
        CHECK(std::abs(one(heights, h, sea_lon, sea_lat) - expected) < 1e-9);
    }
    // A source above the ellipsoid: 450 m is below the made-up geoid (490 m and more)
    r.sources = {"ell"};
    for (const auto& [reference, sea, expected] :
         {std::tuple{gh::Reference::msl, gh::Sea::floor, ELL_HEIGHT - n},
          std::tuple{gh::Reference::msl, gh::Sea::surface, 0.0},
          std::tuple{gh::Reference::ellipsoid, gh::Sea::floor, ELL_HEIGHT},
          std::tuple{gh::Reference::ellipsoid, gh::Sea::surface, n}}) {
        r.reference = reference;
        r.sea = sea;
        const gh::Handle h = heights.prepare_and_wait(r);
        CHECK(std::abs(one(heights, h, sea_lon, sea_lat) - expected) < 1e-9);
        CHECK(heights.report(h).geoid == (reference == gh::Reference::ellipsoid && sea == gh::Sea::floor ? "" : "small"));
    }

    // Without a geoid, only what needs none
    gh::Heights no_geoid(host, world.sources, world.root, nullptr);
    r.sources = {"fine"};
    r.reference = gh::Reference::ellipsoid;
    CHECK(thrown<std::invalid_argument>([&] { no_geoid.need(r); }) ==
          "heights: the heights of 'fine' are above msl, and converting them needs the geoid, "
          "which this layer was not given");
    r.reference = gh::Reference::msl;
    r.sea = gh::Sea::surface;
    CHECK(no_geoid.need(r).tiles == 1);
    CHECK(thrown<std::invalid_argument>([&] { geoid_at(no_geoid, 0.0, 0.0); }) ==
          "heights: this layer was given no geoid");

    // Given later (the browser fetches it): then as a layer that had it from the start
    CHECK_FALSE(no_geoid.has_geoid());
    CHECK(heights.has_geoid());
    CHECK(thrown<std::invalid_argument>([&] { no_geoid.set_geoid(nullptr); }) ==
          "heights: no geoid given");
    no_geoid.set_geoid(world.geoid);
    CHECK(no_geoid.has_geoid());
    CHECK(geoid_at(no_geoid, sea_lon, sea_lat) == n);
    r.reference = gh::Reference::ellipsoid;
    r.sea = gh::Sea::floor;
    const gh::Handle later = no_geoid.prepare_and_wait(r);
    REQUIRE(no_geoid.report(later).ok);
    CHECK(no_geoid.report(later).geoid == "small");
    const gh::Handle from_start = heights.prepare_and_wait(r);
    CHECK(one(no_geoid, later, sea_lon, sea_lat) == one(heights, from_start, sea_lon, sea_lat));
    CHECK(thrown<std::invalid_argument>([&] { no_geoid.set_geoid(world.geoid); }) ==
          "heights: this layer has a geoid already");
}

TEST_CASE("heights layer: lowest and highest bound every sample in their area") {
    TempDir dir("heights_layer_bounds");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const std::array<double, 4> prepared = {-170.0, -60.0, 60.0, 60.0};
    for (const auto& [reference, sea] : {std::pair{gh::Reference::msl, gh::Sea::floor},
                                         std::pair{gh::Reference::ellipsoid, gh::Sea::surface}}) {
        gh::Request r = area_request({"fine", "coarse"}, prepared, 2);
        r.missing = gh::Missing::coarser;
        r.reference = reference;
        r.sea = sea;
        const gh::Handle h = heights.prepare_and_wait(r);
        REQUIRE(heights.report(h).ok);
        for (const std::array<double, 4>& area :
             {prepared, std::array{-80.0, -30.0, -60.0, -10.0}, std::array{20.0, 0.0, 50.0, 30.0},
              std::array{-140.0, 20.0, -130.0, 50.0}}) {
            const auto [lowest, highest] = heights.lowest_highest(h, area);
            REQUIRE(lowest <= highest);
            const std::vector<float> samples = heights.grid(h, area, 41, 41);
            double low = 1e300;
            double high = -1e300;
            for (const float s : samples) {
                if (!std::isnan(s)) {
                    low = std::min(low, static_cast<double>(s));
                    high = std::max(high, static_cast<double>(s));
                }
            }
            INFO(area[0] << ", " << area[1] << ", " << area[2] << ", " << area[3]);
            CHECK(lowest <= low + 1e-3);
            CHECK(highest >= high - 1e-3);
        }
    }
    // From the pixels samples read, not whole tiles: a pixel centre's area is that pixel
    const gh::Handle h = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    const auto [lon, lat] = centre(2, 5, 6);
    const auto bounds = heights.lowest_highest(h, {lon, lat, lon, lat});
    CHECK(bounds[0] == fine_height(2, 5, 6));
    CHECK(bounds[1] == fine_height(2, 5, 6));
    // Above the ellipsoid, with the geoid's range over the area
    gh::Request r = area_request({"ell"}, {-100.0, -30.0, 100.0, 30.0}, 1);
    const gh::Handle ell = heights.prepare_and_wait(r);
    const auto geoid = world.geoid->range(-100.0, -30.0, 100.0, 30.0);
    const auto above_sea = heights.lowest_highest(ell, {-100.0, -30.0, 100.0, 30.0});
    CHECK(above_sea[0] == ELL_HEIGHT - geoid[1]);
    CHECK(above_sea[1] == ELL_HEIGHT - geoid[0]);
    r.reference = gh::Reference::ellipsoid;
    const gh::Handle ell_ellipsoid = heights.prepare_and_wait(r);
    const auto exact = heights.lowest_highest(ell_ellipsoid, {-100.0, -30.0, 100.0, 30.0});
    CHECK(exact[0] == ELL_HEIGHT);
    CHECK(exact[1] == ELL_HEIGHT);
}

TEST_CASE("heights layer: sampling outside what was prepared is an error") {
    TempDir dir("heights_layer_outside");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const gh::Handle h = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    CHECK(thrown<std::out_of_range>([&] { one(heights, h, 0.0, 0.0); }) ==
          "heights: the point (0, 0) is outside what was prepared");
    CHECK(thrown<std::out_of_range>([&] { one(heights, h, -100.0, 95.0); }) ==
          "heights: the point (-100, 95) is outside what was prepared");
    CHECK(thrown<std::out_of_range>([&] { heights.grid(h, {0.0, 0.0, 10.0, 10.0}, 3, 3); }) ==
          "heights: the point (0, 10) is outside what was prepared");
    CHECK(thrown<std::out_of_range>([&] { heights.lowest_highest(h, {-20.0, 0.0, 10.0, 10.0}); }) ==
          "heights: the area (-20, 0, 10, 10) is not all in what was prepared");
    // Numbers with a fraction (with a point also where the locale has a decimal comma)
    CHECK(thrown<std::out_of_range>([&] { one(heights, h, 0.5, -0.25); }) ==
          "heights: the point (0.5, -0.25) is outside what was prepared");
    gh::Request wide = area_request({"fine"}, {-170.0, -80.0, 80.0, 80.0}, 2);
    wide.budget_bytes = 100;
    CHECK(heights.need(wide).bytes == 6 * 4 * 64); // 6 x 4 tiles of 4 x 4 floats
    CHECK(heights.report(heights.prepare_and_wait(wide)).error ==
          "it would need 24 tiles, 1.5 KB, over its budget of 100 bytes");
    CHECK(thrown<std::invalid_argument>([&] {
              one(heights, h, std::numeric_limits<double>::quiet_NaN(), 0.0);
          }) == "heights: a point is not a number");
    const std::vector<double> two = {-100.0, -90.0};
    const std::vector<double> one_lat = {0.0};
    std::vector<double> out(2);
    CHECK(thrown<std::invalid_argument>([&] { heights.sample(h, two, one_lat, out); }) ==
          "heights: lon, lat and out differ in length");
    // The edges are in it
    CHECK(!std::isnan(one(heights, h, -170.0, 80.0)));
    CHECK(!std::isnan(one(heights, h, -10.0, -80.0)));

    // Points: those given, and others whose tiles were prepared
    gh::Request r;
    r.sources = {"fine"};
    r.lon = {-150.0};
    r.lat = {30.0};
    r.level = 2;
    r.reference = gh::Reference::msl;
    const gh::Handle p = heights.prepare_and_wait(r);
    CHECK(one(heights, p, -150.0, 30.0) == fine_at(2, -150.0, 30.0));
    CHECK(std::abs(one(heights, p, -150.5, 30.2) - fine_at(2, -150.5, 30.2)) < 1e-9);
    CHECK(thrown<std::out_of_range>([&] { one(heights, p, 100.0, 0.0); }) ==
          "heights: the point (100, 0) is outside what was prepared");

    // Unknown handles
    heights.release(p);
    CHECK(thrown<std::invalid_argument>([&] { one(heights, p, -150.0, 30.0); }) ==
          "heights: no prepare has the handle " + std::to_string(p));
    CHECK(thrown<std::invalid_argument>([&] { heights.report(12345); }) ==
          "heights: no prepare has the handle 12345");
}

TEST_CASE("heights layer: two prepares keep their tiles, and each its own budget") {
    TempDir dir("heights_layer_budgets");
    const World world = make_world(dir);
    CountingHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const auto [lon, lat] = centre(2, 5, 6);

    const gh::Handle a = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    REQUIRE(heights.report(a).ok);
    const int reads_a = host.all_reads();
    CHECK(reads_a == 16 + 1); // 16 tiles, one of them in the cache after the package

    // Another prepare at another level, with too small a budget: it fails before it reads
    gh::Request small = area_request({"fine"}, WEST, 1);
    const gh::Need need = heights.need(small);
    CHECK(need.tiles == 8);
    CHECK(need.bytes == 8 * 4 * 4 * 4);
    small.budget_bytes = 100;
    const gh::Handle b = heights.prepare_and_wait(small);
    CHECK(heights.report(b).error == "it would need 8 tiles, 512 bytes, over its budget of 100 bytes");
    CHECK(host.all_reads() == reads_a);
    CHECK(one(heights, a, lon, lat) == fine_height(2, 5, 6));

    // The same tiles again: shared with the first prepare, not read again (but for the
    // package's look for tile 1/1, which is in the cache)
    const gh::Handle c = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    REQUIRE(heights.report(c).ok);
    CHECK(host.all_reads() == reads_a + 1);
    heights.release(a);
    CHECK(one(heights, c, lon, lat) == fine_height(2, 5, 6));

    // Another level with room enough: both keep theirs
    small.budget_bytes = gh::DEFAULT_BUDGET;
    const gh::Handle d = heights.prepare_and_wait(small);
    REQUIRE(heights.report(d).ok);
    CHECK(one(heights, d, lon, lat) == fine_at(1, lon, lat));
    CHECK(one(heights, c, lon, lat) == fine_height(2, 5, 6));
}

TEST_CASE("heights layer: prepares at once share each tile's read, download and decoding") {
    TempDir dir("heights_layer_at_once");
    World world = make_world(dir);
    // A source with a URL only: its tiles are downloaded (CountingHost gives fine's)
    world.sources.push_back(gh::parse_height_source("web", geo_entry(2, R"(
        "encoding": "terrarium", "url_template": "https://example.invalid/web/{z}/{x}/{y}.png")")));
    CountingHost host;
    host.downloads = true;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    const auto [lon, lat] = centre(2, 5, 6);

    // Three prepares asked for before the Host runs any: each tile is looked for in the
    // cache once and downloaded once
    std::vector<gh::Handle> handles;
    for (int k = 0; k < 3; ++k) {
        handles.push_back(heights.prepare(area_request({"web"}, WEST, 2)));
    }
    host.pump();
    CHECK(host.fetches == 16);
    CHECK(host.all_reads() == 16); // the cache, web.gpkg, has none of them
    for (const gh::Handle h : handles) {
        const gh::Report report = heights.report(h);
        REQUIRE(report.ok);
        CHECK(report.sources[0].tiles_used == 16);
        CHECK(report.sources[0].downloaded);
        CHECK(one(heights, h, lon, lat) == fine_height(2, 5, 6));
    }
    // A downloaded tile is shared too, while a prepare holds it: none is downloaded again
    const gh::Handle later = heights.prepare_and_wait(area_request({"web"}, WEST, 2));
    REQUIRE(heights.report(later).ok);
    CHECK(host.fetches == 16);
    CHECK_FALSE(heights.report(later).sources[0].downloaded);
    // Released, they go: the next prepare downloads them again
    for (const gh::Handle h : handles) {
        heights.release(h);
    }
    heights.release(later);
    const gh::Handle again = heights.prepare_and_wait(area_request({"web"}, WEST, 2));
    REQUIRE(heights.report(again).ok);
    CHECK(host.fetches == 32);
}

TEST_CASE("heights layer: what a request would need, and the level for a detail") {
    TempDir dir("heights_layer_need");
    const World world = make_world(dir);
    std::vector<gh::HeightSource> sources = world.sources;
    sources.push_back(gh::parse_height_source("merc", R"({"projection": "EPSG:3857",
        "top_left": [-20037508.342789244, 20037508.342789244],
        "resolution_z0": 10018754.171394622, "matrix_size_z0": [1, 1], "tile_size": 4,
        "min_zoom": 0, "max_zoom": 3, "encoding": "terrarium"})"));
    FileHost host;
    const gh::Heights heights(host, sources, world.root, world.geoid);

    gh::Request r = area_request({"fine"}, WEST, 2);
    gh::Need need = heights.need(r);
    CHECK(need.tiles == 16);
    CHECK(need.bytes == 16 * 4 * 4 * 4);
    REQUIRE(need.sources.size() == 1);
    CHECK(need.sources[0].name == "fine");
    CHECK(need.sources[0].level == 2);
    CHECK(need.sources[0].tiles == 16);
    // A pixel's longer side, the largest in the area: here north-south at 80 degrees
    const double a = 6378137.0;
    const double e2 = 0.00669437999014132;
    const double s80 = std::sin(80.0 * PI / 180.0);
    const double north = PI / 16.0 * a * (1.0 - e2) / std::pow(1.0 - e2 * s80 * s80, 1.5);
    CHECK(need.sources[0].pixel_m == doctest::Approx(std::max(north, 2.0 * PI / 32.0 * a)).epsilon(1e-12));

    // Detail in metres: the coarsest level at least that fine, at most the finest
    r.level = -1;
    for (const auto& [detail, level] : {std::pair{1.3e6, 2}, std::pair{3e6, 1}, std::pair{6e6, 0},
                                        std::pair{1e3, 2}}) {
        r.detail_m = detail;
        CHECK(heights.need(r).sources[0].level == level);
    }
    // Web Mercator: the latitude nearest the equator counts
    r.sources = {"merc"};
    r.detail_m = 3e6;
    r.area = std::array{-10.0, -10.0, 10.0, 10.0};
    CHECK(heights.need(r).sources[0].level == 2); // 2.5 km pixels at the equator
    r.area = std::array{-10.0, 60.0, 10.0, 80.0};
    CHECK(heights.need(r).sources[0].level == 1); // 5 km at the equator, 2.5 km at 60N

    // Points: the tiles their samples read
    r = area_request({"fine", "coarse"}, WEST, 2);
    r.area.reset();
    r.lon = {-150.0, -150.1, 100.0, -135.0};
    r.lat = {30.0, 30.1, -20.0, 45.0}; // the last on the corner of four tiles
    need = heights.need(r);
    CHECK(need.sources[0].tiles == 5); // 0/1 (the first two and the last), 6/2, 0/0, 1/0, 1/1
    CHECK(need.sources[1].tiles == 3); // 0/0, 2/1, 3/1
    CHECK(need.tiles == 8);

    // Requests that are not one
    const auto refused = [&](const std::function<void(gh::Request&)>& change) {
        gh::Request bad = area_request({"fine"}, WEST, 2);
        change(bad);
        return thrown<std::invalid_argument>([&] { heights.need(bad); });
    };
    CHECK(refused([](gh::Request& q) { q.lon = {0.0}; q.lat = {0.0}; }) ==
          "heights: a request has an area or points, not both");
    CHECK(refused([](gh::Request& q) { q.area.reset(); }) == "heights: a request needs an area or points");
    CHECK(refused([](gh::Request& q) { q.area.reset(); q.lon = {0.0, 1.0}; q.lat = {0.0}; }) ==
          "heights: lon and lat differ in length (2 and 1)");
    CHECK(refused([](gh::Request& q) { q.area.reset(); q.lon = {0.0}; q.lat = {95.0}; }) ==
          "heights: point 0's latitude 95 is outside -90..90");
    CHECK(refused([](gh::Request& q) {
              q.area.reset();
              q.lon = {0.0};
              q.lat = {90.5};
          }) == "heights: point 0's latitude 90.5 is outside -90..90");
    CHECK(refused([](gh::Request& q) { q.area = std::array{0.0, 10.0, 5.0, 0.0}; }) ==
          "heights: the area's south and north must be in -90..90, the south not above the north");
    CHECK(refused([](gh::Request& q) { q.area = std::array{0.0, 0.0, 200.0, 1.0}; }) ==
          "heights: the area's west and east must be in -180..180 (an east below the west crosses 180)");
    CHECK(refused([](gh::Request& q) { q.level = -1; }) ==
          "heights: a request needs a detail (detail_m above 0) or a level (0 or more)");
    CHECK(refused([](gh::Request& q) { q.sources = {"srtm"}; }) == "heights: there is no height source 'srtm'");
    CHECK(refused([](gh::Request& q) { q.sources = {"fine", "fine"}; }) ==
          "heights: the height source 'fine' is named twice");
    CHECK(refused([](gh::Request& q) { q.budget_bytes = 0; }) == "heights: the budget must be above 0 bytes");
    CHECK(refused([](gh::Request& q) { q.sources.clear(); q.surface = gh::Surface::surface; }) == "(nothing thrown)");
    // The layer's own order: the terrain sources
    r = area_request({}, WEST, 1);
    r.reference = gh::Reference::ellipsoid;
    need = heights.need(r);
    REQUIRE(need.sources.size() == 4);
    CHECK(need.sources[0].name == "fine");
    CHECK(need.sources[3].name == "merc");
}

TEST_CASE("heights layer: a package made with GDAL, and Web Mercator's limit") {
    TempDir dir("heights_layer_gdal");
    World world = make_world(dir);
    {
        Db db(world.file("dem.gpkg"), true);
        make_coverage_gpkg(db);
    }
    gh::HeightSource dem = [&] {
        st::TileStore store = st::TileStore::open(world.file("dem.gpkg"), true);
        return gh::parse_height_source("dem", store.entry());
    }();
    dem.tile_set.packages = {"dem.gpkg"};
    // The same from the file alone: its path, absolute, is its one package
    const gh::HeightSource from_file = gh::package_source(world.file("dem.gpkg"));
    CHECK(from_file.tile_set.name == "dem");
    CHECK(from_file.encoding == gh::Encoding::gpkg_coverage);
    CHECK(from_file.tile_set.packages == std::vector<std::string>{world.file("dem.gpkg")});
    CHECK(from_file.tile_set.folder.empty());
    CHECK_THROWS_AS(gh::package_source(world.file("none.gpkg")), st::StoreError);
    // In heights.json, an entry that names the package need not repeat its coverage: the
    // package's own values are used
    dem.coverage = {};
    world.sources.push_back(dem);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);

    // Pixel 5/1 of zoom 1 (in tile 1/0, with its own scale 2 and offset 10): raw value 105,
    // so (105 x 2 + 10) x 0.5 - 100 = 10 m. At 88N, beyond Web Mercator's limit, the next
    // source answers: the coarse source's row 0 at column 10.5 of zoom 1.
    const double lat = std::atan(std::sinh(PI * (1.0 - 2.0 * 1.5 / 8.0))) * 180.0 / PI;
    gh::Request r;
    r.sources = {"dem", "coarse"};
    r.lon = {67.5, 67.5};
    r.lat = {lat, 88.0};
    r.level = 1;
    r.reference = gh::Reference::msl;
    r.sea = gh::Sea::floor;
    const gh::Handle h = heights.prepare_and_wait(r);
    const gh::Report report = heights.report(h);
    REQUIRE(report.ok);
    std::vector<double> out(2);
    heights.sample(h, r.lon, r.lat, out);
    CHECK(std::abs(out[0] - 10.0) < 1e-9);
    CHECK(out[1] == coarse_height(1, 10.5, 0.0));
    CHECK(report.sources[0].tiles_used == 1);
    CHECK(report.sources[0].stores == std::vector<std::string>{world.file("dem.gpkg")});
    CHECK(report.sources[1].tiles_used == 1); // for the second point only
    // The file as its own source, in a layer whose root is elsewhere
    gh::Heights elsewhere(host, {from_file, world.sources[1]}, world.root + "/elsewhere",
                          world.geoid);
    const gh::Handle e = elsewhere.prepare_and_wait(r);
    REQUIRE(elsewhere.report(e).ok);
    CHECK(std::abs(one(elsewhere, e, 67.5, lat) - 10.0) < 1e-9);
    CHECK(elsewhere.report(e).sources[0].stores == std::vector<std::string>{world.file("dem.gpkg")});
    // A tile GDAL left out has no data: the next source answers there
    const double west_lat = std::atan(std::sinh(PI * (1.0 - 2.0 * 2.5 / 8.0))) * 180.0 / PI;
    r.lon = {-67.5};
    r.lat = {west_lat};
    const gh::Handle w = heights.prepare_and_wait(r);
    CHECK(heights.report(w).sources[0].tiles_no_data == 1);
    CHECK(one(heights, w, -67.5, west_lat) == doctest::Approx(coarse_at(1, -67.5, west_lat)));
}

TEST_CASE("heights layer: a prepare calls back on the Host's thread, once") {
    TempDir dir("heights_layer_callback");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    int calls = 0;
    gh::Report seen;
    gh::Handle h = 0;
    h = heights.prepare(area_request({"coarse"}, WEST, 1),
                                         [&](gh::Handle handle, const gh::Report& report) {
                                             calls += 1;
                                             CHECK(handle == h);
                                             seen = report;
                                         });
    const gh::Report before = heights.report(h);
    CHECK(!before.finished);
    CHECK(before.need.tiles == 8);
    CHECK(calls == 0); // nothing until the Host's thread runs it
    CHECK(host.pump());
    CHECK(calls == 1);
    CHECK(seen.ok);
    CHECK(heights.report(h).finished);
    CHECK(!host.pump());
    CHECK(calls == 1);

    // Released before it finishes: no call, and the handle is gone
    const gh::Handle gone = heights.prepare(area_request({"coarse"}, WEST, 1),
                                            [&](gh::Handle, const gh::Report&) { calls += 1; });
    heights.release(gone);
    host.pump();
    CHECK(calls == 1);
    CHECK(thrown<std::invalid_argument>([&] { heights.report(gone); }) ==
          "heights: no prepare has the handle " + std::to_string(gone));
}

#ifndef __EMSCRIPTEN__ // no threads in the WebAssembly build
TEST_CASE("heights layer: prepares and samples from several threads at once") {
    TempDir dir("heights_layer_threads");
    const World world = make_world(dir);
    FileHost host;
    gh::Heights heights(host, world.sources, world.root, world.geoid);
    // Each thread prepares (pumping the Host, one at a time) and samples its own handle
    // and a shared one
    const gh::Handle shared = heights.prepare_and_wait(area_request({"fine"}, WEST, 2));
    std::vector<std::string> failures(4);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            gh::Request r = area_request({"fine", "coarse"}, WEST, 1 + t % 2);
            r.reference = gh::Reference::ellipsoid;
            const gh::Handle own = heights.prepare_and_wait(r);
            if (!heights.report(own).ok) {
                failures[t] = "prepare: " + heights.report(own).error;
                return;
            }
            const std::vector<double> lon = {-150.0, -100.0, -30.0};
            const std::vector<double> lat = {60.0, 10.0, -30.0};
            std::vector<double> out(3);
            std::vector<double> geoid(3);
            heights.geoid_height(lon, lat, geoid);
            for (int i = 0; i < 200; ++i) {
                heights.sample(shared, lon, lat, out);
                for (std::size_t k = 0; k < 3; ++k) {
                    if (std::abs(out[k] - fine_at(2, lon[k], lat[k])) > 1e-9) {
                        failures[t] = "shared sample " + std::to_string(k);
                    }
                }
                heights.sample(own, lon, lat, out);
                for (std::size_t k = 0; k < 3; ++k) {
                    const int z = 1 + t % 2;
                    if (std::abs(out[k] - fine_at(z, lon[k], lat[k]) - geoid[k]) > 1e-9) {
                        failures[t] = "own sample " + std::to_string(k);
                    }
                }
            }
            heights.release(own);
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    for (const std::string& failure : failures) {
        INFO(failure);
        CHECK(failure.empty());
    }
}
#endif

// ----------------------------------------------------------------- the height store

namespace {

namespace gtr = mapglobe::globe_terrain;
namespace gs = mapglobe::globe_scene;

/// The surface's tile (z, x, y): two tiles of 180 degrees at z 0.
gtr::TileArea surface_tile(int z, int x, int y) {
    const double size = 180.0 / (1 << z);
    return {z, x, y, -180.0 + x * size, 90.0 - (y + 1) * size, -180.0 + (x + 1) * size,
            90.0 - y * size};
}

bool near(double a, double b) {
    return std::abs(a - b) < 1e-9;
}

gh::HeightSource web_source() {
    return gh::parse_height_source("web", geo_entry(2, R"(
        "encoding": "terrarium", "url_template": "https://example.invalid/web/{z}/{x}/{y}.png")"));
}

} // namespace

TEST_CASE("height store: without a layer the ground is the ellipsoid") {
    gtr::HeightStore store;
    CHECK(store.ground_height(10.0, 60.0) == 0.0);
    CHECK(store.max_height() == 0.0);
    const std::array tiles = {surface_tile(2, 1, 1)};
    store.update(tiles, 1, 0.0);
    CHECK(store.tile_count() == 0);
    CHECK(store.revision() == 0);
    // A mesh of 32 cells along 45 degrees asks for 45 / 32 degrees of the meridian
    CHECK(gtr::tile_detail_m(surface_tile(2, 1, 1)) ==
          doctest::Approx(45.0 / 32.0 * PI / 180.0 * 6378137.0));
}

TEST_CASE("height store: the tiles drawn are prepared, and the ground is the finest ready") {
    TempDir dir("height_store");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gtr::HeightStore store;
    store.set_layer(layer, &host);
    CHECK(store.revision() == 1);
    const double lon = -112.5;
    const double lat = 11.25;
    const double geoid = world.geoid->height(lon, lat);
    CHECK(near(store.ground_height(lon, lat), geoid)); // sea level until heights arrive

    // The western hemisphere (z 0) and a tile in it (z 2): each mesh's detail gives the
    // fine source's finest level, 2
    const std::array tiles = {surface_tile(2, 1, 1), surface_tile(0, 0, 0)};
    store.update(tiles, 1, 100.0);
    CHECK(store.tile_count() == 2);
    CHECK(store.loading() == 2);
    CHECK(store.ready_count() == 0);
    host.pump();
    CHECK(store.loading() == 0);
    CHECK(store.ready_count() == 2);
    CHECK(store.revision() == 3);
    CHECK(host.redraws == 2);
    CHECK(near(store.ground_height(lon, lat), 2097.25 + geoid)); // as the layer samples it
    const auto bounds = store.tile_bounds(2, 1, 1);
    REQUIRE(bounds);
    CHECK((*bounds)[0] <= store.ground_height(lon, lat));
    CHECK((*bounds)[1] >= store.ground_height(lon, lat));
    CHECK(store.max_height() >= (*bounds)[1]);
    CHECK_FALSE(store.tile_bounds(3, 0, 0));
    // Outside the z 2 tile the z 0 one answers; in the eastern hemisphere, sea level
    const auto [west_lon, west_lat] = centre(2, 1, 3);
    CHECK(near(store.ground_height(west_lon, west_lat),
               fine_height(2, 1, 3) + world.geoid->height(west_lon, west_lat)));
    CHECK(near(store.ground_height(60.0, 10.0), world.geoid->height(60.0, 10.0)));
    // Drawn again: nothing is prepared again
    store.update(tiles, 2, 101.0);
    CHECK(store.loading() == 0);
    // The sea's floor: prepared anew
    store.set_sea(gh::Sea::floor);
    CHECK(store.tile_count() == 0);
    // No layer: the ellipsoid again
    store.set_layer(nullptr, nullptr);
    CHECK(store.ground_height(lon, lat) == 0.0);
    CHECK(store.max_height() == 0.0);
}

TEST_CASE("height store: missing heights asked for again, so many at a time, old tiles let go") {
    TempDir dir("height_store_more");
    const World world = make_world(dir);
    CountingHost host; // no downloads until asked
    auto layer = std::make_shared<gh::Heights>(host, std::vector{web_source()}, world.root,
                                               world.geoid);
    gtr::HeightStore store;
    store.set_layer(layer, &host);
    store.set_download(false);
    const double lon = -112.5;
    const double lat = 11.25;
    const double geoid = world.geoid->height(lon, lat);
    const std::array tiles = {surface_tile(2, 1, 1)};
    store.update(tiles, 1, 0.0);
    host.pump();
    CHECK(store.ready_count() == 1); // prepared, with its heights missing: sea level
    CHECK(host.fetches == 0);
    CHECK(near(store.ground_height(lon, lat), geoid));
    store.update(tiles, 2, gtr::RETRY_SECONDS - 1.0);
    CHECK(store.loading() == 0); // not before RETRY_SECONDS
    store.update(tiles, 3, gtr::RETRY_SECONDS + 1.0);
    CHECK(store.loading() == 1);
    host.pump();
    CHECK(host.fetches == 0); // offline still
    // Downloads on: prepared again at once, and better heights come
    host.downloads = true;
    store.set_download(true);
    const int revision = store.revision();
    store.update(tiles, 4, gtr::RETRY_SECONDS + 2.0);
    CHECK(store.loading() == 1);
    host.pump();
    CHECK(host.fetches > 0);
    CHECK(store.revision() == revision + 1);
    CHECK(near(store.ground_height(lon, lat), 2097.25 + geoid));
    store.update(tiles, 5, 1000.0);
    CHECK(store.loading() == 0); // it has all its heights: never again

    // STARTS_PER_FRAME at a time, and the least recently drawn beyond MAX_TILES go
    std::vector<gtr::TileArea> many;
    for (int x = 0; x < 600; ++x) {
        many.push_back(surface_tile(12, x, 1000));
    }
    store.update(many, 6, 1001.0);
    CHECK(store.loading() == 600); // 64 under way, the rest waiting to start
    CHECK(store.tile_count() == 600); // 601, and the one not drawn now went
    CHECK_FALSE(store.tile_bounds(2, 1, 1));
    host.pump();
    CHECK(store.ready_count() == gtr::STARTS_PER_FRAME);
    CHECK(store.loading() == 600 - gtr::STARTS_PER_FRAME);
    store.update(tiles, 7, 1002.0);
    CHECK(store.tile_count() == static_cast<int>(gtr::MAX_TILES));
    CHECK(store.loading() == 1); // tile 2/1/1 again
}

TEST_CASE("height store: the scene tells it the tiles it draws") {
    TempDir dir("height_store_scene");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.camera.lon = -112.5;
    scene.camera.lat = 11.25;
    gd::RecordingDevice device;
    scene.render(device);
    CHECK(scene.heights.tile_count() == 0); // no layer: the ellipsoid, as before
    CHECK(scene.heights.ground_height(-112.5, 11.25) == 0.0);
    scene.heights.set_layer(layer, &host);
    scene.render(device);
    CHECK(scene.heights.tile_count() > 0);
    CHECK(scene.heights.loading() > 0);
    host.pump();
    CHECK(scene.heights.ready_count() > 0);
    CHECK(host.redraws > 0);
    CHECK(near(scene.heights.ground_height(-112.5, 11.25),
               2097.25 + world.geoid->height(-112.5, 11.25)));
    // Once the heights show how high the ground is, tiles beyond the sea-level horizon whose
    // ground may rise into view are drawn too, and prepared in turn
    scene.render(device);
    for (int k = 0; k < 5 && scene.heights.loading() > 0; ++k) {
        host.pump();
        scene.render(device);
    }
    CHECK(scene.heights.loading() == 0);
    // Tile downloads off reach the heights too: nothing to download here, so only the flag
    scene.set_download_enabled(false);
    scene.render(device);
    CHECK(host.fetches == 0);
}

// ----------------------------------------------------------------- terrain meshes

namespace {

namespace gm = mapglobe::globe_math;
namespace gcam = mapglobe::globe_camera;
using mapglobe::Vec3;

std::vector<float> floats_of(const std::vector<std::uint8_t>& bytes) {
    std::vector<float> out(bytes.size() / 4);
    std::memcpy(out.data(), bytes.data(), out.size() * 4);
    return out;
}

/// f(lon, lat) at a tile's mesh_ring points, row by row.
template <typename F>
std::vector<double> ring_heights(const gtr::TileArea& t, F f) {
    const auto [lons, lats] = gt::mesh_ring(t.west, t.east, t.south, t.north, gt::GRID);
    std::vector<double> out;
    for (const double lat : lats) {
        for (const double lon : lons) {
            out.push_back(f(lon, lat));
        }
    }
    return out;
}

Vec3 vertex_position(const gt::TileMesh& mesh, std::size_t i) {
    return mesh.centre + Vec3{mesh.vertices[9 * i], mesh.vertices[9 * i + 1], mesh.vertices[9 * i + 2]};
}
Vec3 vertex_normal(const gt::TileMesh& mesh, std::size_t i) {
    return {mesh.vertices[9 * i + 3], mesh.vertices[9 * i + 4], mesh.vertices[9 * i + 5]};
}
Vec3 east_unit(double lon) {
    const double l = lon * PI / 180.0;
    return {-std::sin(l), std::cos(l), 0.0};
}
Vec3 north_unit(double lon, double lat) {
    const double l = lon * PI / 180.0;
    const double b = lat * PI / 180.0;
    return {-std::sin(b) * std::cos(l), -std::sin(b) * std::sin(l), std::cos(b)};
}
double angle(Vec3 a, Vec3 b) {
    return std::atan2(norm(cross(a, b)), dot(a, b));
}

} // namespace

TEST_CASE("terrain meshes: vertices on the ground, normals from it, skirts straight down") {
    constexpr int N = gt::GRID;
    const gtr::TileArea t = surface_tile(7, 135, 21); // 1.4 degrees near 10E 60N
    const std::vector<double> lons = gt::linspace(t.west, t.east, N);
    const std::vector<double> lats = gt::linspace(t.north, t.south, N);
    const double base = 50.0;

    SUBCASE("level ground: the vertices at its height, the ellipsoid's normals") {
        const gt::TileMesh mesh = gt::build_terrain_mesh(
            t.west, t.east, t.south, t.north, N, ring_heights(t, [](double, double) { return 1000.0; }), base);
        REQUIRE(mesh.count() == static_cast<std::size_t>(N * N + 4 * N));
        CHECK(mesh.lowest == 1000.0);
        CHECK(mesh.highest == 1000.0);
        CHECK(mesh.skirt == base);
        double worst_position = 0.0;
        double worst_normal = 0.0;
        for (int r = 0; r < N; ++r) {
            for (int c = 0; c < N; ++c) {
                const auto i = static_cast<std::size_t>(r * N + c);
                const Vec3 p = gm::geodetic_to_ecef_scalar(lons[c], lats[r], 1000.0);
                CHECK(norm(mesh.points[i] - p) == 0.0);
                worst_position = std::max(worst_position, norm(vertex_position(mesh, i) - p));
                worst_normal = std::max(worst_normal, angle(vertex_normal(mesh, i),
                                                            gm::surface_normal(lons[c], lats[r])));
            }
        }
        CHECK(worst_position < 0.05); // float32, relative to the centre
        CHECK(worst_normal < 1e-5);
        // The north edge's skirt: straight down by the skirt depth
        for (int k = 0; k < N; ++k) {
            const Vec3 up = gm::surface_normal(lons[k], lats[0]);
            const Vec3 expected = gm::geodetic_to_ecef_scalar(lons[k], lats[0], 1000.0) - up * base;
            CHECK(norm(vertex_position(mesh, static_cast<std::size_t>(N * N + k)) - expected) < 0.05);
        }
        // Its texture coordinates a hair inside the tile, the top's on the edge
        const std::size_t corner = N * N; // the north-west corner's skirt vertex
        CHECK(mesh.vertices[6] == 0.0f);
        CHECK(mesh.vertices[7] == 0.0f);
        CHECK(mesh.vertices[9 * corner + 6] == static_cast<float>(gt::SKIRT_INSET));
        CHECK(mesh.vertices[9 * corner + 7] == static_cast<float>(gt::SKIRT_INSET));
        CHECK(mesh.vertices[9 * corner + 8] == static_cast<float>(gt::SKIRT_INSET));
    }

    SUBCASE("a slope rising eastwards: normals lean west by its angle; skirts by its range") {
        constexpr double RISE = 20000.0; // metres a degree of longitude
        const auto slope = [&](double lon, double) { return 1000.0 + RISE * (lon - t.west); };
        const gt::TileMesh mesh =
            gt::build_terrain_mesh(t.west, t.east, t.south, t.north, N, ring_heights(t, slope), base);
        CHECK(mesh.lowest == 1000.0);
        CHECK(mesh.highest == doctest::Approx(1000.0 + RISE * (t.east - t.west)));
        CHECK(mesh.skirt == doctest::Approx(base + RISE * (t.east - t.west)));
        for (int r = 0; r < N; r += 8) {
            for (int c = 0; c < N; c += 8) {
                const double h = slope(lons[c], lats[r]);
                // Metres east per degree at that height and latitude
                const double d = 1e-4;
                const double metres = norm(gm::geodetic_to_ecef_scalar(lons[c] + d, lats[r], h) -
                                           gm::geodetic_to_ecef_scalar(lons[c] - d, lats[r], h)) /
                                      (2.0 * d);
                const double s = RISE / metres;
                const Vec3 normal = vertex_normal(mesh, static_cast<std::size_t>(r * N + c));
                CHECK(dot(normal, east_unit(lons[c])) == doctest::Approx(-s / std::sqrt(1.0 + s * s)).epsilon(1e-4));
                CHECK(std::abs(dot(normal, north_unit(lons[c], lats[r]))) < 1e-4);
            }
        }
    }

    SUBCASE("neighbours agree at their edge; at the pole the ellipsoid's normal") {
        const auto hills = [](double lon, double lat) {
            return 1000.0 + 3000.0 * std::sin(lon * 7.0 * PI / 180.0) * std::cos(lat * 5.0 * PI / 180.0);
        };
        const gtr::TileArea right = surface_tile(7, 136, 21);
        const gt::TileMesh a = gt::build_terrain_mesh(t.west, t.east, t.south, t.north, N, ring_heights(t, hills), base);
        const gt::TileMesh b = gt::build_terrain_mesh(right.west, right.east, right.south, right.north, N,
                                                      ring_heights(right, hills), base);
        for (int r = 0; r < N; ++r) {
            const auto ia = static_cast<std::size_t>(r * N + N - 1); // a's east edge
            const auto ib = static_cast<std::size_t>(r * N);         // b's west edge
            CHECK(norm(a.points[ia] - b.points[ib]) == 0.0);
            CHECK(angle(vertex_normal(a, ia), vertex_normal(b, ib)) < 1e-6);
        }
        const gtr::TileArea polar = surface_tile(7, 135, 0);
        REQUIRE(polar.north == 90.0);
        const gt::TileMesh p = gt::build_terrain_mesh(polar.west, polar.east, polar.south, polar.north, N,
                                                      ring_heights(polar, hills), base);
        for (int c = 0; c < N; ++c) {
            CHECK(vertex_normal(p, static_cast<std::size_t>(c)).z > 1.0 - 1e-7);
        }
        for (std::size_t i = 0; i < p.count(); ++i) {
            const Vec3 normal = vertex_normal(p, i);
            CHECK(std::isfinite(normal.x));
            CHECK(norm(normal) == doctest::Approx(1.0).epsilon(1e-6));
        }
    }
}

TEST_CASE("terrain meshes: bounds between two heights; the horizon and the distance see them") {
    gcam::GlobeCamera camera;
    camera.lon = 10.0;
    camera.lat = 0.0;
    camera.height = 100.0;
    camera.tilt = 80.0;
    camera.heading = 90.0;
    const gt::SelectionContext ctx(camera, 1.0, 1e7);
    // A tile about 300 km east: beyond the horizon of a camera 100 m up (36 km), but not
    // when it holds a peak of 8000 m (whose own horizon is 319 km away)
    gt::SurfaceTile tile(9, 548, 256, nullptr);
    tile.compute_bounds();
    CHECK(tile.lowest == 0.0);
    CHECK(tile.highest == 0.0);
    CHECK(ctx.occluded(tile));
    tile.compute_bounds(0.0, 8000.0);
    CHECK_FALSE(ctx.occluded(tile));
    CHECK(tile.lowest == 0.0);
    CHECK(tile.highest == 8000.0);
    // The sphere holds the tile's ground at both heights
    const Vec3 c{tile.cx, tile.cy, tile.cz};
    for (const double h : {0.0, 4000.0, 8000.0}) {
        for (const double lon : {tile.west, (tile.west + tile.east) / 2, tile.east}) {
            for (const double lat : {tile.south, tile.north}) {
                CHECK(norm(gm::geodetic_to_ecef_scalar(lon, lat, h) - c) <= tile.radius);
            }
        }
    }
    // Above a plateau: the distance is to the ground's highest, not to the ellipsoid
    camera.lon = 12.8;
    camera.lat = -0.1;
    camera.height = 3000.0;
    const gt::SelectionContext above(camera, 1.0, 1e7);
    tile.compute_bounds(2900.0, 2950.0);
    CHECK(above.distance_to(tile) == doctest::Approx(50.0).epsilon(1e-6));
    tile.compute_bounds();
    CHECK(above.distance_to(tile) == doctest::Approx(3000.0).epsilon(1e-6));
}

TEST_CASE("terrain meshes: a mesh is made again for finer or newer heights, never for coarser") {
    const gtr::TileSource had{1, 3, 4, 2, 10};
    CHECK(gtr::replaces({2, -1, 0, 0, 0}, had)); // another layer, or sea
    CHECK(gtr::replaces({1, 4, 8, 4, 11}, had)); // finer
    CHECK(gtr::replaces({1, 3, 4, 2, 12}, had)); // the same tile, prepared again
    CHECK_FALSE(gtr::replaces({1, 2, 2, 1, 13}, had)); // coarser: the finer was let go
    CHECK_FALSE(gtr::replaces({1, -1, 0, 0, 0}, had));
    CHECK_FALSE(gtr::replaces(had, had));
    // The prepared area: the tile and one mesh step around it, across 180 and to the pole
    const auto area = gtr::prepared_area(surface_tile(2, 0, 0)); // 180W..135W, 45N..90N
    CHECK(area[0] == doctest::Approx(180.0 - 45.0 / 32.0));
    CHECK(area[1] == doctest::Approx(45.0 - 45.0 / 32.0));
    CHECK(area[2] == doctest::Approx(-135.0 + 45.0 / 32.0));
    CHECK(area[3] == 90.0);
}

TEST_CASE("height store: what each surface tile is drawn with") {
    TempDir dir("height_store_sources");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gtr::HeightStore store;
    CHECK(store.min_height() == 0.0);
    CHECK(store.finest_detail_m() == 0.0);
    store.set_layer(layer, &host);
    const int g = store.generation();
    // The fine source's finest pixel: 11.25 degrees
    CHECK(store.finest_detail_m() == doctest::Approx(11.25 * PI / 180.0 * 6378137.0));
    CHECK(store.source(2, 1, 1) == gtr::TileSource{g});
    CHECK(store.min_height() == gtr::GEOID_LOWEST);
    CHECK(store.max_height() == gtr::GEOID_HIGHEST);
    const std::array tiles = {surface_tile(2, 1, 1), surface_tile(0, 0, 0)};
    store.update(tiles, 1, 0.0);
    host.pump();
    const gtr::TileSource own = store.source(2, 1, 1);
    CHECK(own.generation == g);
    CHECK(own.z == 2);
    CHECK(own.x == 1);
    CHECK(own.y == 1);
    CHECK(own.stamp > 0);
    CHECK(store.source(4, 5, 6) == own); // a tile in it
    const gtr::TileSource west = store.source(2, 2, 2);
    CHECK(west.z == 0);
    CHECK(west.stamp != own.stamp);
    const gtr::TileSource east = store.source(2, 5, 1);
    CHECK(east == gtr::TileSource{g});

    // Samples around the tile, one mesh step beyond it, as the ground's answer there
    const gtr::TileArea t = surface_tile(2, 1, 1);
    const auto [ring_lon, ring_lat] = gt::mesh_ring(t.west, t.east, t.south, t.north, gt::GRID);
    std::vector<double> lons;
    std::vector<double> lats;
    for (const double lat : ring_lat) {
        for (const double lon : ring_lon) {
            lons.push_back(lon);
            lats.push_back(lat);
        }
    }
    std::vector<double> ground(lons.size());
    store.sample(own, lons, lats, ground);
    std::vector<double> sea(lons.size());
    store.sample(east, lons, lats, sea);
    double lowest = ground[0];
    double highest = ground[0];
    for (std::size_t i = 0; i < lons.size(); ++i) {
        CHECK(near(ground[i], store.ground_height(lons[i], lats[i])));
        CHECK(near(sea[i], world.geoid->height(lons[i], lats[i])));
        lowest = std::min(lowest, ground[i]);
        highest = std::max(highest, ground[i]);
    }
    // Bounds without sampling hold them, with sea level's range
    const std::array<double, 2> b = store.bounds(own, {t.west, t.south, t.east, t.north});
    CHECK(b[0] <= gtr::GEOID_LOWEST);
    CHECK(b[1] >= highest);
    CHECK(store.bounds(east, {t.west, t.south, t.east, t.north}) ==
          std::array<double, 2>{gtr::GEOID_LOWEST, gtr::GEOID_HIGHEST});
    CHECK(store.max_height() >= highest);

    // The same layer again changes nothing; the sea does
    store.set_layer(layer, &host);
    CHECK(store.generation() == g);
    CHECK(store.source(2, 1, 1) == own);
    store.set_sea(gh::Sea::floor);
    CHECK(store.generation() == g + 1);
    CHECK(store.source(2, 1, 1) == gtr::TileSource{g + 1});
    store.set_layer(nullptr, nullptr);
    CHECK(store.generation() == g + 2);
    CHECK(store.min_height() == 0.0);
    CHECK(store.max_height() == 0.0);
}

TEST_CASE("terrain meshes: the surface follows the heights, and back to the ellipsoid exactly") {
    TempDir dir("terrain_meshes");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.camera.lon = -112.5;
    scene.camera.lat = 11.25;
    gd::RecordingDevice device;
    scene.render(device);
    using Key = std::tuple<int, int, int>;
    const auto drawn = [&] {
        long long last = 0;
        for (const gt::SurfaceTile* t : scene.surface.meshed) {
            last = std::max(last, t->last_frame);
        }
        std::vector<gt::SurfaceTile*> out;
        for (gt::SurfaceTile* t : scene.surface.meshed) {
            if (t->last_frame == last) {
                out.push_back(t);
            }
        }
        return out;
    };
    std::map<Key, std::vector<std::uint8_t>> flat;
    for (const gt::SurfaceTile* t : drawn()) {
        flat[{t->z, t->x, t->y}] = device.buffers.at(t->mesh).second;
    }
    REQUIRE(flat.size() > 4);

    // Terrain on: sea level at once (the small geoid's 490 to 530 m), the heights later
    scene.heights.set_layer(layer, &host);
    scene.render(device);
    CHECK(scene.surface.last_mesh_builds == scene.surface.last_tile_count);
    for (const gt::SurfaceTile* t : drawn()) {
        CHECK(t->lowest >= 480.0);
        CHECK(t->highest <= 540.0);
    }
    host.pump();
    scene.render(device);
    CHECK(scene.surface.last_mesh_builds > 0);
    int checked = 0;
    for (const gt::SurfaceTile* t : drawn()) {
        const gtr::TileSource source = scene.heights.source(t->z, t->x, t->y);
        CHECK(source == t->heights);
        CHECK_FALSE(t->mesh_stale);
        // Each vertex at the height the store gives it, and inside the tile's bounds
        const std::vector<float> f = floats_of(device.buffers.at(t->mesh).second);
        const std::vector<double> lons = gt::linspace(t->west, t->east, gt::GRID);
        const std::vector<double> lats = gt::linspace(t->north, t->south, gt::GRID);
        std::vector<double> lon_all;
        std::vector<double> lat_all;
        for (const double lat : lats) {
            for (const double lon : lons) {
                lon_all.push_back(lon);
                lat_all.push_back(lat);
            }
        }
        std::vector<double> expected(lon_all.size());
        scene.heights.sample(source, lon_all, lat_all, expected);
        const Vec3 c{t->cx, t->cy, t->cz};
        double worst = 0.0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const Vec3 p = *t->centre + Vec3{f[9 * i], f[9 * i + 1], f[9 * i + 2]};
            worst = std::max(worst, std::abs(gm::point_to_geodetic(p).height - expected[i]));
            CHECK(norm(p - c) <= t->radius + 1.0);
            CHECK(expected[i] >= t->lowest);
            CHECK(expected[i] <= t->highest);
        }
        CHECK(worst < 1.0); // float32 over thousands of kilometres
        if (source.z >= 0) {
            // (one without heights yet allows in its bounds for the highest ground drawn)
            CHECK(t->skirt >= t->highest - t->lowest);
        }
        checked += source.z >= 0 ? 1 : 0;
    }
    CHECK(checked > 0);
    // Nothing new: nothing made again
    scene.render(device);
    CHECK(scene.surface.last_mesh_builds == 0);

    // Terrain off: the meshes and bounds of the ellipsoid, to the bit
    scene.heights.set_layer(nullptr, nullptr);
    scene.render(device);
    CHECK(scene.surface.last_mesh_builds == scene.surface.last_tile_count);
    for (const gt::SurfaceTile* t : drawn()) {
        const auto found = flat.find({t->z, t->x, t->y});
        if (found != flat.end()) {
            CHECK(device.buffers.at(t->mesh).second == found->second);
        }
        gt::SurfaceTile fresh(t->z, t->x, t->y, nullptr);
        fresh.compute_bounds();
        CHECK(t->lowest == 0.0);
        CHECK(t->highest == 0.0);
        CHECK(t->cx == fresh.cx);
        CHECK(t->cy == fresh.cy);
        CHECK(t->cz == fresh.cz);
        CHECK(t->radius == fresh.radius);
        CHECK(t->horizon.has_value() == fresh.horizon.has_value());
        if (t->horizon && fresh.horizon) {
            CHECK(norm(*t->horizon - *fresh.horizon) == 0.0);
        }
    }
}

namespace {

namespace gc = mapglobe::globe_chunks;
namespace go = mapglobe::globe_objects;

/// The point lies on one of the grid's triangles (as build_indices makes them), within a
/// centimetre of its plane.
bool on_grid(const gt::TerrainGrid& g, Vec3 p) {
    const gm::Geodetic geo = gm::point_to_geodetic(p);
    const double lon = geo.lon + 360.0 * std::round((0.5 * (g.west + g.east) - geo.lon) / 360.0);
    const int c0 = std::clamp(static_cast<int>(std::floor(g.grid_x(lon))), 0, g.n - 2);
    const int r0 = std::clamp(static_cast<int>(std::floor(g.grid_y(geo.lat))), 0, g.n - 2);
    for (int r = std::max(0, r0 - 1); r <= std::min(g.n - 2, r0 + 1); ++r) {
        for (int c = std::max(0, c0 - 1); c <= std::min(g.n - 2, c0 + 1); ++c) {
            const auto i0 = static_cast<std::size_t>(r * g.n + c);
            const std::size_t i1 = i0 + 1;
            const std::size_t i2 = i0 + static_cast<std::size_t>(g.n);
            const std::size_t i3 = i2 + 1;
            for (const auto& [ia, ib, id] : {std::array{i0, i2, i1}, std::array{i1, i2, i3}}) {
                const Vec3 a = g.vertex(ia);
                const Vec3 e1 = g.vertex(ib) - a;
                const Vec3 e2 = g.vertex(id) - a;
                const Vec3 q = p - a;
                const double a11 = dot(e1, e1);
                const double a12 = dot(e1, e2);
                const double a22 = dot(e2, e2);
                const double det = a11 * a22 - a12 * a12;
                const double u = (dot(e1, q) * a22 - dot(e2, q) * a12) / det;
                const double v = (a11 * dot(e2, q) - a12 * dot(e1, q)) / det;
                if (u >= -1e-6 && v >= -1e-6 && u + v <= 1.0 + 1e-6 &&
                    norm(q - e1 * u - e2 * v) < 0.01) {
                    return true;
                }
            }
        }
    }
    return false;
}

/// Points from float32 high and low parts: `stride` floats each, from float `at`.
std::vector<Vec3> high_low_points(std::span<const float> f, std::size_t stride, std::size_t at = 0) {
    std::vector<Vec3> out;
    for (std::size_t i = at; i + 6 <= f.size(); i += stride) {
        out.push_back({static_cast<double>(f[i]) + static_cast<double>(f[i + 3]),
                       static_cast<double>(f[i + 1]) + static_cast<double>(f[i + 4]),
                       static_cast<double>(f[i + 2]) + static_cast<double>(f[i + 5])});
    }
    return out;
}

} // namespace

TEST_CASE("on terrain: points on the surface drawn, lines and fills draped on it, walls to the floor") {
    TempDir dir("terrain_drapes");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.camera.lon = -112.5;
    scene.camera.lat = 11.25;
    go::PointSetItem spots;
    spots.points = {{-115.0, 10.0, 0.0}, {-110.0, 12.0, 0.0}, {-112.0, 14.0, 0.0}};
    scene.add_object(spots, "spots");
    go::PointSetItem pins;
    pins.points = {{-113.0, 11.0, 30000.0}};
    pins.drop_lines = true;
    scene.add_object(pins, "pins");
    go::ShapeItem track;
    track.rings = {{{-118.0, 8.0, 0.0}, {-106.0, 15.0, 0.0}}};
    scene.add_object(track, "track");
    go::ShapeItem area;
    area.rings = {{{-116.0, 9.0, 0.0}, {-109.0, 9.0, 0.0}, {-109.0, 14.0, 0.0}, {-116.0, 14.0, 0.0}}};
    area.closed = true;
    area.fill_colour = "#8000c000";
    scene.add_object(area, "area");
    go::ShapeItem fence;
    fence.rings = {{{-117.0, 13.0, 20000.0}, {-108.0, 13.5, 20000.0}}};
    fence.extrude = true;
    scene.add_object(fence, "fence");
    gd::RecordingDevice device;

    // The objects' draws (not the surface's, the sky's or the overlays'): their buffers'
    // bytes and their rows
    using Draw = std::tuple<int, int, int, std::vector<std::uint8_t>, std::vector<std::uint8_t>,
                            std::vector<std::uint8_t>, std::vector<float>>;
    const auto object_draws = [&](const gd::Frame& frame) {
        const auto bytes = [&](int handle) {
            return handle == 0 ? std::vector<std::uint8_t>{} : device.buffers.at(handle).second;
        };
        std::vector<Draw> out;
        for (const gd::RenderPass& pass : frame.passes) {
            for (const gd::DepthSlice& slice : pass.slices) {
                for (std::size_t i = 0; i < slice.draws.size(); ++i) {
                    const gd::DrawCommand& d = slice.draws[i];
                    if (d.pipeline == gd::PIPELINE_SURFACE || d.pipeline == gd::PIPELINE_SKY ||
                        d.pipeline == gd::PIPELINE_STARS || d.pipeline == gd::PIPELINE_OVERLAY) {
                        continue;
                    }
                    const auto row = slice.draw_uniforms.begin() +
                                     static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                    out.emplace_back(d.pipeline, d.index_count, d.instance_count,
                                     bytes(d.vertex_buffer), bytes(d.index_buffer),
                                     bytes(d.instance_buffer),
                                     std::vector<float>(row, row + gd::DRAW_UNIFORM_FLOATS));
                }
            }
        }
        return out;
    };
    const auto spot_instances = [&] {
        std::vector<float> out;
        for (const auto& chunk : scene.points.find({"spots", "points", true})->chunks) {
            out.insert(out.end(), chunk->instances.begin(), chunk->instances.end());
        }
        return out;
    };
    scene.render(device);
    const std::vector<Draw> before = object_draws(scene.render(device));
    const std::vector<float> spots_before = spot_instances();
    CHECK(scene.ground_floor == 0.0);
    CHECK(before.size() > 4);

    // Terrain on
    scene.heights.set_layer(layer, &host);
    for (int k = 0; k < 50; ++k) {
        scene.render(device);
        host.pump();
        scene.render(device);
        if (scene.heights.loading() == 0 && !scene.ground_pending &&
            scene.surface.last_mesh_builds == 0) {
            break;
        }
    }
    REQUIRE_FALSE(scene.ground_pending);
    const gt::SurfaceTiles& surface = scene.surface;

    // The floor below the lowest ground, and what reaches it
    CHECK(scene.ground_floor <= gtr::GEOID_LOWEST - 10.0);
    CHECK(scene.ground_floor <= scene.heights.min_height() - 10.0);
    CHECK(scene.lines.find({"pins", "drop", true})->low == scene.ground_floor);
    CHECK(scene.meshes.find({"fence", "wall", true})->low == scene.ground_floor);

    // The points on the ground drawn
    const gc::ChunkedSet& spot_set = *scene.points.find({"spots", "points", true});
    int placed = 0;
    for (const auto& chunk : spot_set.chunks) {
        const std::vector<Vec3> at = mapglobe::globe_points::point_positions(chunk->instances);
        for (std::size_t k = 0; k < at.size(); ++k) {
            const auto& [lon, lat, alt] = spots.points[chunk->point_index[k]];
            const std::optional<gt::GroundPoint> ground = surface.drawn_ground(lon, lat);
            REQUIRE(ground.has_value());
            CHECK(norm(at[k] - ground->point) < 1e-3);
            CHECK(gm::point_to_geodetic(at[k]).height > 400.0);
            ++placed;
        }
    }
    CHECK(placed == 3);

    // The line's and the fill's drapes on the tiles' triangles; the fill's skirts on the
    // sides that may crack
    const std::uint64_t track_serial = scene.lines.find({"track", "line", true})->serial;
    const std::uint64_t fill_serial = scene.meshes.find({"area", "fill", true})->serial;
    int line_pieces = 0;
    int fill_vertices = 0;
    for (std::size_t i = 0; i < surface.drawn.size(); ++i) {
        const gt::SurfaceTile& tile = *surface.drawn[i];
        REQUIRE(tile.grid != nullptr);
        for (const gt::Drape& drape : tile.drapes) {
            CHECK(drape.grid_version == tile.grid->version);
            if (drape.count == 0) {
                continue;
            }
            if (drape.set == track_serial) {
                const std::vector<float> rows = floats_of(device.buffers.at(drape.buffer).second);
                for (std::size_t r = 0; r < rows.size(); r += gd::LINE_INSTANCE_FLOATS) {
                    if (rows[r] >= 1e30f) {
                        continue; // a blank row or a seam
                    }
                    const std::span<const float> row(rows.data() + r, gd::LINE_INSTANCE_FLOATS);
                    for (const Vec3& p : high_low_points(row.first(12), 6)) { // start, end
                        CHECK(on_grid(*tile.grid, p));
                        ++line_pieces;
                    }
                }
            }
            if (drape.set == fill_serial) {
                const std::vector<float> vertices =
                    floats_of(device.buffers.at(drape.buffer).second);
                const std::vector<Vec3> points =
                    high_low_points(vertices, gd::MESH_VERTEX_BYTES / 4);
                const std::vector<std::uint8_t>& index_bytes =
                    device.buffers.at(drape.index_buffer).second;
                std::vector<std::uint32_t> indices(index_bytes.size() / 4);
                std::memcpy(indices.data(), index_bytes.data(), index_bytes.size());
                CHECK(static_cast<int>(indices.size()) == drape.count);
                for (const std::uint32_t k : indices) {
                    CHECK(on_grid(*tile.grid, points.at(k)));
                    ++fill_vertices;
                }
                CHECK(drape.sides == surface.drawn_cracks[i]);
                CHECK((drape.skirt_count > 0) == (drape.skirt_buffer != 0));
            }
        }
    }
    CHECK(line_pieces > 10);
    CHECK(fill_vertices > 100);

    // Where no side may crack, the tile's edge meets the surface drawn beyond it
    int sides_matched = 0;
    double worst_gap = 0.0;
    for (std::size_t i = 0; i < surface.drawn.size(); ++i) {
        const gt::SurfaceTile& tile = *surface.drawn[i];
        const gt::TerrainGrid& g = *tile.grid;
        const int n = g.n;
        for (int side = 0; side < 4; ++side) {
            if ((surface.drawn_cracks[i] >> side) & 1) {
                continue;
            }
            const bool across = side == gt::SIDE_NORTH || side == gt::SIDE_SOUTH;
            for (int k = 0; k < n; ++k) {
                const int c = side == gt::SIDE_WEST ? 0 : side == gt::SIDE_EAST ? n - 1 : k;
                const int r = side == gt::SIDE_NORTH ? 0 : side == gt::SIDE_SOUTH ? n - 1 : k;
                const double lon = tile.west + c * (tile.east - tile.west) / (n - 1);
                const double lat = tile.north - r * (tile.north - tile.south) / (n - 1);
                const double step = 1e-6 * (tile.east - tile.west);
                const gt::SurfaceTile* other = surface.drawn_at(
                    across ? lon : lon + (side == gt::SIDE_WEST ? -step : step),
                    across ? lat + (side == gt::SIDE_NORTH ? step : -step) : lat);
                if (other == nullptr || other == &tile) {
                    continue;
                }
                REQUIRE(other->grid != nullptr);
                const gt::TerrainGrid& o = *other->grid;
                const double o_lon = lon + 360.0 * std::round((0.5 * (o.west + o.east) - lon) / 360.0);
                const Vec3 there = o.at(o.grid_x(o_lon), o.grid_y(lat)).point;
                const double gap = norm(g.vertex(static_cast<std::size_t>(r * n + c)) - there);
                worst_gap = std::max(worst_gap, gap);
                ++sides_matched;
            }
        }
    }
    CHECK(sides_matched > 0);
    CHECK(worst_gap < 1.0); // two meshes' float32 offsets

    // Terrain off: the objects drawn as before, to the bit
    scene.heights.set_layer(nullptr, nullptr);
    scene.render(device);
    CHECK(scene.ground_floor == 0.0);
    CHECK_FALSE(scene.ground_pending);
    CHECK(scene.lines.find({"pins", "drop", true})->low == 0.0);
    CHECK(spot_instances() == spots_before);
    CHECK(object_draws(scene.render(device)) == before);
}

TEST_CASE("terrain meshes: tiles split until their meshes are as fine as the heights") {
    const gh::HeightSource aws = gh::parse_height_source("aws", R"({"projection": "EPSG:3857",
        "top_left": [-)" + M + ", " + M + R"(], "resolution_z0": 156543.03392804097,
        "matrix_size_z0": [1, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 15,
        "format": "png", "encoding": "terrarium"})");
    FileHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{aws}, "", nullptr);
    gtr::HeightStore store;
    gt::SurfaceTiles surface; // no imagery: nothing of it to show more sharply
    surface.heights = &store;
    gcam::GlobeCamera camera;
    camera.lon = 10.7;
    camera.lat = 59.9;
    camera.height = 2.0;
    const gt::SelectionContext ctx(camera, 0.1, 1e6);
    const auto tile_at = [&](int z) {
        const double size = 180.0 / (1 << z);
        const int x = static_cast<int>(std::floor((camera.lon + 180.0) / size));
        const int y = static_cast<int>(std::floor((90.0 - camera.lat) / size));
        auto tile = std::make_unique<gt::SurfaceTile>(z, x, y, nullptr);
        tile->compute_bounds();
        tile->distance = ctx.distance_to(*tile);
        return tile;
    };
    const auto z12 = tile_at(12);
    const auto z16 = tile_at(16);
    const auto z18 = tile_at(18);
    CHECK_FALSE(surface.should_refine(*z12, ctx));
    store.set_layer(layer, &host);
    CHECK(store.finest_detail_m() == doctest::Approx(156543.03392804097 / 32768.0));
    CHECK(surface.should_refine(*z12, ctx));
    CHECK(surface.should_refine(*z16, ctx));       // a mesh step of 9.6 m
    CHECK_FALSE(surface.should_refine(*z18, ctx)); // 2.4 m: finer than the heights' 4.8 m
}

// ----------------------------------------------------------------- altitude modes, and
// the cursor, the camera and picking on terrain

namespace {

namespace gl = mapglobe::globe_lines;
namespace gmesh = mapglobe::globe_meshes;
namespace gpts = mapglobe::globe_points;
namespace gpick = mapglobe::globe_picking;

/// A host whose clock stands still until the test moves it on.
class ClockHost : public CountingHost {
public:
    double clock = 1000.0;
    double now() override { return clock; }
};

template <class Set>
std::shared_ptr<const Set> part_of(const std::vector<go::Part>& parts, const std::string& role) {
    for (const go::Part& p : parts) {
        if (p.set->set_id.second == role) {
            return std::static_pointer_cast<const Set>(p.set);
        }
    }
    FAIL("no part " << role);
    return nullptr;
}

/// The scene's frames until the terrain under its view is loaded and draped.
void load_terrain(gs::GlobeScene& scene, CountingHost& host, gd::RecordingDevice& device) {
    for (int k = 0; k < 50; ++k) {
        scene.render(device);
        host.pump();
        scene.render(device);
        if (scene.heights.loading() == 0 && !scene.ground_pending &&
            scene.surface.last_mesh_builds == 0) {
            break;
        }
    }
    REQUIRE_FALSE(scene.ground_pending);
}

/// Every triangle of every terrain mesh drawn: the cells' two triangles.
struct Triangles {
    std::vector<Vec3> a;
    std::vector<Vec3> b;
    std::vector<Vec3> c;
};
Triangles drawn_triangles(const gt::SurfaceTiles& surface) {
    Triangles out;
    for (const gt::SurfaceTile* tile : surface.drawn) {
        REQUIRE(tile->grid != nullptr);
        const gt::TerrainGrid& g = *tile->grid;
        const auto n = static_cast<std::size_t>(g.n);
        for (std::size_t r = 0; r + 1 < n; ++r) {
            for (std::size_t c = 0; c + 1 < n; ++c) {
                const std::size_t i0 = r * n + c;
                for (const auto& [ia, ib, ic] :
                     {std::array{i0, i0 + n, i0 + 1}, std::array{i0 + 1, i0 + n, i0 + n + 1}}) {
                    out.a.push_back(g.vertex(ia));
                    out.b.push_back(g.vertex(ib));
                    out.c.push_back(g.vertex(ic));
                }
            }
        }
    }
    return out;
}

/// The distance from p to the segment ab.
double segment_distance(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const double t = std::clamp(dot(p - a, ab) / dot(ab, ab), 0.0, 1.0);
    return norm(p - (a + ab * t));
}

/// The distance from p to the triangle abc: to its plane where p is over it, else to its
/// nearest edge.
double triangle_distance(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 normal = gm::normalize(cross(b - a, c - a));
    const double height = dot(p - a, normal);
    const Vec3 q = p - normal * height;
    const bool inside = dot(cross(b - a, q - a), normal) >= 0.0 &&
                        dot(cross(c - b, q - b), normal) >= 0.0 &&
                        dot(cross(a - c, q - c), normal) >= 0.0;
    if (inside) {
        return std::abs(height);
    }
    return std::min({segment_distance(p, a, b), segment_distance(p, b, c), segment_distance(p, c, a)});
}

} // namespace

TEST_CASE("altitude modes: what an item's heights count from, and without terrain the ellipsoid") {
    go::PointSetItem flat;
    flat.points = {{1.0, 2.0, 0.0}, {3.0, 4.0, 0.0}};
    CHECK(go::altitude_mode_of(flat) == "ground");
    go::PointSetItem high;
    high.points = {{1.0, 2.0, 0.0}, {3.0, 4.0, 100.0}};
    CHECK(go::altitude_mode_of(high) == "msl");
    high.altitude_mode = "ellipsoid";
    CHECK(go::altitude_mode_of(high) == "ellipsoid");
    go::LabelItem label;
    label.altitude_mode = "relative";
    CHECK(go::altitude_mode_of(label) == "ground"); // 0 above the ground is on it
    label.alt = 5.0;
    CHECK(go::altitude_mode_of(label) == "relative");
    CHECK(go::follows_ground(label));
    CHECK_FALSE(go::follows_sea(label));
    go::MeshItem mesh;
    mesh.points = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}};
    mesh.triangles = {{0, 1, 2}};
    CHECK(go::altitude_mode_of(mesh) == "ground");
    CHECK(go::follows_ground(mesh)); // stands on the ground under its centre
    mesh.altitude_mode = "relative";
    CHECK(go::altitude_mode_of(mesh) == "relative"); // a mesh keeps its shape
    mesh.altitude_mode = "msl";
    CHECK(go::follows_sea(mesh));
    CHECK_FALSE(go::follows_ground(mesh));

    // A prism from the ground: its top above sea level, or as said
    go::ShapeItem prism;
    prism.rings = {{{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}}};
    prism.closed = true;
    prism.top_altitude = 3000.0;
    CHECK(go::altitude_mode_of(prism) == "ground");
    CHECK(go::top_altitude_mode_of(prism) == "msl");
    CHECK(go::follows_sea(prism));
    prism.altitude_mode = "ground";
    CHECK(go::top_altitude_mode_of(prism) == "relative");
    CHECK(go::follows_ground(prism));
    prism.top_altitude_mode = "ellipsoid";
    CHECK(go::top_altitude_mode_of(prism) == "ellipsoid");
    CHECK_FALSE(go::follows_ground(prism));
    CHECK_FALSE(go::follows_sea(prism));

    // Unknown modes are refused
    label.altitude_mode = "sea";
    CHECK_THROWS_AS(go::validate(label), std::invalid_argument);
    prism.top_altitude_mode = "floor";
    CHECK_THROWS_AS(go::validate(prism), std::invalid_argument);

    // Without terrain the ground and the sea are the ellipsoid: every mode but "ground"
    // gives the heights as they are
    gtr::HeightStore no_terrain;
    go::ShapeItem line;
    line.rings = {{{10.0, 60.0, 500.0}, {11.0, 61.0, 800.0}}};
    line.altitude_mode = "ellipsoid";
    const std::vector<Vec3> as_given =
        part_of<gl::LineSet>(go::build_parts(line, "l"), "line")->points;
    for (const char* mode : {"auto", "msl", "relative"}) {
        line.altitude_mode = mode;
        const auto set = part_of<gl::LineSet>(go::build_parts(line, "l", 0.0, &no_terrain), "line");
        REQUIRE(set->points.size() == as_given.size());
        for (std::size_t i = 0; i < as_given.size(); ++i) {
            CHECK(norm(set->points[i] - as_given[i]) == 0.0);
        }
        CHECK_FALSE(set->ground);
    }
    line.altitude_mode = "ground";
    const auto on_ground = part_of<gl::LineSet>(go::build_parts(line, "l"), "line");
    CHECK(on_ground->ground);
    CHECK(on_ground->height == 0.0);
    mesh.altitude_mode = "ground";
    mesh.points[2][2] = 400.0;
    const auto part = part_of<gmesh::MeshPart>(go::build_parts(mesh, "m", 0.0, &no_terrain), "mesh");
    const std::vector<Vec3> at = part->mesh_chunk(0).positions();
    CHECK(gm::point_to_geodetic(at[2]).height == doctest::Approx(400.0).epsilon(1e-9));
}

TEST_CASE("altitude modes on terrain: msl above the geoid, relative above the ground") {
    TempDir dir("altitude_modes");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gtr::HeightStore store;
    store.set_layer(layer, &host);
    const std::array tiles = {surface_tile(2, 1, 1), surface_tile(0, 0, 0)};
    store.update(tiles, 1, 100.0);
    host.pump();
    REQUIRE(store.ready_count() == 2);

    // Many points at once as one at a time; sea level is the geoid
    const std::vector<double> lons = {-112.5, -100.0, -130.0, 60.0, -170.0};
    const std::vector<double> lats = {11.25, 30.0, 5.0, 10.0, -80.0};
    std::vector<double> ground(lons.size());
    std::vector<double> sea(lons.size());
    store.ground_heights(lons, lats, ground);
    store.sea_level(lons, lats, sea);
    for (std::size_t i = 0; i < lons.size(); ++i) {
        CHECK(ground[i] == store.ground_height(lons[i], lats[i]));
        CHECK(sea[i] == world.geoid->height(lons[i], lats[i]));
    }
    CHECK(ground[0] > 2000.0);

    // Points: each mode's heights
    go::PointSetItem points;
    for (std::size_t i = 0; i < lons.size(); ++i) {
        points.points.push_back({lons[i], lats[i], 100.0 * static_cast<double>(i + 1)});
    }
    const auto heights_of = [&](const char* mode) {
        points.altitude_mode = mode;
        return part_of<gpts::PointSet>(go::build_parts(points, "p", 0.0, &store), "points")->heights;
    };
    const std::vector<double> msl = heights_of("msl");
    const std::vector<double> relative = heights_of("relative");
    const std::vector<double> ellipsoid = heights_of("ellipsoid");
    const std::vector<double> on_ground = heights_of("ground");
    for (std::size_t i = 0; i < lons.size(); ++i) {
        const double alt = 100.0 * static_cast<double>(i + 1);
        CHECK(msl[i] == alt + sea[i]);
        CHECK(relative[i] == alt + ground[i]);
        CHECK(ellipsoid[i] == alt);
        CHECK(on_ground[i] == 0.0);
    }
    go::LabelItem label;
    label.lon = lons[0];
    label.lat = lats[0];
    label.alt = 50.0;
    label.altitude_mode = "relative";
    CHECK(part_of<gpts::PointSet>(go::build_parts(label, "t", 0.0, &store), "label")->heights[0] ==
          50.0 + ground[0]);

    // A line above the ground: cut finely, every point its height above the ground there
    go::ShapeItem line;
    line.rings = {{{-120.0, 10.0, 50.0}, {-105.0, 20.0, 50.0}}};
    const auto check_line = [&](const char* mode, std::size_t at_least) {
        line.altitude_mode = mode;
        const auto kept = part_of<gl::LineSet>(go::build_parts(line, "l", 0.0, &store), "line");
        const gl::LineSet& set = *kept;
        CHECK_FALSE(set.ground);
        CHECK(set.points.size() >= at_least);
        for (const Vec3& p : set.points) {
            const gm::Geodetic g = gm::point_to_geodetic(p);
            const double lon[1] = {g.lon};
            const double lat[1] = {g.lat};
            double base[1] = {0.0};
            if (std::string(mode) == "relative") {
                store.ground_heights(lon, lat, base);
            } else {
                store.sea_level(lon, lat, base);
            }
            // Lifted by at most the chords' sag
            CHECK(g.height - (50.0 + base[0]) >= -1e-6);
            CHECK(g.height - (50.0 + base[0]) <= set.lift + 1e-6);
        }
        CHECK(set.low <= 50.0 + *std::min_element(ground.begin(), ground.end()) + 1e6);
        return set.points.size();
    };
    const std::size_t fine = check_line("relative", 5000);
    const std::size_t coarse = check_line("msl", 10);
    CHECK(coarse * 20 < fine);

    // A fill above the ground, its prism's top above sea level
    go::ShapeItem area;
    area.rings = {{{-120.0, 5.0, 100.0}, {-110.0, 5.0, 100.0}, {-110.0, 15.0, 100.0}, {-120.0, 15.0, 100.0}}};
    area.closed = true;
    area.fill_colour = "#80ff0000";
    area.altitude_mode = "relative";
    area.top_altitude = 5000.0;
    area.top_altitude_mode = "msl";
    const std::vector<go::Part> parts = go::build_parts(area, "a", 0.0, &store);
    const gmesh::MeshPart& fill = *part_of<gmesh::MeshPart>(parts, "fill");
    const gmesh::MeshPart& top = *part_of<gmesh::MeshPart>(parts, "top");
    CHECK_FALSE(fill.ground);
    for (const auto& [part, mode, height] :
         {std::tuple{&fill, "relative", 100.0}, std::tuple{&top, "msl", 5000.0}}) {
        for (std::size_t c = 0; c < part->chunks.size(); ++c) {
            for (const Vec3& p : part->mesh_chunk(c).positions()) {
                const gm::Geodetic g = gm::point_to_geodetic(p);
                const double lon[1] = {g.lon};
                const double lat[1] = {g.lat};
                double base[1] = {0.0};
                if (std::string(mode) == "relative") {
                    store.ground_heights(lon, lat, base);
                } else {
                    store.sea_level(lon, lat, base);
                }
                CHECK(g.height - (height + base[0]) >= -1e-3); // float32 positions
                CHECK(g.height - (height + base[0]) < 20.0);   // the triangles' lift
            }
        }
    }

    // A mesh on the ground: its heights from the ground under its centre, one for all
    go::MeshItem mesh;
    mesh.points = {{-115.0, 10.0, 0.0}, {-110.0, 10.0, 0.0}, {-112.5, 14.0, 500.0}};
    mesh.triangles = {{0, 1, 2}};
    mesh.altitude_mode = "ground";
    const double zero[1] = {0.0};
    Vec3 sum;
    for (const Vec3& q : gm::geodetic_to_ecef(std::vector{-115.0, -110.0, -112.5},
                                              std::vector{10.0, 10.0, 14.0}, zero)) {
        sum = sum + q;
    }
    const gm::Geodetic centre_point = gm::point_to_geodetic(sum * (1.0 / 3.0));
    const double under = store.ground_height(centre_point.lon, centre_point.lat);
    const auto standing = part_of<gmesh::MeshPart>(go::build_parts(mesh, "m", 0.0, &store), "mesh");
    const std::vector<Vec3> at = standing->mesh_chunk(0).positions();
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(gm::point_to_geodetic(at[i]).height ==
              doctest::Approx(mesh.points[i][2] + under).epsilon(1e-6));
    }
}

TEST_CASE("on terrain: the ground under the cursor, the camera above it, picking on it") {
    TempDir dir("terrain_picking");
    const World world = make_world(dir);
    ClockHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gcam::GlobeCamera& camera = scene.camera;
    camera.lon = -112.5;
    camera.lat = 9.0;
    camera.height = 600000.0;
    camera.tilt = 40.0;
    go::PointSetItem spots;
    spots.points = {{-115.0, 10.0, 0.0}, {-110.0, 12.0, 0.0}};
    scene.add_object(spots, "spots");
    go::ShapeItem track;
    track.rings = {{{-118.0, 8.0, 0.0}, {-106.0, 15.0, 0.0}}};
    scene.add_object(track, "track");
    go::ShapeItem area;
    area.rings = {{{-116.0, 9.0, 0.0}, {-109.0, 9.0, 0.0}, {-109.0, 14.0, 0.0}, {-116.0, 14.0, 0.0}}};
    area.closed = true;
    area.colour = "";
    area.fill_colour = "#8000c000";
    scene.add_object(area, "area");
    go::PointSetItem buried; // under the terrain
    buried.points = {{-112.0, 13.0, -500.0}};
    buried.altitude_mode = "ellipsoid";
    scene.add_object(buried, "buried");
    go::PointSetItem pin; // high above sea level
    pin.points = {{-113.0, 11.0, 30000.0}};
    scene.add_object(pin, "pin");
    go::PointSetItem mast; // above the ground
    mast.points = {{-111.0, 12.0, 100.0}};
    mast.altitude_mode = "relative";
    scene.add_object(mast, "mast");
    gd::RecordingDevice device;
    scene.render(device);
    // The symbols' images, as a Host would draw them (16 pixels square)
    const std::vector<std::uint8_t> symbol(16 * 16 * 4, 255);
    for (const auto& [request_id, key] : std::map(scene.atlas.requests)) {
        scene.image_ready(request_id, 16, 16, symbol);
    }
    scene.render(device);
    const auto pin_height = [&] {
        return static_cast<const gpts::PointSet&>(*scene.points.find({"pin", "points", true}))
            .heights.at(0);
    };
    const auto mast_height = [&] {
        return static_cast<const gpts::PointSet&>(*scene.points.find({"mast", "points", true}))
            .heights.at(0);
    };
    CHECK(pin_height() == 30000.0);
    CHECK(mast_height() == 100.0);

    // Objects above sea level follow it as soon as terrain comes, and those above the
    // ground too (at sea level, before any heights); then these follow better heights at
    // most every OBJECTS_FOLLOW_SECONDS
    scene.heights.set_layer(layer, &host);
    scene.render(device);
    CHECK(pin_height() == 30000.0 + world.geoid->height(-113.0, 11.0));
    CHECK(mast_height() == 100.0 + world.geoid->height(-111.0, 12.0));
    for (int k = 0; k < 50; ++k) {
        scene.render(device);
        host.pump();
        scene.render(device);
        if (scene.heights.loading() == 0 && !scene.surface.drapes_wanted &&
            scene.surface.last_mesh_builds == 0) {
            break;
        }
    }
    CHECK(scene.ground_pending); // the mast waits
    CHECK(mast_height() == 100.0 + world.geoid->height(-111.0, 12.0));
    host.clock += gs::OBJECTS_FOLLOW_SECONDS;
    scene.render(device);
    const gt::SurfaceTiles& surface = scene.surface;
    CHECK(mast_height() == 100.0 + scene.heights.ground_height(-111.0, 12.0));
    CHECK(scene.heights.ground_height(-111.0, 12.0) > 2000.0);
    CHECK_FALSE(scene.ground_pending);

    // The ground under a pixel: the first of the drawn meshes' triangles its ray meets
    const Triangles all = drawn_triangles(surface);
    int missed = 0;
    for (const auto& [x, y] : {std::pair{400.0, 300.0}, std::pair{120.0, 520.0},
                               std::pair{700.0, 200.0}, std::pair{400.0, 120.0}}) {
        const gcam::Ray ray = camera.pixel_ray(x, y);
        const std::vector<double> t = gpick::ray_triangles(ray.origin, ray.direction, all.a, all.b, all.c);
        const double first = *std::min_element(t.begin(), t.end());
        INFO("pixel " << x << ", " << y);
        const std::optional<Vec3> ground = scene.ground_under(camera, x, y);
        REQUIRE(ground.has_value());
        if (!std::isfinite(first)) {
            // No terrain drawn there: the ellipsoid
            CHECK(norm(*ground - *camera.ground_point(x, y)) == 0.0);
            ++missed;
            continue;
        }
        CHECK(norm(*ground - ray.origin) == doctest::Approx(first).epsilon(1e-9));
        const gcam::ScreenPoint s = camera.project(*ground);
        CHECK(std::abs(s.x - x) < 1e-3);
        CHECK(std::abs(s.y - y) < 1e-3);
        CHECK(gm::point_to_geodetic(*ground).height > 1000.0);
        // The cursor there: its place, and the ground's height above sea level
        scene.pointer_move(x, y);
        const gm::Geodetic g = gm::point_to_geodetic(*ground);
        CHECK(scene.cursor_on_ground);
        CHECK(scene.cursor_lon == g.lon);
        CHECK(scene.cursor_lat == g.lat);
        CHECK(scene.cursor_height == doctest::Approx(g.height - world.geoid->height(g.lon, g.lat)));
    }
    CHECK(missed == 1); // the pixel farthest up

    // How near the terrain comes to a point: the nearest of all the triangles
    for (const Vec3& from : {camera.eye(), gm::geodetic_to_ecef_scalar(-112.0, 11.0, 2500.0),
                             gm::geodetic_to_ecef_scalar(-120.0, 5.0, 100.0)}) {
        double nearest = std::numeric_limits<double>::infinity();
        for (std::size_t k = 0; k < all.a.size(); ++k) {
            nearest = std::min(nearest, triangle_distance(from, all.a[k], all.b[k], all.c[k]));
        }
        CHECK(surface.nearest_ground(from, 1e9) == doctest::Approx(nearest).epsilon(1e-6));
        CHECK(surface.nearest_ground(from, nearest * 0.5) == nearest * 0.5);
    }
    // ... and the near plane comes no farther than half way to it
    CHECK(camera.near_far(0.0, 0.0, 100.0).near_plane == 50.0);

    // Picking: points on the ground as placed, not what the terrain hides
    const auto at_pixel = [&](Vec3 p) {
        const gcam::ScreenPoint s = camera.project(p);
        REQUIRE(s.in_front);
        return scene.object_at(s.x, s.y);
    };
    std::vector<Vec3> placed;
    for (const auto& chunk : scene.points.find({"spots", "points", true})->chunks) {
        for (const Vec3& p : gpts::point_positions(chunk->instances)) {
            placed.push_back(p);
        }
    }
    REQUIRE(placed.size() == 2);
    int spots_seen = 0;
    for (const Vec3& p : placed) {
        const gcam::ScreenPoint s = camera.project(p);
        if (s.in_front && s.x > 10.0 && s.x < 790.0 && s.y > 10.0 && s.y < 590.0) {
            CHECK(at_pixel(p).first == "spots");
            ++spots_seen;
        }
    }
    CHECK(spots_seen == 1);
    const Vec3 under = gm::geodetic_to_ecef_scalar(-112.0, 13.0, -500.0);
    CHECK(gpick::hidden_by_terrain(&surface, camera.eye(), under));
    CHECK_FALSE(gpick::hidden_by_terrain(nullptr, camera.eye(), under));
    {
        // Seen without the terrain, not with it
        const gcam::ScreenPoint b = camera.project(under);
        CHECK((b.in_front && b.x > 0.0 && b.x < 800.0 && b.y > 0.0 && b.y < 600.0));
        const auto without = gpick::pick_points(camera, scene.points.culled, b.x, b.y, nullptr);
        REQUIRE(without.has_value());
        CHECK(without->object_id == "buried");
        const auto with = gpick::pick_points(camera, scene.points.culled, b.x, b.y, &surface);
        CHECK_FALSE(with.has_value());
        CHECK(at_pixel(under).first != "buried");
    }
    const Vec3 above = gm::geodetic_to_ecef_scalar(-112.0, 13.0, 9000.0);
    CHECK_FALSE(gpick::hidden_by_terrain(&surface, camera.eye(), above));
    CHECK(at_pixel(gm::geodetic_to_ecef_scalar(-113.0, 11.0, pin_height())).first == "pin");

    // A line on the ground: as draped on the tiles drawn
    const std::uint64_t track_serial = scene.lines.find({"track", "line", true})->serial;
    std::optional<Vec3> on_track;
    for (const gt::SurfaceTile* tile : surface.drawn) {
        for (const gt::Drape& drape : tile->drapes) {
            if (drape.set == track_serial && drape.count > 0) {
                CHECK_FALSE(drape.rows.empty()); // an object's: kept for picking
                for (std::size_t r = 0; r < drape.rows.size() && !on_track;
                     r += gd::LINE_INSTANCE_FLOATS) {
                    if (std::abs(drape.rows[r]) < 1e29f) {
                        const std::span<const float> row(drape.rows.data() + r, gd::LINE_INSTANCE_FLOATS);
                        const std::vector<Vec3> ends = high_low_points(row.first(12), 6);
                        const Vec3 middle = (ends[0] + ends[1]) * 0.5;
                        if (std::abs(gm::point_to_geodetic(middle).lon + 117.0) < 0.5) {
                            on_track = middle;
                        }
                    }
                }
            }
        }
    }
    REQUIRE(on_track.has_value());
    CHECK(gm::point_to_geodetic(*on_track).height > 1000.0);
    CHECK(at_pixel(*on_track).first == "track");

    // A fill on the ground: where the ground under the cursor is in it
    const std::optional<gt::GroundPoint> inside = surface.drawn_ground(-113.5, 12.5);
    REQUIRE(inside.has_value());
    CHECK(at_pixel(inside->point).first == "area");
    const std::optional<gt::GroundPoint> outside = surface.drawn_ground(-113.5, 15.5);
    REQUIRE(outside.has_value());
    CHECK(at_pixel(outside->point).first.empty());

    // Zooming towards the cursor: along its ray, the ground point staying under it
    {
        const gcam::CameraState saved = camera.state();
        const double x = 520.0;
        const double y = 380.0;
        const std::optional<Vec3> anchor = scene.ground_under(camera, x, y);
        REQUIRE(anchor.has_value());
        const double before = norm(*anchor - camera.eye());
        scene.controller.zoom_toward(anchor, 0.5, x, y);
        // (the view turned with the ground under it, its roll dropped, and the point pinned)
        CHECK(norm(*anchor - camera.eye()) == doctest::Approx(before * std::exp(-0.5)).epsilon(5e-3));
        const gcam::ScreenPoint s = camera.project(*anchor);
        CHECK(std::abs(s.x - x) < 0.05);
        CHECK(std::abs(s.y - y) < 0.05);
        camera.apply_state(saved);
    }

    // The camera stays above the terrain: put under it, the next frame lifts it
    camera.tilt = 0.0;
    const double ground_here = scene.ground_height(camera.lon, camera.lat);
    CHECK(ground_here >= scene.heights.ground_height(camera.lon, camera.lat));
    camera.height = ground_here - 50.0;
    scene.render(device);
    CHECK(camera.height == doctest::Approx(ground_here + camera.min_height));

    // A pose placed from outside stays as given, under the ground too, until the user
    // moves the camera; then it is lifted
    {
        const gcam::CameraState saved = camera.state();
        const gm::Enu enu = gm::enu_axes(camera.lon, camera.lat);
        const Vec3 below = gm::geodetic_point(camera.lon, camera.lat, ground_here - 50.0);
        scene.set_camera_pose(below, enu.north, enu.up);
        for (int k = 0; k < 3; ++k) {
            scene.render(device);
        }
        CHECK(norm(camera.eye() - below) < 1e-6);
        CHECK(scene.controller.placed);
        CHECK(scene.key("Left", 0));
        scene.render(device);
        CHECK_FALSE(scene.controller.placed);
        CHECK(camera.height ==
              doctest::Approx(scene.ground_height(camera.lon, camera.lat) + camera.min_height));
        camera.apply_state(saved);
    }

    // Terrain off: the ellipsoid again, and the objects at their heights as given
    scene.heights.set_layer(nullptr, nullptr);
    scene.render(device);
    CHECK(pin_height() == 30000.0);
    CHECK(mast_height() == 100.0);
    CHECK(std::isnan(scene.ground_height(camera.lon, camera.lat)));
    const std::optional<Vec3> flat = scene.ground_under(camera, 400.0, 300.0);
    REQUIRE(flat.has_value());
    CHECK(norm(*flat - *camera.ground_point(400.0, 300.0)) == 0.0);
    scene.pointer_move(400.0, 300.0);
    CHECK(std::isnan(scene.cursor_height));
}

TEST_CASE("terrain meshes: a tile without heights yet allows for the highest ground drawn") {
    // The store prepares the heights of the tiles drawn. A tile with none yet was culled as
    // if at sea level: next to the camera, one whose hills rise into view was never drawn,
    // so never prepared. Its bounds now reach as high as the highest ground drawn.
    TempDir dir("terrain_unknown");
    const World world = make_world(dir);
    CountingHost host;
    auto layer = std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root,
                                               world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    scene.camera.lon = -112.5;
    scene.camera.lat = 11.25;
    scene.camera.height = 300000.0;
    scene.heights.set_layer(layer, &host);
    gd::RecordingDevice device;
    load_terrain(scene, host, device);
    const double highest = scene.heights.max_height();
    REQUIRE(highest > 1000.0);

    // Far away, where nothing is prepared yet: the first frame's tiles have no heights
    scene.camera.lon = 60.0;
    scene.camera.lat = -40.0;
    scene.render(device);
    int unknown = 0;
    for (const gt::SurfaceTile* tile : scene.surface.drawn) {
        if (tile->heights.z < 0) {
            ++unknown;
            CHECK(tile->highest >= highest);
            CHECK(tile->lowest < 600.0); // the small geoid's sea level, 490 to 530 m
        }
    }
    CHECK(unknown > 0);

    // Once their own heights are drawn, the bounds are theirs
    load_terrain(scene, host, device);
    for (const gt::SurfaceTile* tile : scene.surface.drawn) {
        REQUIRE(tile->heights.z >= 0);
        const auto own = scene.heights.tile_bounds(tile->heights.z, tile->heights.x, tile->heights.y);
        REQUIRE(own.has_value());
        CHECK(tile->highest <= std::max((*own)[1], gtr::GEOID_HIGHEST) + 1e-6);
    }
}

// ----------------------------------------------------------------- vertical exaggeration

TEST_CASE("vertical exaggeration: the height store gives heights as drawn, about sea level") {
    TempDir dir("exaggeration_store");
    const World world = make_world(dir);
    CountingHost host;
    auto layer =
        std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root, world.geoid);
    gtr::HeightStore store;
    CHECK(store.exaggeration() == 1.0);
    store.set_layer(layer, &host);
    const std::array tiles = {surface_tile(2, 1, 1), surface_tile(0, 0, 0)};
    store.update(tiles, 1, 100.0);
    host.pump();
    REQUIRE(store.ready_count() == 2);
    store.update(tiles, 2, 101.0);

    const std::vector<double> lons = {-112.5, -100.0, -130.0, 60.0, -170.0};
    const std::vector<double> lats = {11.25, 30.0, 5.0, 10.0, -80.0};
    std::vector<double> natural(lons.size());
    std::vector<double> sea(lons.size());
    store.ground_heights(lons, lats, natural);
    store.sea_level(lons, lats, sea);
    REQUIRE(natural[0] - sea[0] > 1500.0);
    // Points in the tile (2, 1, 1), and a grid over it
    const std::array<double, 4> area = {-135.0, 0.0, -90.0, 45.0};
    std::vector<double> grid_lons;
    std::vector<double> grid_lats;
    for (int r = 0; r <= 20; ++r) {
        for (int c = 0; c <= 20; ++c) {
            grid_lons.push_back(area[0] + (area[2] - area[0]) * c / 20.0);
            grid_lats.push_back(area[1] + (area[3] - area[1]) * r / 20.0);
        }
    }
    const gtr::TileSource source = store.source(2, 1, 1);
    std::vector<double> natural_grid(grid_lons.size());
    std::vector<double> grid_sea(grid_lons.size());
    store.sample(source, grid_lons, grid_lats, natural_grid);
    store.sea_level(grid_lons, grid_lats, grid_sea);
    const double natural_max = store.max_height();
    const int generation = store.generation();
    const int revision = store.revision();

    // 2.5 times as high above sea level; sea level where it was, nothing prepared again
    store.set_exaggeration(2.5);
    CHECK(store.exaggeration() == 2.5);
    CHECK(store.generation() == generation + 1);
    CHECK(store.revision() == revision + 1);
    CHECK(store.ready_count() == 2);
    CHECK(store.loading() == 0);
    std::vector<double> drawn(lons.size());
    std::vector<double> sea_now(lons.size());
    store.ground_heights(lons, lats, drawn);
    store.sea_level(lons, lats, sea_now);
    for (std::size_t i = 0; i < lons.size(); ++i) {
        CAPTURE(i);
        const double expected = sea[i] + 2.5 * (natural[i] - sea[i]);
        CHECK(sea_now[i] == sea[i]);
        CHECK(drawn[i] == doctest::Approx(expected).epsilon(1e-12));
        CHECK(store.ground_height(lons[i], lats[i]) == doctest::Approx(expected).epsilon(1e-12));
        CHECK(store.drawn(natural[i], sea[i]) == doctest::Approx(expected).epsilon(1e-12));
        CHECK(store.true_height(drawn[i], sea[i]) == doctest::Approx(natural[i]).epsilon(1e-12));
    }
    // The meshes are made again from the same heights, as drawn; their bounds hold them
    const gtr::TileSource now = store.source(2, 1, 1);
    CHECK(now.generation == source.generation + 1);
    CHECK(now.z == source.z);
    CHECK(gtr::replaces(now, source));
    std::vector<double> drawn_grid(grid_lons.size());
    store.sample(now, grid_lons, grid_lats, drawn_grid);
    const std::array<double, 2> b = store.bounds(now, area);
    const auto own = store.tile_bounds(2, 1, 1);
    REQUIRE(own.has_value());
    double highest = -1e9;
    for (std::size_t i = 0; i < grid_lons.size(); ++i) {
        CAPTURE(i);
        CHECK(drawn_grid[i] ==
              doctest::Approx(grid_sea[i] + 2.5 * (natural_grid[i] - grid_sea[i])).epsilon(1e-12));
        CHECK(drawn_grid[i] >= b[0] - 1e-6);
        CHECK(drawn_grid[i] <= b[1] + 1e-6);
        CHECK(drawn_grid[i] >= (*own)[0] - 1e-6);
        CHECK(drawn_grid[i] <= (*own)[1] + 1e-6);
        highest = std::max(highest, drawn_grid[i]);
    }
    CHECK(store.max_height() >= highest - 1e-6);
    CHECK(store.max_height() > natural_max + 1000.0);

    // Back to 1: exactly as before
    store.set_exaggeration(1.0);
    store.ground_heights(lons, lats, drawn);
    CHECK(drawn == natural);
    store.sample(store.source(2, 1, 1), grid_lons, grid_lats, drawn_grid);
    CHECK(drawn_grid == natural_grid);
    CHECK(store.max_height() == natural_max);

    // Only a positive number
    for (const double bad : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity()}) {
        CHECK_THROWS_AS(store.set_exaggeration(bad), std::invalid_argument);
        CHECK(store.exaggeration() == 1.0);
    }
}

TEST_CASE("vertical exaggeration: objects' heights times the factor, above the ground or the sea") {
    TempDir dir("exaggeration_objects");
    const World world = make_world(dir);
    CountingHost host;
    auto layer =
        std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root, world.geoid);
    gtr::HeightStore store;
    store.set_layer(layer, &host);
    const std::array tiles = {surface_tile(2, 1, 1), surface_tile(0, 0, 0)};
    store.update(tiles, 1, 100.0);
    host.pump();
    REQUIRE(store.ready_count() == 2);
    store.set_exaggeration(2.0);

    const std::vector<double> lons = {-112.5, -100.0, -130.0, 60.0};
    const std::vector<double> lats = {11.25, 30.0, 5.0, 10.0};
    std::vector<double> ground(lons.size());
    std::vector<double> sea(lons.size());
    store.ground_heights(lons, lats, ground); // as drawn
    store.sea_level(lons, lats, sea);
    go::PointSetItem points;
    for (std::size_t i = 0; i < lons.size(); ++i) {
        points.points.push_back({lons[i], lats[i], 100.0 * static_cast<double>(i + 1)});
    }
    const auto heights_of = [&](const char* mode, const gtr::HeightStore& with) {
        points.altitude_mode = mode;
        return part_of<gpts::PointSet>(go::build_parts(points, "p", 0.0, &with), "points")->heights;
    };
    const std::vector<double> msl = heights_of("msl", store);
    const std::vector<double> relative = heights_of("relative", store);
    const std::vector<double> ellipsoid = heights_of("ellipsoid", store);
    const std::vector<double> on_ground = heights_of("ground", store);
    for (std::size_t i = 0; i < lons.size(); ++i) {
        CAPTURE(i);
        const double alt = 100.0 * static_cast<double>(i + 1);
        CHECK(msl[i] == doctest::Approx(sea[i] + 2.0 * alt).epsilon(1e-12));
        CHECK(relative[i] == doctest::Approx(ground[i] + 2.0 * alt).epsilon(1e-12));
        CHECK(ellipsoid[i] == doctest::Approx(sea[i] + 2.0 * (alt - sea[i])).epsilon(1e-12));
        CHECK(on_ground[i] == 0.0);
    }
    go::LabelItem label;
    label.lon = lons[0];
    label.lat = lats[0];
    label.alt = 50.0;
    label.altitude_mode = "relative";
    CHECK(part_of<gpts::PointSet>(go::build_parts(label, "t", 0.0, &store), "label")->heights[0] ==
          doctest::Approx(ground[0] + 100.0).epsilon(1e-12));

    // A prism above the ground, its top above sea level
    go::ShapeItem area;
    area.rings = {
        {{-120.0, 5.0, 100.0}, {-110.0, 5.0, 100.0}, {-110.0, 15.0, 100.0}, {-120.0, 15.0, 100.0}}};
    area.closed = true;
    area.fill_colour = "#80ff0000";
    area.altitude_mode = "relative";
    area.top_altitude = 5000.0;
    area.top_altitude_mode = "msl";
    const std::vector<go::Part> parts = go::build_parts(area, "a", 0.0, &store);
    for (const auto& [role, mode, height] :
         {std::tuple{"fill", "relative", 200.0}, std::tuple{"top", "msl", 10000.0}}) {
        const gmesh::MeshPart& part = *part_of<gmesh::MeshPart>(parts, role);
        for (std::size_t c = 0; c < part.chunks.size(); ++c) {
            for (const Vec3& p : part.mesh_chunk(c).positions()) {
                const gm::Geodetic g = gm::point_to_geodetic(p);
                const double lon[1] = {g.lon};
                const double lat[1] = {g.lat};
                double base[1] = {0.0};
                if (std::string(mode) == "relative") {
                    store.ground_heights(lon, lat, base);
                } else {
                    store.sea_level(lon, lat, base);
                }
                CHECK(g.height - (height + base[0]) >= -1e-3); // float32 positions
                CHECK(g.height - (height + base[0]) < 40.0);   // the triangles' lift
            }
        }
    }

    // A mesh on the ground keeps its shape, twice as tall, on the ground drawn
    go::MeshItem mesh;
    mesh.points = {{-115.0, 10.0, 0.0}, {-110.0, 10.0, 0.0}, {-112.5, 14.0, 500.0}};
    mesh.triangles = {{0, 1, 2}};
    mesh.altitude_mode = "ground";
    const double zero[1] = {0.0};
    Vec3 sum;
    for (const Vec3& q : gm::geodetic_to_ecef(std::vector{-115.0, -110.0, -112.5},
                                              std::vector{10.0, 10.0, 14.0}, zero)) {
        sum = sum + q;
    }
    const gm::Geodetic centre_point = gm::point_to_geodetic(sum * (1.0 / 3.0));
    const double under = store.ground_height(centre_point.lon, centre_point.lat);
    const auto standing = part_of<gmesh::MeshPart>(go::build_parts(mesh, "m", 0.0, &store), "mesh");
    const std::vector<Vec3> at = standing->mesh_chunk(0).positions();
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(gm::point_to_geodetic(at[i]).height ==
              doctest::Approx(2.0 * mesh.points[i][2] + under).epsilon(1e-6));
    }

    // Heights all 0 above the ellipsoid: on the ground, as without exaggeration
    go::ShapeItem flat;
    flat.rings = {{{-120.0, 10.0, 0.0}, {-105.0, 20.0, 0.0}}};
    flat.altitude_mode = "ellipsoid";
    CHECK(part_of<gl::LineSet>(go::build_parts(flat, "f", 0.0, &store), "line")->ground);

    // Without terrain the ground and the sea are the ellipsoid: every height times 3
    gtr::HeightStore none;
    none.set_exaggeration(3.0);
    for (const char* mode : {"msl", "relative", "ellipsoid"}) {
        const std::vector<double> got = heights_of(mode, none);
        for (std::size_t i = 0; i < lons.size(); ++i) {
            CHECK(got[i] == 300.0 * static_cast<double>(i + 1));
        }
    }
    CHECK(heights_of("ground", none) == std::vector<double>(lons.size(), 0.0));
}

TEST_CASE("vertical exaggeration in the scene: the terrain, objects and sets made again") {
    TempDir dir("exaggeration_scene");
    const World world = make_world(dir);
    ClockHost host;
    auto layer =
        std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root, world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gcam::GlobeCamera& camera = scene.camera;
    camera.lon = -112.2; // the middle of the view off the tiles' seams
    camera.lat = 9.0;
    camera.height = 600000.0;
    camera.tilt = 40.0;
    go::PointSetItem pin; // high above sea level
    pin.points = {{-113.0, 11.0, 30000.0}};
    scene.add_object(pin, "pin");
    go::PointSetItem mast; // above the ground
    mast.points = {{-111.0, 12.0, 100.0}};
    mast.altitude_mode = "relative";
    scene.add_object(mast, "mast");
    go::Grid3DItem cloud; // a 3D grid above sea level at its middle (-113, 11)
    cloud.frame = mapglobe::globe_grids::LonLatFrame{-113.5, 10.5, 0.5, 0.5};
    cloud.cols = 3;
    cloud.rows = 3;
    cloud.heights = {1000.0, 2000.0};
    cloud.levels.assign(18, 0.5f);
    cloud.colours = {"#80ff0000"};
    scene.add_object(cloud, "cloud");
    go::Grid3DItem thin = cloud; // and one above the ellipsoid
    thin.altitude_mode = "ellipsoid";
    scene.add_object(thin, "thin");
    const auto volume = [&](const char* id) -> const mapglobe::globe_grids3d::Volume& {
        return scene.grids3d.entries.at(id).volume;
    };
    CHECK(volume("cloud").height_offset == 0.0); // no terrain yet: the ellipsoid
    const std::vector<double> line_lons = {-118.0, -106.0};
    const std::vector<double> line_lats = {8.0, 15.0};
    const std::vector<std::int64_t> line_starts = {0};
    scene.set_lines("high", line_lons, line_lats, line_starts, "#ffff0000", 2.0, 0.0, 0.0, 20000.0,
                    0.5);
    const std::vector<double> dot_lon = {-114.0};
    const std::vector<double> dot_lat = {10.0};
    const std::vector<double> dot_height = {15000.0};
    scene.set_points("dots", dot_lon, dot_lat, dot_height, "#ffff0000", 6.0, "#ff000000", 1.0);
    scene.heights.set_layer(layer, &host);
    gd::RecordingDevice device;
    // Frames until the terrain is drawn, and the mast has followed it
    const auto settle = [&] {
        for (int k = 0; k < 50; ++k) {
            scene.render(device);
            host.pump();
            scene.render(device);
            if (scene.heights.loading() == 0 && !scene.surface.drapes_wanted &&
                scene.surface.last_mesh_builds == 0) {
                break;
            }
        }
        host.clock += gs::OBJECTS_FOLLOW_SECONDS;
        scene.render(device);
        REQUIRE_FALSE(scene.ground_pending);
    };
    settle();

    const auto height_of = [&](const char* id, const char* role) {
        return static_cast<const gpts::PointSet&>(*scene.points.find({id, role, true}))
            .heights.at(0);
    };
    const auto dot_height_now = [&] {
        return static_cast<const gpts::PointSet&>(*scene.points.find({"dots", "", false}))
            .heights.at(0);
    };
    const auto line_heights = [&] {
        const auto& set = static_cast<const gl::LineSet&>(*scene.lines.find({"high", "", false}));
        std::vector<std::pair<double, double>> out; // height, sea level
        for (const Vec3& p : set.points) {
            const gm::Geodetic g = gm::point_to_geodetic(p);
            out.emplace_back(g.height, world.geoid->height(g.lon, g.lat));
        }
        return out;
    };
    const double pin_sea = world.geoid->height(-113.0, 11.0);
    const double dot_sea = world.geoid->height(-114.0, 10.0);
    CHECK(height_of("pin", "points") == 30000.0 + pin_sea);
    CHECK(dot_height_now() == 15000.0);
    CHECK(volume("cloud").height_offset == doctest::Approx(pin_sea));
    CHECK(volume("cloud").height_scale == 1.0);
    CHECK(volume("thin").height_offset == 0.0);
    // The ground under the middle of the view, drawn
    const std::optional<Vec3> middle = scene.ground_under(camera, 400.0, 300.0);
    REQUIRE(middle.has_value());
    const gm::Geodetic at = gm::point_to_geodetic(*middle);
    const double natural_ground = at.height;
    const double sea_there = world.geoid->height(at.lon, at.lat);
    REQUIRE(natural_ground - sea_there > 1000.0);
    // How far the mesh's flat triangles lie below its source's heights there
    const std::array<double, 1> at_lon = {at.lon};
    const std::array<double, 1> at_lat = {at.lat};
    const gt::SurfaceTile* natural_tile = scene.surface.drawn_at(at.lon, at.lat);
    REQUIRE(natural_tile != nullptr);
    const int natural_level = natural_tile->heights.z;
    std::array<double, 1> natural_source = {0.0};
    scene.heights.sample(natural_tile->heights, at_lon, at_lat, natural_source);
    const double natural_sag = natural_source[0] - natural_ground;
    CHECK(natural_sag >= 0.0);
    CHECK(natural_sag < 300.0);
    scene.pointer_move(400.0, 300.0);
    const double natural_cursor = scene.cursor_height;
    CHECK(natural_cursor == doctest::Approx(natural_ground - sea_there));

    // Twice as high: objects and sets at once, the terrain's meshes in the next frames
    CHECK_THROWS_AS(scene.set_vertical_exaggeration(0.0), std::invalid_argument);
    CHECK(scene.vertical_exaggeration() == 1.0);
    scene.set_vertical_exaggeration(2.0);
    CHECK(scene.vertical_exaggeration() == 2.0);
    CHECK(height_of("pin", "points") == doctest::Approx(pin_sea + 60000.0).epsilon(1e-12));
    CHECK(height_of("mast", "points") ==
          doctest::Approx(scene.heights.ground_height(-111.0, 12.0) + 200.0).epsilon(1e-12));
    CHECK(dot_height_now() == doctest::Approx(dot_sea + 2.0 * (15000.0 - dot_sea)).epsilon(1e-12));
    CHECK(volume("cloud").height_offset == doctest::Approx(pin_sea));
    CHECK(volume("cloud").height_scale == 2.0);
    CHECK(volume("thin").height_offset == doctest::Approx(-pin_sea)); // sea level stays
    CHECK(volume("thin").height_scale == 2.0);
    for (const auto& [h, s] : line_heights()) {
        CHECK(h - (s + 2.0 * (20000.0 - s)) >= -1e-6);
        CHECK(h - (s + 2.0 * (20000.0 - s)) < 2000.0); // the chords' lift
    }
    settle();
    const auto drawn_point = scene.surface.drawn_ground(at.lon, at.lat);
    REQUIRE(drawn_point.has_value());
    const gm::Geodetic drawn_at = gm::point_to_geodetic(drawn_point->point);
    // The same tile made again at its source's heights as drawn: as far below them, and
    // twice as high above sea level
    const gt::SurfaceTile* tile_there = scene.surface.drawn_at(at.lon, at.lat);
    REQUIRE(tile_there == natural_tile);
    REQUIRE(tile_there->heights.z == natural_level);
    std::array<double, 1> source_height = {0.0};
    scene.heights.sample(tile_there->heights, at_lon, at_lat, source_height);
    CHECK(source_height[0] - sea_there ==
          doctest::Approx(2.0 * (natural_source[0] - sea_there)).epsilon(1e-9));
    CHECK(source_height[0] - drawn_at.height == doctest::Approx(natural_sag).epsilon(0.01));
    CHECK(drawn_at.height - sea_there > 1.8 * (natural_ground - sea_there));
    // The cursor tells the true height of the ground under it
    scene.pointer_move(400.0, 300.0);
    const std::optional<Vec3> under = scene.ground_under(camera, 400.0, 300.0);
    REQUIRE(under.has_value());
    const gm::Geodetic g = gm::point_to_geodetic(*under);
    const double sea_under = world.geoid->height(g.lon, g.lat);
    CHECK(scene.cursor_height ==
          doctest::Approx(scene.heights.true_height(g.height, sea_under) - sea_under));
    CHECK(scene.cursor_height == doctest::Approx((g.height - sea_under) / 2.0));
    CHECK(scene.cursor_height > 1000.0);

    // The camera stays above the ground drawn
    camera.tilt = 0.0;
    const double ground_here = scene.ground_height(camera.lon, camera.lat);
    camera.height = ground_here + 20.0;
    scene.render(device);
    scene.set_vertical_exaggeration(3.0);
    CHECK(camera.height >=
          scene.heights.ground_height(camera.lon, camera.lat) + camera.min_height - 1e-6);

    // Natural again: as before
    scene.set_vertical_exaggeration(1.0);
    CHECK(height_of("pin", "points") == 30000.0 + pin_sea);
    CHECK(volume("cloud").height_scale == 1.0);
    CHECK(volume("thin").height_offset == 0.0);
    CHECK(dot_height_now() == 15000.0);
    for (const auto& [h, s] : line_heights()) {
        CHECK(h - 20000.0 >= -1e-6);
    }
}

// ----------------------------------------------------------------- zooming out on terrain

TEST_CASE("terrain meshes: zooming out, finer tiles stay until the coarser ones have heights") {
    TempDir dir("zoom_out_hold");
    const World world = make_world(dir);
    ClockHost host;
    auto layer =
        std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root, world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gcam::GlobeCamera& camera = scene.camera;
    camera.lon = -112.2;
    camera.lat = 9.0;
    camera.height = 30000.0;
    gd::RecordingDevice device;
    scene.heights.set_layer(layer, &host);
    load_terrain(scene, host, device);

    // Near: every tile drawn with its own heights, and no coarser one was ever drawn
    const std::vector<gt::SurfaceTile*> near = scene.surface.drawn;
    REQUIRE_FALSE(near.empty());
    int finest = 0;
    for (const gt::SurfaceTile* t : near) {
        CHECK(t->heights.z == t->z);
        finest = std::max(finest, t->z);
    }
    CHECK(scene.surface.held_for.empty());
    const auto ground_below = [&] {
        const std::optional<Vec3> p = scene.ground_under(camera, 400.0, 300.0);
        REQUIRE(p.has_value());
        return gm::point_to_geodetic(*p).height;
    };
    const double ground = ground_below();
    REQUIRE(ground > 1000.0);
    MESSAGE("near: " << near.size() << " tiles, levels to " << finest);

    // Four times as high: the coarser tiles have no heights yet, so the finer ones stay
    camera.height = 120000.0;
    scene.render(device);
    CHECK(ground_below() == doctest::Approx(ground)); // not sea level, nor coarser heights
    const std::vector<gt::SurfaceTile*>& held_for = scene.surface.held_for;
    REQUIRE_FALSE(held_for.empty());
    const auto inside = [](const gt::SurfaceTile* t, const gt::SurfaceTile* outer) {
        for (const gt::SurfaceTile* p = t; p != nullptr; p = p->parent) {
            if (p == outer) {
                return true;
            }
        }
        return false;
    };
    const std::vector<gt::SurfaceTile*> was_held_for = held_for;
    std::vector<const gt::SurfaceTile*> stood_in;
    for (const gt::SurfaceTile* outer : held_for) {
        CHECK(outer->heights.z < outer->z); // its own heights are not ready
        CHECK(outer->drawn_frame < scene.surface.drawn_frame);
        for (const gt::SurfaceTile* t : scene.surface.drawn) {
            if (inside(t, outer)) {
                // Drawn in its place: the tiles the last frame drew there, as they were
                CHECK(std::find(near.begin(), near.end(), t) != near.end());
                CHECK(t->heights.z == t->z);
                stood_in.push_back(t);
            }
        }
    }
    CHECK_FALSE(stood_in.empty());
    CHECK(scene.heights.loading() > 0); // the coarser tiles' heights are on the way (busy)

    // Their heights come: they are drawn, with them, and the finer ones give way
    load_terrain(scene, host, device);
    CHECK(scene.surface.held_for.empty());
    const std::vector<gt::SurfaceTile*>& drawn = scene.surface.drawn;
    for (const gt::SurfaceTile* t : drawn) {
        CHECK(t->heights.z == t->z);
        CHECK(std::find(stood_in.begin(), stood_in.end(), t) == stood_in.end());
    }
    for (const gt::SurfaceTile* outer : was_held_for) {
        CHECK(std::find(drawn.begin(), drawn.end(), outer) != drawn.end());
    }
    CHECK(scene.heights.loading() == 0);
}

// ----------------------------------------------------------------- fills on terrain

TEST_CASE("fills on terrain: the skirts pulled towards the eye only as far as they must be") {
    TempDir dir("fill_skirts");
    const World world = make_world(dir);
    ClockHost host;
    auto layer =
        std::make_shared<gh::Heights>(host, std::vector{world.sources[0]}, world.root, world.geoid);
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gcam::GlobeCamera& camera = scene.camera;
    camera.lon = -112.2;
    camera.lat = 9.0;
    camera.height = 30000.0;
    camera.tilt = 60.0; // tiles of several levels, and seams between them
    go::ShapeItem area;
    // Across the seam at 11.25N between levels 5 and 4
    area.rings = {
        {{-113.5, 8.5, 0.0}, {-110.5, 8.5, 0.0}, {-110.5, 13.0, 0.0}, {-113.5, 13.0, 0.0}}};
    area.closed = true;
    area.fill_colour = "#6000c000";
    scene.add_object(area, "area");
    gd::RecordingDevice device;
    scene.heights.set_layer(layer, &host);
    load_terrain(scene, host, device);

    // The fill's tops pulled as far as lines on the ground; its skirts, on the sides that
    // may crack, only a few steps of depth (pulled as far, a band at their top shows above
    // the ground in front: a faint line along the seam)
    const gd::Frame frame = scene.render(device);
    const std::uint64_t serial = scene.meshes.find({"area", "fill", true})->serial;
    std::vector<int> skirt_buffers;
    std::vector<int> top_buffers;
    for (const gt::SurfaceTile* tile : scene.surface.drawn) {
        for (const gt::Drape& drape : tile->drapes) {
            if (drape.set == serial && drape.count > 0) {
                top_buffers.push_back(drape.index_buffer);
                if (drape.skirt_buffer != 0) {
                    skirt_buffers.push_back(drape.skirt_buffer);
                }
            }
        }
    }
    const auto has = [](const std::vector<int>& list, int handle) {
        return std::find(list.begin(), list.end(), handle) != list.end();
    };
    int skirts_drawn = 0;
    int tops_drawn = 0;
    for (const gd::RenderPass& pass : frame.passes) {
        for (const gd::DepthSlice& slice : pass.slices) {
            for (std::size_t i = 0; i < slice.draws.size(); ++i) {
                const gd::DrawCommand& d = slice.draws[i];
                const double pull = slice.draw_uniforms[i * gd::DRAW_UNIFORM_FLOATS + 40];
                if (has(skirt_buffers, d.index_buffer)) {
                    CHECK(pull > 0.0);
                    CHECK(pull <= gc::fitted_pull(slice.far_plane, slice.near_plane) * 1.000001);
                    CHECK(pull < 0.2 * gc::DEPTH_PULL);
                    ++skirts_drawn;
                } else if (has(top_buffers, d.index_buffer)) {
                    CHECK(pull == doctest::Approx(gc::DEPTH_PULL));
                    ++tops_drawn;
                }
            }
        }
    }
    MESSAGE("fill: " << tops_drawn << " tops, " << skirts_drawn << " skirts drawn");
    CHECK(skirts_drawn > 0);
    CHECK(tops_drawn > skirts_drawn);
}

// ----------------------------------------------------------------- past Web Mercator's
// limit

TEST_CASE("terrain past Web Mercator's limit: the heights at the limit, kept to the pole") {
    TempDir dir("pole_fill");
    const std::string root = dir.path().generic_string();
    const gh::HeightSource merc = gh::parse_height_source(
        "merc", mercator_entry(R"("encoding": "terrarium", "packages": ["merc.gpkg"])"));
    // South of the equator 2000 m and 5 m more a degree east (bilinear samples keep that at
    // either level); north of it, the sea
    const auto merc_height = [](int z, int c, int r) {
        const int width = 4 << z;
        return r < width / 2 ? 0.0 : 2000.0 + 5.0 * (-180.0 + (c + 0.5) * 360.0 / width);
    };
    std::vector<Tile> tiles = {{0, 0, 0, height_tile(merc_height, 0, 0, 0)}};
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            tiles.push_back({1, x, y, height_tile(merc_height, 1, x, y)});
        }
    }
    write_store(root + "/merc.gpkg", merc, st::Kind::package, tiles);
    CountingHost host;
    const std::shared_ptr<const gg::Geoid> geoid = small_geoid();
    auto layer = std::make_shared<gh::Heights>(host, std::vector{merc}, root, geoid);
    gtr::HeightStore store;
    store.set_layer(layer, &host);

    // The south polar cap: a tile across the limit and one past it; the North Pole's
    const double limit = gt::MERCATOR_LIMIT;
    const gtr::TileArea past = surface_tile(6, 72, 63); // 22.5 to 25.3E, 87.2S to the pole
    CHECK(past.south == -90.0);
    CHECK(gtr::prepared_area(past)[3] > -limit); // back over the limit
    CHECK(gtr::prepared_area(surface_tile(3, 9, 0))[1] < limit);
    const std::array areas = {surface_tile(3, 9, 7), past, surface_tile(3, 9, 0)};
    store.update(areas, 1, 0.0);
    host.pump();
    REQUIRE(store.ready_count() == 3);

    const auto sea = [&](double lon, double lat) {
        return geoid->height(lon, lat);
    };
    const auto at_limit = [&](double lon) {
        return sea(lon, -limit) + 2000.0 + 5.0 * lon;
    };
    const auto expected = [&](double lon, double lat) {
        const double t = (std::abs(lat) - limit) / (90.0 - limit);
        return sea(lon, lat) + (1.0 - t) * (at_limit(lon) - sea(lon, -limit)) +
               t * gtr::SOUTH_POLE_HEIGHT;
    };
    const double lon = 24.0;
    CHECK(store.ground_height(lon, -limit) == doctest::Approx(at_limit(lon)));
    CHECK(store.ground_height(lon, -86.0) == doctest::Approx(expected(lon, -86.0)));
    CHECK(store.ground_height(lon, -89.0) == doctest::Approx(expected(lon, -89.0)));
    CHECK(store.ground_height(lon, -90.0) ==
          doctest::Approx(sea(lon, -90.0) + gtr::SOUTH_POLE_HEIGHT));
    // No cliff at the limit
    CHECK(std::abs(store.ground_height(lon, -limit - 1e-6) -
                   store.ground_height(lon, -limit + 1e-6)) < 0.01);
    // In the north, the sea at the limit: the sea to the pole
    CHECK(store.ground_height(lon, 88.0) == doctest::Approx(sea(lon, 88.0)));
    // Many points at once, as one
    const std::array<double, 3> lons = {22.5, lon, 25.3125};
    const std::array<double, 3> lats = {-87.1875, -88.5, -90.0};
    std::array<double, 3> many = {};
    store.ground_heights(lons, lats, many);
    for (std::size_t k = 0; k < lons.size(); ++k) {
        CHECK(many[k] == doctest::Approx(expected(lons[k], lats[k])));
    }

    // The layer itself still has no data there
    gh::Request r;
    r.lon = {lon};
    r.lat = {-86.0};
    r.level = 1;
    const gh::Handle h = layer->prepare_and_wait(r);
    REQUIRE(layer->report(h).ok);
    CHECK(std::isnan(one(*layer, h, lon, -86.0)));

    // The tile past the limit: its mesh's heights, and bounds that hold them
    const gtr::TileSource own = store.source(past.z, past.x, past.y);
    REQUIRE(own.z == past.z);
    std::array<double, 3> drawn = {};
    store.sample(own, lons, lats, drawn);
    const auto bounds = store.tile_bounds(past.z, past.x, past.y);
    REQUIRE(bounds.has_value());
    const std::array<double, 2> before_mesh =
        store.bounds(own, {past.west, past.south, past.east, past.north});
    for (std::size_t k = 0; k < lons.size(); ++k) {
        CHECK(drawn[k] == doctest::Approx(expected(lons[k], lats[k])));
        CHECK((*bounds)[0] <= drawn[k]);
        CHECK(drawn[k] <= (*bounds)[1]);
        CHECK(before_mesh[0] <= drawn[k]);
        CHECK(drawn[k] <= before_mesh[1]);
    }
    CHECK(store.max_height() >= sea(lon, -90.0) + gtr::SOUTH_POLE_HEIGHT);

    // Exaggerated about sea level, as the rest
    store.set_exaggeration(2.0);
    const double here = expected(lon, -88.0);
    CHECK(store.ground_height(lon, -88.0) ==
          doctest::Approx(sea(lon, -88.0) + 2.0 * (here - sea(lon, -88.0))));
}
