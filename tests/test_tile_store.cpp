// The tile store (docs/tile-store.md): the GeoPackage format, the rules of section 4, files
// made elsewhere, folder conversion and MBTiles import.

#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include "test_files.hpp"

#include <doctest/doctest.h>
#include <sqlite3.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace gt = mapglobe::globe_tiles;
namespace st = mapglobe::tile_store;

using Bytes = std::vector<std::uint8_t>;
using st::DAY;

constexpr std::int64_t NOW = 1780000000; // 2026-05-28T20:26:40Z

const char* OSM = R"({"title": "OSM-like", "projection": "EPSG:3857",
  "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 156543.03392804097,
  "matrix_size_z0": [1, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 19, "format": "png",
  "url_template": "https://tiles.example.org/{z}/{x}/{y}.png", "license": "test only"})";

const char* SVALBARD = R"({"title": "NPI Basiskart Svalbard", "projection": "EPSG:25833",
  "top_left": [-5120900.0, 9998100.0], "resolution_z0": 21674.710016083973,
  "matrix_size_z0": [2, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 15, "format": "jpg",
  "bounds": [369976.3899489096, 8221306.539890718, 878234.7199568129, 9010718.76990194]})";

const char* OFFLINE = R"({"title": "An offline copy", "projection": "EPSG:3857",
  "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 156543.03392804097,
  "matrix_size_z0": [1, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 5, "format": "png"})";

std::uint8_t byte(int v) {
    return static_cast<std::uint8_t>(v & 0xFF);
}

/// A PNG's signature and header chunk, then `extra` filler bytes: enough for the store,
/// which never decodes. 33 bytes without filler.
Bytes png(int width, int height, std::size_t extra = 0, int fill = 0) {
    Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    for (const int v : {width, height}) {
        b.insert(b.end(), {byte(v >> 24), byte(v >> 16), byte(v >> 8), byte(v)});
    }
    b.insert(b.end(), {8, 6, 0, 0, 0, 0, 0, 0, 0}); // depth, colour type, ..., CRC
    b.insert(b.end(), extra, byte(fill));
    return b;
}

/// A JPEG's start: SOI, a JFIF APP0 segment, and a baseline frame header.
Bytes jpeg(int width, int height) {
    return {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0,
            0xFF, 0xC0, 0x00, 0x11, 8, byte(height >> 8), byte(height), byte(width >> 8),
            byte(width), 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
}

/// A WebP's start with an extended (VP8X) header.
Bytes webp(int width, int height) {
    Bytes b = {'R', 'I', 'F', 'F', 30, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'X', 10, 0, 0, 0,
               0, 0, 0, 0};
    for (const int v : {width - 1, height - 1}) {
        b.insert(b.end(), {byte(v), byte(v >> 8), byte(v >> 16)});
    }
    return b;
}

Bytes read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_bytes(const fs::path& path, const Bytes& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

/// A file time from Unix seconds (as the store reads it back, within a rounding).
fs::file_time_type file_time(std::int64_t unix_seconds) {
    using namespace std::chrono;
    const auto wanted = system_clock::time_point(seconds(unix_seconds));
    return fs::file_time_type::clock::now() +
           duration_cast<fs::file_time_type::duration>(wanted - system_clock::now());
}

using test_files::Db;
using test_files::TempDir;
using test_files::temp_root;

st::TileWrite tile_write(int z, int x, int y, Bytes data, std::optional<std::int64_t> downloaded,
                         std::optional<std::string> etag = std::nullopt,
                         std::optional<std::int64_t> expires = std::nullopt) {
    st::TileWrite w;
    w.key = {z, x, y};
    w.data = std::move(data);
    w.downloaded = downloaded;
    w.etag = std::move(etag);
    w.expires = expires;
    return w;
}

void write_one(st::TileStore& store, st::TileWrite tile, std::int64_t now) {
    st::Batch batch;
    batch.tiles.push_back(std::move(tile));
    store.write(batch, now);
}

/// A minimal GeoPackage as other programs write it: EPSG:4326 at zoom 1 and 2, 256-pixel
/// tiles, in the table "relief".
void make_foreign_gpkg(Db& db, const std::string& zoom2_pixel = "180.0 / 256 / 4") {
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
            "INSERT INTO gpkg_spatial_ref_sys VALUES ('WGS 84', 4326, 'EPSG', 4326, 'GEOGCS[...]', "
            "NULL);"
            "INSERT INTO gpkg_contents VALUES ('relief', 'tiles', 'Shaded relief', '', "
            "'2026-01-01T00:00:00.000Z', -180, -90, 180, 90, 4326);"
            "INSERT INTO gpkg_tile_matrix_set VALUES ('relief', 4326, -180, -90, 180, 90);"
            "INSERT INTO gpkg_tile_matrix VALUES ('relief', 1, 4, 2, 256, 256, 0.3515625, "
            "0.3515625);"
            "CREATE TABLE relief (id INTEGER PRIMARY KEY AUTOINCREMENT, zoom_level INTEGER NOT "
            "NULL, tile_column INTEGER NOT NULL, tile_row INTEGER NOT NULL, tile_data BLOB NOT "
            "NULL, UNIQUE (zoom_level, tile_column, tile_row));");
    db.exec("INSERT INTO gpkg_tile_matrix VALUES ('relief', 2, 8, 4, 256, 256, " + zoom2_pixel +
            ", " + zoom2_pixel + ")");
    db.insert_tile("relief", 1, 2, 1, jpeg(256, 256));
}

const char* expected_journal() {
#ifdef __EMSCRIPTEN__
    return "delete";
#else
    return "wal";
#endif
}

} // namespace

TEST_CASE("tile store: CRS codes and the bundled definitions") {
    CHECK(st::epsg_code("EPSG:3857") == 3857);
    CHECK(st::epsg_code("epsg:25833") == 25833);
    CHECK(st::epsg_code("EPSG:900913") == 3857);
    CHECK(st::epsg_code("EPSG:3785") == 3857);
    CHECK(st::epsg_code("CRS:84") == 4326);
    CHECK(st::epsg_code("EPSG:") == 0);
    CHECK(st::epsg_code("EPSG:12a") == 0);
    CHECK(st::epsg_code("ESRI:102100") == 0);
    CHECK(st::epsg_code("") == 0);
    for (const int code : {3857, 4326, 3571, 3572, 3573, 3574, 3575, 3576, 3413, 3031, 25832,
                           25833, 25835}) {
        CAPTURE(code);
        CHECK(st::bundled_crs(code).has_value());
    }
    const auto laea = st::bundled_crs(3575);
    REQUIRE(laea);
    CHECK(laea->name == "WGS 84 / North Pole LAEA Europe");
    CHECK(laea->wkt.rfind("PROJCS[\"WGS 84 / North Pole LAEA Europe\"", 0) == 0);
    CHECK_FALSE(st::bundled_crs(2056).has_value());
}

TEST_CASE("tile store: matrix bounds and grids") {
    const gt::TileSet svalbard = gt::parse_tile_set("svalbard", SVALBARD);
    const auto b = st::matrix_bounds(svalbard);
    CHECK(b[0] == -5120900.0);
    CHECK(b[3] == 9998100.0);
    CHECK(b[2] == doctest::Approx(-5120900.0 + 2 * 256 * 21674.710016083973));
    CHECK(b[1] == doctest::Approx(9998100.0 - 256 * 21674.710016083973));
    // GIBS's polar grid: 2 x 2 tiles of 512 pixels at 8192 m
    const gt::TileSet gibs = gt::parse_tile_set(
        "gibs", R"({"projection": "EPSG:3413", "top_left": [-4194304, 4194304],
                    "resolution_z0": 8192, "matrix_size_z0": [2, 2], "tile_size": 512,
                    "max_zoom": 4})");
    CHECK(st::matrix_bounds(gibs) == std::array<double, 4>{-4194304, -4194304, 4194304, 4194304});

    gt::TileSet other = svalbard;
    other.title = "another title";
    other.url_template = "https://elsewhere/{z}/{y}/{x}";
    CHECK(st::same_grid(svalbard, other));
    other.tile_size = 512;
    CHECK_FALSE(st::same_grid(svalbard, other));
    other = svalbard;
    other.top_left[0] += 1.0;
    CHECK_FALSE(st::same_grid(svalbard, other));
    other = svalbard;
    other.projection = "EPSG:25832";
    CHECK_FALSE(st::same_grid(svalbard, other));
    other = svalbard;
    other.matrix_size_z0[0] = 1;
    CHECK_FALSE(st::same_grid(svalbard, other));
    const gt::TileSet osm = gt::parse_tile_set("osm", OSM);
    gt::TileSet google = osm;
    google.projection = "EPSG:900913";
    CHECK(st::same_grid(osm, google));
}

TEST_CASE("tile store: image types and sizes from their headers") {
    CHECK(st::image_type(png(256, 256)) == "png");
    CHECK(st::image_type(jpeg(256, 256)) == "jpg");
    CHECK(st::image_type(webp(256, 256)) == "webp");
    CHECK(st::image_type(Bytes{1, 2, 3}) == "");
    CHECK(st::image_type(Bytes{}) == "");
    CHECK(st::image_size(png(256, 512)) == std::array<int, 2>{256, 512});
    CHECK(st::image_size(jpeg(300, 200)) == std::array<int, 2>{300, 200});
    CHECK(st::image_size(webp(512, 256)) == std::array<int, 2>{512, 256});
    CHECK_FALSE(st::image_size(Bytes{0xFF, 0xD8, 0xFF}).has_value());
    CHECK_FALSE(st::image_size(Bytes{1, 2, 3}).has_value());
}

TEST_CASE("tile store: the rules of section 4") {
    st::TileInfo info;
    info.downloaded = NOW - 10 * DAY;
    CHECK_FALSE(st::expired(info, std::nullopt, NOW)); // no cache_days: kept for good
    CHECK_FALSE(st::expired(info, 10.0, NOW));         // exactly cache_days: not yet
    CHECK(st::expired(info, 9.5, NOW));
    info.downloaded = std::nullopt; // not downloaded into this file
    CHECK_FALSE(st::expired(info, 0.0, NOW));

    CHECK(st::still_missing(NOW - 29 * DAY, NOW));
    CHECK_FALSE(st::still_missing(NOW - 30 * DAY, NOW));
    CHECK_FALSE(st::use_is_old(NOW - DAY + 1, NOW));
    CHECK(st::use_is_old(NOW - DAY, NOW));
}

TEST_CASE("tile store: HTTP dates and when a tile goes stale") {
    CHECK(st::parse_http_date("Sun, 06 Nov 1994 08:49:37 GMT") == 784111777);
    CHECK(st::parse_http_date("Thu, 01 Jan 1970 00:00:00 GMT") == 0);
    CHECK(st::parse_http_date("Sat, 05 Dec 2026 12:00:00 GMT") == 1796472000);
    CHECK(st::parse_http_date("Tue, 29 Feb 2028 23:59:59 GMT") == 1835481599);
    CHECK_FALSE(st::parse_http_date("Sunday, 06-Nov-94 08:49:37 GMT")); // obsolete forms
    CHECK_FALSE(st::parse_http_date("Sun Nov  6 08:49:37 1994"));
    CHECK_FALSE(st::parse_http_date("Sun, 06 Nov 1994 08:49:37 UTC"));
    CHECK_FALSE(st::parse_http_date("Sun, 06 Foo 1994 08:49:37 GMT"));
    CHECK_FALSE(st::parse_http_date("Sun, 06 Nov 1994 24:49:37 GMT"));

    CHECK(st::expires_from("public, max-age=604800", "", NOW) == NOW + 604800);
    CHECK(st::expires_from("Max-Age=\"60\"", "", NOW) == NOW + 60);
    CHECK(st::expires_from("max-age=60", "Sun, 06 Nov 1994 08:49:37 GMT", NOW) == NOW + 60);
    CHECK(st::expires_from("no-cache", " Sun, 06 Nov 1994 08:49:37 GMT ", NOW) == 784111777);
    CHECK(st::expires_from("", "0", NOW) == NOW); // invalid: a time in the past
    CHECK_FALSE(st::expires_from("", "", NOW).has_value());
    CHECK_FALSE(st::expires_from("max-age=abc", "", NOW).has_value());
}

TEST_CASE("tile store: a new cache is a GeoPackage") {
    TempDir dir("store_gpkg");
    const std::string path = dir.file("svalbard.gpkg");
    const gt::TileSet svalbard = gt::parse_tile_set("svalbard", SVALBARD);
    {
        st::TileStore store = st::TileStore::create(path, svalbard, st::Kind::cache, NOW);
        CHECK(store.table() == "svalbard");
        CHECK(store.kind() == st::Kind::cache);
        CHECK_FALSE(store.read_only());
        CHECK(store.mapglobe_file());
        Db db(path);
        CHECK(db.text("PRAGMA application_id") == "1196444487");
        CHECK(db.text("PRAGMA user_version") == "10400");
        CHECK(db.text("PRAGMA journal_mode") == expected_journal());
        CHECK(db.rows("SELECT srs_id, organization, organization_coordsys_id FROM "
                      "gpkg_spatial_ref_sys ORDER BY srs_id") ==
              std::vector<std::string>{"-1|NONE|-1", "0|NONE|0", "4326|EPSG|4326",
                                       "25833|EPSG|25833"});
        CHECK(db.text("SELECT substr(definition, 1, 30) FROM gpkg_spatial_ref_sys WHERE srs_id = "
                      "25833") == "PROJCS[\"ETRS89 / UTM zone 33N\"");
        CHECK(db.text("SELECT table_name, data_type, identifier, srs_id, last_change FROM "
                      "gpkg_contents") ==
              "svalbard|tiles|NPI Basiskart Svalbard|25833|2026-05-28T20:26:40.000Z");
        CHECK(db.number("SELECT min_x FROM gpkg_contents") == 369976.3899489096); // its bounds
        CHECK(db.number("SELECT max_y FROM gpkg_contents") == 9010718.76990194);
        CHECK(db.number("SELECT min_x FROM gpkg_tile_matrix_set") == -5120900.0);
        CHECK(db.number("SELECT max_y FROM gpkg_tile_matrix_set") == 9998100.0);
        CHECK(db.number("SELECT max_x FROM gpkg_tile_matrix_set") ==
              doctest::Approx(-5120900.0 + 2 * 256 * 21674.710016083973));
        CHECK(db.text("SELECT count(*), min(zoom_level), max(zoom_level) FROM gpkg_tile_matrix") ==
              "16|0|15");
        CHECK(db.text("SELECT matrix_width, matrix_height, tile_width, tile_height FROM "
                      "gpkg_tile_matrix WHERE zoom_level = 15") == "65536|32768|256|256");
        CHECK(db.number("SELECT pixel_x_size FROM gpkg_tile_matrix WHERE zoom_level = 15") ==
              21674.710016083973 / 32768);
        // GeoPackage: every level's matrix covers the matrix set's bounds exactly
        CHECK(db.text("SELECT count(*) FROM gpkg_tile_matrix AS m JOIN gpkg_tile_matrix_set AS s "
                      "USING (table_name) WHERE abs((s.max_x - s.min_x) - m.matrix_width * "
                      "m.tile_width * m.pixel_x_size) > 1e-6 OR abs((s.max_y - s.min_y) - "
                      "m.matrix_height * m.tile_height * m.pixel_y_size) > 1e-6") == "0");
        CHECK(db.rows("SELECT name FROM pragma_table_info('svalbard')") ==
              std::vector<std::string>{"id", "zoom_level", "tile_column", "tile_row", "tile_data"});
        CHECK(db.rows("SELECT table_name, column_name, extension_name, scope FROM gpkg_extensions "
                      "ORDER BY table_name") ==
              std::vector<std::string>{
                  "mapglobe_missing|NULL|mapglobe_tile_store|read-write",
                  "mapglobe_tile_info|NULL|mapglobe_tile_store|read-write",
                  "mapglobe_tile_set|NULL|mapglobe_tile_store|read-write"});
        CHECK(db.text("SELECT table_name, kind, format FROM mapglobe_tile_set") ==
              "svalbard|cache|1");
        CHECK(db.text("SELECT json_extract(entry, '$.name'), json_extract(entry, '$.format') FROM "
                      "mapglobe_tile_set") == "svalbard|jpg");
    }
    {
        st::TileStore store = st::TileStore::open(path, false);
        CHECK(store.table() == "svalbard");
        CHECK(store.kind() == st::Kind::cache);
        CHECK(store.mapglobe_file());
        const gt::TileSet back = store.tile_set();
        CHECK(back.name == "svalbard");
        CHECK(back.title == "NPI Basiskart Svalbard");
        CHECK(st::same_grid(back, svalbard));
    }
    CHECK_THROWS_AS(st::TileStore::create(path, svalbard, st::Kind::cache, NOW), st::StoreExists);
    CHECK(st::TileStore::open(path, true).table() == "svalbard"); // kept
    {
        // An empty file is being made, or was left so: a writer makes it a GeoPackage.
        const std::string empty = dir.file("empty.gpkg");
        std::ofstream(fs::path(empty)).close();
        REQUIRE(fs::file_size(empty) == 0);
        CHECK(st::TileStore::create(empty, svalbard, st::Kind::cache, NOW).table() == "svalbard");
        CHECK(st::TileStore::open(empty, true).kind() == st::Kind::cache);
    }
    gt::TileSet reserved = svalbard;
    reserved.name = "gpkg_tiles";
    CHECK_THROWS_AS(st::TileStore::create(dir.file("reserved.gpkg"), reserved, st::Kind::cache, NOW),
                    st::StoreError);
    gt::TileSet no_grid = svalbard;
    no_grid.resolution_z0 = 0.0;
    CHECK_THROWS_AS(st::TileStore::create(dir.file("nogrid.gpkg"), no_grid, st::Kind::cache, NOW),
                    st::StoreError);
    CHECK_FALSE(fs::exists(dir.path() / "reserved.gpkg"));
    CHECK_FALSE(fs::exists(dir.path() / "nogrid.gpkg"));
}

TEST_CASE("tile store: tiles, their info, and missing tiles") {
    TempDir dir("store_tiles");
    const std::string path = dir.file("osm.gpkg");
    st::TileStore store =
        st::TileStore::create(path, gt::parse_tile_set("osm", OSM), st::Kind::cache, NOW);
    st::Batch batch;
    batch.tiles.push_back(tile_write(1, 0, 1, png(256, 256, 10, 1), NOW - 100, "\"abc\"", NOW + 3600));
    batch.tiles.push_back(tile_write(2, 3, 1, png(256, 256, 20, 2), NOW));
    batch.missing.push_back({5, 1, 1});
    store.write(batch, NOW);

    st::ReadResult r = store.read({1, 0, 1}, std::nullopt, NOW);
    CHECK(r.found == st::Found::tile);
    CHECK(r.data == png(256, 256, 10, 1));
    CHECK(r.info.downloaded == NOW - 100);
    CHECK(r.info.etag == "\"abc\"");
    CHECK(r.info.expires == NOW + 3600);
    CHECK(r.info.used == NOW);
    r = store.read({2, 3, 1}, std::nullopt, NOW);
    CHECK(r.found == st::Found::tile);
    CHECK_FALSE(r.info.etag.has_value());
    CHECK_FALSE(r.info.expires.has_value());
    CHECK(store.read({1, 1, 1}, std::nullopt, NOW).found == st::Found::absent);
    r = store.read({5, 1, 1}, std::nullopt, NOW);
    CHECK(r.found == st::Found::missing);
    CHECK(r.checked == NOW);
    // After MISSING_DAYS it is asked for again
    CHECK(store.read({5, 1, 1}, std::nullopt, NOW + 30 * DAY).found == st::Found::absent);
    CHECK(store.tile_count() == 2);
    CHECK(store.missing_count() == 1);
    CHECK(store.tile_bytes() == 33 + 10 + 33 + 20);

    // A download takes a tile off the missing list; a tile written again is replaced
    batch = st::Batch{};
    batch.tiles.push_back(tile_write(5, 1, 1, png(256, 256, 1, 5), NOW + DAY));
    batch.tiles.push_back(tile_write(1, 0, 1, png(256, 256, 3, 7), NOW + DAY));
    store.write(batch, NOW + DAY);
    CHECK(store.read({5, 1, 1}, std::nullopt, NOW + DAY).found == st::Found::tile);
    CHECK(store.missing_count() == 0);
    r = store.read({1, 0, 1}, std::nullopt, NOW + DAY);
    CHECK(r.data == png(256, 256, 3, 7));
    CHECK_FALSE(r.info.etag.has_value());
    CHECK(store.tile_count() == 3);
    CHECK(store.zoom_counts() == std::map<int, std::int64_t>{{1, 1}, {2, 1}, {5, 1}});

    // A use
    batch = st::Batch{};
    batch.used.push_back({2, 3, 1});
    store.write(batch, NOW + 2 * DAY);
    CHECK(store.read({2, 3, 1}, std::nullopt, NOW + 2 * DAY).info.used == NOW + 2 * DAY);

    // Another connection reads what was written; a reader cannot write
    st::TileStore reader = st::TileStore::open(path, true);
    CHECK(reader.kind() == st::Kind::cache);
    CHECK(reader.read_only());
    CHECK(reader.read({2, 3, 1}, std::nullopt, NOW).data == png(256, 256, 20, 2));
    CHECK_THROWS_AS(reader.write(batch, NOW), st::StoreError);
    Db db(path);
    CHECK(db.text("SELECT last_change FROM gpkg_contents") == "2026-05-30T20:26:40.000Z");
}

TEST_CASE("tile store: cache_days, purging, and packages that never expire") {
    TempDir dir("store_expiry");
    st::TileStore cache = st::TileStore::create(dir.file("osm.gpkg"), gt::parse_tile_set("osm", OSM),
                                                st::Kind::cache, NOW);
    st::Batch batch;
    batch.tiles.push_back(tile_write(3, 1, 1, png(256, 256, 1), NOW - 40 * DAY));
    batch.tiles.push_back(tile_write(3, 1, 2, png(256, 256, 2), NOW - 10 * DAY));
    batch.tiles.push_back(tile_write(3, 1, 3, png(256, 256, 3), std::nullopt)); // converted
    cache.write(batch, NOW);
    st::ReadResult r = cache.read({3, 1, 1}, 30.0, NOW);
    CHECK(r.found == st::Found::expired);
    CHECK(r.data.empty()); // never shown
    CHECK(r.info.downloaded == NOW - 40 * DAY);
    CHECK(cache.read({3, 1, 1}, std::nullopt, NOW).found == st::Found::tile);
    CHECK(cache.read({3, 1, 2}, 30.0, NOW).found == st::Found::tile);
    CHECK(cache.read({3, 1, 3}, 30.0, NOW).found == st::Found::tile);
    CHECK(cache.purge(30.0, NOW) == 1);
    CHECK(cache.tile_count() == 2);
    CHECK(cache.read({3, 1, 1}, std::nullopt, NOW).found == st::Found::absent);

    const std::string package_path = dir.file("offline.gpkg");
    {
        st::TileStore package = st::TileStore::create(
            package_path, gt::parse_tile_set("offline", OFFLINE), st::Kind::package, NOW);
        write_one(package, tile_write(2, 1, 1, png(256, 256), NOW - 400 * DAY), NOW);
        CHECK(package.read({2, 1, 1}, 30.0, NOW).found == st::Found::tile);
        CHECK(package.purge(30.0, NOW) == 0);
        package.finish();
        Db db(package_path);
        CHECK(db.text("PRAGMA journal_mode") == "delete");
    }
    st::TileStore package = st::TileStore::open(package_path, false);
    CHECK(package.kind() == st::Kind::package);
    CHECK(package.read_only()); // never written once made
    CHECK_THROWS_AS(write_one(package, tile_write(2, 1, 2, png(256, 256), NOW), NOW), st::StoreError);
}

TEST_CASE("tile store: the size limit drops the least recently used tiles") {
    TempDir dir("store_trim");
    st::TileStore store = st::TileStore::create(dir.file("osm.gpkg"), gt::parse_tile_set("osm", OSM),
                                                st::Kind::cache, NOW);
    for (int i = 0; i < 10; ++i) {
        write_one(store, tile_write(4, i, 0, png(256, 256, 1000 - 33, i), NOW), NOW + i);
    }
    st::Batch use;
    use.used.push_back({4, 0, 0});
    store.write(use, NOW + 100);
    CHECK(store.tile_bytes() == 10000);
    CHECK(store.trim(20000) == 0);
    CHECK(store.trim(5000) == 6); // down to 90% of the limit: tiles 1 to 6 go
    CHECK(store.tile_bytes() == 4000);
    for (int i = 0; i < 10; ++i) {
        CAPTURE(i);
        const bool kept = i == 0 || i >= 7;
        CHECK((store.read({4, i, 0}, std::nullopt, NOW).found == st::Found::tile) == kept);
    }
    CHECK(store.trim(5000) == 0);
}

TEST_CASE("tile store: basemaps.json's entry wins over the stored one") {
    TempDir dir("store_entry");
    const std::string path = dir.file("osm.gpkg");
    {
        st::TileStore store =
            st::TileStore::create(path, gt::parse_tile_set("osm", OSM), st::Kind::cache, NOW);
        st::Batch batch;
        batch.missing.push_back({3, 1, 1});
        store.write(batch, NOW);

        std::string renamed = OSM;
        renamed.replace(renamed.find("OSM-like"), 8, "OSM, renamed");
        CHECK(store.update_entry(gt::parse_tile_set("osm", renamed)));
        CHECK(store.tile_set().title == "OSM, renamed");
        CHECK(store.missing_count() == 1);

        std::string moved = renamed;
        moved.replace(moved.find("tiles.example.org"), 17, "tiles.example.net");
        CHECK(store.update_entry(gt::parse_tile_set("osm", moved)));
        CHECK(store.missing_count() == 0); // another server: ask again

        std::string bigger = moved;
        bigger.replace(bigger.find("\"tile_size\": 256"), 16, "\"tile_size\": 512");
        CHECK_FALSE(store.update_entry(gt::parse_tile_set("osm", bigger)));
        CHECK(store.tile_set().tile_size == 256);
    }
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(store.tile_set().title == "OSM, renamed");
    CHECK(store.tile_set().url_template == "https://tiles.example.net/{z}/{x}/{y}.png");
    CHECK(store.tile_set().name == "osm");
}

TEST_CASE("tile store: WebP tiles register GeoPackage's WebP extension once") {
    TempDir dir("store_webp");
    const std::string path = dir.file("osm.gpkg");
    st::TileStore store =
        st::TileStore::create(path, gt::parse_tile_set("osm", OSM), st::Kind::cache, NOW);
    write_one(store, tile_write(1, 0, 0, png(256, 256), NOW), NOW);
    Db db(path);
    CHECK(db.text("SELECT count(*) FROM gpkg_extensions WHERE extension_name = 'gpkg_webp'") == "0");
    write_one(store, tile_write(1, 1, 0, webp(256, 256), NOW), NOW);
    write_one(store, tile_write(1, 1, 1, webp(256, 256), NOW), NOW);
    CHECK(db.rows("SELECT table_name, column_name FROM gpkg_extensions WHERE extension_name = "
                  "'gpkg_webp'") == std::vector<std::string>{"osm|tile_data"});
}

TEST_CASE("tile store: a store file's bytes open in memory") {
    TempDir dir("store_bytes");
    const std::string path = dir.file("osm.gpkg");
    {
        st::TileStore store =
            st::TileStore::create(path, gt::parse_tile_set("osm", OSM), st::Kind::cache, NOW);
        write_one(store, tile_write(1, 0, 1, png(256, 256, 5, 9), NOW), NOW);
    } // closed: the WAL is checkpointed, but the file's header still says WAL
    st::TileStore store = st::TileStore::open_bytes(read_bytes(path));
    CHECK(store.read_only());
    CHECK(store.table() == "osm");
    CHECK(store.path().empty());
    CHECK(store.read({1, 0, 1}, std::nullopt, NOW).data == png(256, 256, 5, 9));
    CHECK_THROWS_AS(st::TileStore::open_bytes(Bytes{1, 2, 3}), st::StoreError);
}

TEST_CASE("tile store: a GeoPackage made elsewhere is read as a package") {
    TempDir dir("store_foreign");
    const std::string path = dir.file("relief.gpkg");
    {
        Db db(path, true);
        make_foreign_gpkg(db);
    }
    for (const bool read_only : {true, false}) {
        CAPTURE(read_only);
        st::TileStore store = st::TileStore::open(path, read_only);
        CHECK_FALSE(store.mapglobe_file());
        CHECK(store.kind() == st::Kind::package);
        CHECK(store.read_only());
        CHECK(store.table() == "relief");
        const gt::TileSet ts = store.tile_set();
        CHECK(ts.projection == "EPSG:4326");
        CHECK(ts.top_left[0] == -180.0);
        CHECK(ts.top_left[1] == 90.0);
        CHECK(ts.resolution_z0 == 0.703125);
        CHECK(ts.matrix_size_z0[0] == 2);
        CHECK(ts.matrix_size_z0[1] == 1);
        CHECK(ts.tile_size == 256);
        CHECK(ts.min_zoom == 1);
        CHECK(ts.max_zoom == 2);
        CHECK(ts.extension == "jpg");
        CHECK(ts.title == "Shaded relief");
        CHECK(ts.kind() == gt::KIND_GEOGRAPHIC); // the globe's own grid
        const st::ReadResult r = store.read({1, 2, 1}, 30.0, NOW);
        CHECK(r.found == st::Found::tile);
        CHECK(r.data == jpeg(256, 256));
        CHECK_FALSE(r.info.downloaded.has_value());
        CHECK(store.read({2, 0, 0}, 30.0, NOW).found == st::Found::absent);
        CHECK_THROWS_AS(write_one(store, tile_write(1, 0, 0, jpeg(256, 256), NOW), NOW),
                        st::StoreError);
    }

    // Levels that do not halve the resolution
    const std::string odd = dir.file("odd.gpkg");
    {
        Db db(odd, true);
        make_foreign_gpkg(db, "0.1");
    }
    CHECK_THROWS_AS(st::TileStore::open(odd, true), st::StoreError);

    // Two tile tables: one must be named
    {
        Db db(path, true);
        db.exec("INSERT INTO gpkg_contents VALUES ('other', 'tiles', 'Other', '', NULL, -180, -90, "
                "180, 90, 4326); INSERT INTO gpkg_tile_matrix_set VALUES ('other', 4326, -180, -90, "
                "180, 90); INSERT INTO gpkg_tile_matrix VALUES ('other', 0, 2, 1, 256, 256, "
                "0.703125, 0.703125); CREATE TABLE other (id INTEGER PRIMARY KEY, zoom_level "
                "INTEGER, tile_column INTEGER, tile_row INTEGER, tile_data BLOB)");
    }
    CHECK_THROWS_AS(st::TileStore::open(path, true), st::StoreError);
    CHECK(st::TileStore::open(path, true, "other").tile_set().min_zoom == 0);
    CHECK(st::TileStore::open(path, true, "relief").tile_set().min_zoom == 1);
    CHECK_THROWS_AS(st::TileStore::open(path, true, "nothing"), st::StoreError);

    // Not a GeoPackage
    const std::string plain = dir.file("plain.sqlite");
    {
        Db db(plain, true);
        db.exec("CREATE TABLE t (a)");
    }
    CHECK_THROWS_AS(st::TileStore::open(plain, true), st::StoreError);
    write_bytes(dir.path() / "text.gpkg", Bytes{'h', 'e', 'l', 'l', 'o'});
    CHECK_THROWS_AS(st::TileStore::open(dir.file("text.gpkg"), true), st::StoreError);
    CHECK_THROWS_AS(st::TileStore::open(dir.file("none.gpkg"), true), st::StoreError);
}

TEST_CASE("tile store: a folder converts into a cache, with the files' times") {
    TempDir dir("store_convert");
    const fs::path folder = dir.path() / "osm";
    const std::int64_t mtime = NOW - 5 * DAY;
    const auto put = [&](const std::string& name, const Bytes& data) {
        write_bytes(folder / name, data);
        fs::last_write_time(folder / name, file_time(mtime));
    };
    put("0/0/0.png", png(256, 256, 1, 1));
    put("1/0/1.png", png(256, 256, 2, 2)); // z/y/x: zoom 1, row 0, column 1
    put("1/1/0.jpg", jpeg(256, 256));      // a JPEG among PNGs
    put("1/1/5.png", png(256, 256));       // outside the matrix
    put("20/0/0.png", png(256, 256));      // outside the zooms (0 to 19)
    put("readme.txt", Bytes{'r'});         // not a zoom folder
    put("1/0/notes.txt", Bytes{'n'});      // not a tile's name
    put("1/0/7.png.part", png(256, 256));  // a download that was never finished
    put("2/0/0.png", Bytes{'n', 'o'});     // not an image
    const gt::TileSet osm = gt::parse_tile_set("osm", OSM);
    const std::string path = dir.file("osm.gpkg");
    const st::ConvertReport report = st::convert_folder(folder.generic_string(), osm, path, NOW);
    CHECK(report.tiles == 3);
    CHECK(report.skipped.size() == 6);
    {
        Db db(path);
        CHECK(db.text("PRAGMA journal_mode") == "delete");
    }
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(store.kind() == st::Kind::cache);
    st::ReadResult r = store.read({1, 1, 0}, std::nullopt, NOW);
    CHECK(r.data == png(256, 256, 2, 2));
    CHECK(r.info.downloaded == mtime);
    CHECK(store.read({1, 0, 1}, std::nullopt, NOW).data == jpeg(256, 256));
    CHECK(store.read({0, 0, 0}, std::nullopt, NOW).found == st::Found::tile);
    CHECK(store.read({1, 0, 1}, 4.0, NOW).found == st::Found::expired); // 5 days old

    // Without a URL, a package without download times
    const std::string offline_path = dir.file("offline.gpkg");
    const st::ConvertReport offline = st::convert_folder(
        folder.generic_string(), gt::parse_tile_set("offline", OFFLINE), offline_path, NOW);
    CHECK(offline.tiles == 3);
    st::TileStore package = st::TileStore::open(offline_path, true);
    CHECK(package.kind() == st::Kind::package);
    CHECK_FALSE(package.read({1, 1, 0}, 1.0, NOW).info.downloaded.has_value());
    CHECK_THROWS_AS(st::convert_folder(dir.file("nothing"), osm, dir.file("x.gpkg"), NOW),
                    st::StoreError);
}

TEST_CASE("tile store: an MBTiles file imports as a package, its rows flipped") {
    TempDir dir("store_mbtiles");
    const std::string mbtiles = dir.file("test.mbtiles");
    {
        Db db(mbtiles, true);
        db.exec("CREATE TABLE metadata (name TEXT, value TEXT); CREATE TABLE tiles (zoom_level "
                "INTEGER, tile_column INTEGER, tile_row INTEGER, tile_data BLOB);"
                "INSERT INTO metadata VALUES ('name', 'Test map'), ('format', 'png'), "
                "('bounds', '-180,-85.0511287798066,180,85.0511287798066'), "
                "('attribution', 'Test data')");
        db.insert_tile("tiles", 0, 0, 0, png(256, 256, 1, 0));
        db.insert_tile("tiles", 1, 0, 0, png(256, 256, 1, 1)); // the bottom row: y = 1
        db.insert_tile("tiles", 1, 1, 1, png(256, 256, 1, 2)); // the top row: y = 0
        db.insert_tile("tiles", 1, 2, 0, png(256, 256, 1, 3)); // outside the matrix
    }
    const std::string path = dir.file("test.gpkg");
    const st::ConvertReport report = st::import_mbtiles(mbtiles, "test", path, NOW);
    CHECK(report.tiles == 3);
    CHECK(report.skipped.size() == 1);
    st::TileStore store = st::TileStore::open(path, true);
    CHECK(store.kind() == st::Kind::package);
    const gt::TileSet ts = store.tile_set();
    CHECK(ts.name == "test");
    CHECK(ts.title == "Test map");
    CHECK(ts.attribution == "Test data");
    CHECK(ts.kind() == gt::KIND_MERCATOR);
    CHECK(ts.max_zoom == 1);
    CHECK(store.read({1, 0, 1}, std::nullopt, NOW).data == png(256, 256, 1, 1));
    CHECK(store.read({1, 1, 0}, std::nullopt, NOW).data == png(256, 256, 1, 2));
    CHECK(store.read({0, 0, 0}, std::nullopt, NOW).data == png(256, 256, 1, 0));
    {
        Db db(path);
        CHECK(db.number("SELECT max_x FROM gpkg_contents") == doctest::Approx(gt::MERCATOR_HALF));
        CHECK(db.number("SELECT min_y FROM gpkg_contents") == doctest::Approx(-gt::MERCATOR_HALF));
    }

    const std::string vector_tiles = dir.file("vector.mbtiles");
    {
        Db db(vector_tiles, true);
        db.exec("CREATE TABLE metadata (name TEXT, value TEXT); CREATE TABLE tiles (zoom_level "
                "INTEGER, tile_column INTEGER, tile_row INTEGER, tile_data BLOB);"
                "INSERT INTO metadata VALUES ('format', 'pbf')");
    }
    CHECK_THROWS_AS(st::import_mbtiles(vector_tiles, "vector", dir.file("vector.gpkg"), NOW),
                    st::StoreError);
}
