#include <mapglobe/core/globe_tile_store.hpp>

#include <mapglobe/core/py.hpp>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <string_view>
#include <tuple>

namespace mapglobe::tile_store {

namespace fs = std::filesystem;
namespace gt = globe_tiles;
using ordered_json = nlohmann::ordered_json;

const char* const EXTENSION = "mapglobe_tile_store";

const char* kind_text(Kind kind) {
    return kind == Kind::cache ? "cache" : "package";
}

namespace {

constexpr const char* EXTENSION_DEFINITION = "MapGlobe's docs/tile-store.md, section 3.2";
constexpr const char* WEBP_DEFINITION = "http://www.geopackage.org/spec/#extension_tiles_webp";
constexpr const char* MAPGLOBE_TABLES[] = {"mapglobe_tile_set", "mapglobe_tile_info",
                                           "mapglobe_missing"};
constexpr int MAX_ZOOM = 30;
constexpr std::size_t CONVERT_BATCH = 256;
#ifdef __EMSCRIPTEN__
// Emscripten gives each connection its own copy of a mapped file, so WAL's shared memory
// would not be shared. The browser writes no store files (docs/tile-store.md, section 1);
// its build (and its tests) use the rollback journal, which a single thread can share.
constexpr const char* CACHE_JOURNAL = "DELETE";
#else
constexpr const char* CACHE_JOURNAL = "WAL";
#endif

// The GeoPackage 1.4 tables MapGlobe's files use, as the standard defines them.
constexpr const char* GPKG_SCHEMA = R"sql(
CREATE TABLE gpkg_spatial_ref_sys (
  srs_name TEXT NOT NULL,
  srs_id INTEGER NOT NULL PRIMARY KEY,
  organization TEXT NOT NULL,
  organization_coordsys_id INTEGER NOT NULL,
  definition TEXT NOT NULL,
  description TEXT
);
CREATE TABLE gpkg_contents (
  table_name TEXT NOT NULL PRIMARY KEY,
  data_type TEXT NOT NULL,
  identifier TEXT UNIQUE,
  description TEXT DEFAULT '',
  last_change DATETIME NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ','now')),
  min_x DOUBLE,
  min_y DOUBLE,
  max_x DOUBLE,
  max_y DOUBLE,
  srs_id INTEGER,
  CONSTRAINT fk_gc_r_srs_id FOREIGN KEY (srs_id) REFERENCES gpkg_spatial_ref_sys(srs_id)
);
CREATE TABLE gpkg_tile_matrix_set (
  table_name TEXT NOT NULL PRIMARY KEY,
  srs_id INTEGER NOT NULL,
  min_x DOUBLE NOT NULL,
  min_y DOUBLE NOT NULL,
  max_x DOUBLE NOT NULL,
  max_y DOUBLE NOT NULL,
  CONSTRAINT fk_gtms_table_name FOREIGN KEY (table_name) REFERENCES gpkg_contents(table_name),
  CONSTRAINT fk_gtms_srs FOREIGN KEY (srs_id) REFERENCES gpkg_spatial_ref_sys (srs_id)
);
CREATE TABLE gpkg_tile_matrix (
  table_name TEXT NOT NULL,
  zoom_level INTEGER NOT NULL,
  matrix_width INTEGER NOT NULL,
  matrix_height INTEGER NOT NULL,
  tile_width INTEGER NOT NULL,
  tile_height INTEGER NOT NULL,
  pixel_x_size DOUBLE NOT NULL,
  pixel_y_size DOUBLE NOT NULL,
  CONSTRAINT pk_ttm PRIMARY KEY (table_name, zoom_level),
  CONSTRAINT fk_tmm_table_name FOREIGN KEY (table_name) REFERENCES gpkg_contents(table_name)
);
CREATE TABLE gpkg_extensions (
  table_name TEXT,
  column_name TEXT,
  extension_name TEXT NOT NULL,
  definition TEXT NOT NULL,
  scope TEXT NOT NULL,
  CONSTRAINT ge_tce UNIQUE (table_name, column_name, extension_name)
);
)sql";

// MapGlobe's own tables (docs/tile-store.md, section 3.2).
constexpr const char* MAPGLOBE_SCHEMA = R"sql(
CREATE TABLE mapglobe_tile_set (
  table_name TEXT NOT NULL PRIMARY KEY,
  kind TEXT NOT NULL,
  entry TEXT NOT NULL,
  format INTEGER NOT NULL
);
CREATE TABLE mapglobe_tile_info (
  zoom_level INTEGER NOT NULL,
  tile_column INTEGER NOT NULL,
  tile_row INTEGER NOT NULL,
  downloaded INTEGER,
  etag TEXT,
  expires INTEGER,
  used INTEGER NOT NULL,
  PRIMARY KEY (zoom_level, tile_column, tile_row)
) WITHOUT ROWID;
CREATE INDEX mapglobe_tile_info_used ON mapglobe_tile_info (used);
CREATE TABLE mapglobe_missing (
  zoom_level INTEGER NOT NULL,
  tile_column INTEGER NOT NULL,
  tile_row INTEGER NOT NULL,
  checked INTEGER NOT NULL,
  PRIMARY KEY (zoom_level, tile_column, tile_row)
) WITHOUT ROWID;
)sql";

// ----------------------------------------------------------------- text and paths

std::string lower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string upper(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return text;
}

bool all_digits(const std::string& text) {
    return !text.empty() && text.size() <= 9 &&
           std::all_of(text.begin(), text.end(),
                       [](char c) { return c >= '0' && c <= '9'; });
}

/// Paths are UTF-8 text everywhere in MapGlobe (std::filesystem would read a plain
/// std::string in the ANSI code page on Windows).
fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

std::string path_text(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

/// An SQL identifier, quoted.
std::string quote(const std::string& name) {
    std::string out = "\"";
    for (const char c : name) {
        if (c == '"') {
            out += '"';
        }
        out += c;
    }
    return out + "\"";
}

/// A file's modification time in Unix seconds.
std::int64_t unix_time(fs::file_time_type time) {
    using namespace std::chrono;
    const auto system = system_clock::now() + (time - fs::file_time_type::clock::now());
    return round<seconds>(system.time_since_epoch()).count();
}

std::vector<std::uint8_t> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>());
}

// ----------------------------------------------------------------- SQLite

[[noreturn]] void fail(sqlite3* db, const std::string& what) {
    std::string message;
    const char* file = db ? sqlite3_db_filename(db, "main") : nullptr;
    if (file && *file) {
        message = std::string(file) + ": ";
    }
    message += what;
    if (db) {
        message += ": ";
        message += sqlite3_errmsg(db);
    }
    throw StoreError(message);
}

void exec(sqlite3* db, const std::string& sql) {
    char* error = nullptr;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error ? error : "error";
        sqlite3_free(error);
        const char* file = sqlite3_db_filename(db, "main");
        throw StoreError((file && *file ? std::string(file) + ": " : std::string()) + message);
    }
}

sqlite3* open_connection(const std::string& path, int flags) {
    sqlite3* db = nullptr;
    const int rc = sqlite3_open_v2(path.c_str(), &db, flags, nullptr);
    if (rc != SQLITE_OK) {
        const std::string message = db ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
        sqlite3_close_v2(db);
        throw StoreError(path + ": cannot open: " + message);
    }
    sqlite3_busy_timeout(db, BUSY_TIMEOUT_MS);
    return db;
}

class Statement {
public:
    Statement(sqlite3* db, const std::string& sql) : db_(db) {
        if (sqlite3_prepare_v2(db, sql.c_str(), static_cast<int>(sql.size()), &stmt_, nullptr) !=
            SQLITE_OK) {
            fail(db, "cannot prepare " + sql);
        }
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    ~Statement() { sqlite3_finalize(stmt_); }

    /// Ready for new values (after a run, or one that failed).
    Statement& reset() {
        sqlite3_reset(stmt_);
        sqlite3_clear_bindings(stmt_);
        return *this;
    }
    Statement& bind(int i, std::int64_t value) {
        return check(sqlite3_bind_int64(stmt_, i, value));
    }
    Statement& bind(int i, int value) { return bind(i, static_cast<std::int64_t>(value)); }
    Statement& bind(int i, double value) { return check(sqlite3_bind_double(stmt_, i, value)); }
    Statement& bind(int i, const std::string& value) {
        return check(sqlite3_bind_text(stmt_, i, value.data(), static_cast<int>(value.size()),
                                       SQLITE_TRANSIENT));
    }
    Statement& bind(int i, const char* value) { return bind(i, std::string(value)); }
    Statement& bind(int i, std::span<const std::uint8_t> value) {
        return check(sqlite3_bind_blob64(stmt_, i, value.data(), value.size(), SQLITE_TRANSIENT));
    }
    Statement& bind_null(int i) { return check(sqlite3_bind_null(stmt_, i)); }
    Statement& bind(int i, const std::optional<std::int64_t>& value) {
        return value ? bind(i, *value) : bind_null(i);
    }
    Statement& bind(int i, const std::optional<std::string>& value) {
        return value ? bind(i, *value) : bind_null(i);
    }
    /// z, x, y into ?i, ?i+1, ?i+2 (zoom_level, tile_column, tile_row).
    Statement& bind_key(int i, const TileKey& key) {
        return bind(i, key.z).bind(i + 1, key.x).bind(i + 2, key.y);
    }

    /// One step: true when it gave a row.
    bool step() {
        const int rc = sqlite3_step(stmt_);
        if (rc == SQLITE_ROW) {
            return true;
        }
        if (rc == SQLITE_DONE) {
            return false;
        }
        fail(db_, std::string("cannot run ") + sqlite3_sql(stmt_));
    }
    /// Run to the end, then reset.
    void run() {
        while (step()) {
        }
        reset();
    }

    bool null(int i) const { return sqlite3_column_type(stmt_, i) == SQLITE_NULL; }
    std::int64_t integer(int i) const { return sqlite3_column_int64(stmt_, i); }
    double real(int i) const { return sqlite3_column_double(stmt_, i); }
    std::string text(int i) const {
        const unsigned char* t = sqlite3_column_text(stmt_, i);
        return t ? std::string(reinterpret_cast<const char*>(t),
                               static_cast<std::size_t>(sqlite3_column_bytes(stmt_, i)))
                 : std::string();
    }
    std::vector<std::uint8_t> blob(int i) const {
        const auto* b = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt_, i));
        const int n = sqlite3_column_bytes(stmt_, i);
        return b ? std::vector<std::uint8_t>(b, b + n) : std::vector<std::uint8_t>();
    }
    std::optional<std::int64_t> optional_integer(int i) const {
        return null(i) ? std::nullopt : std::optional<std::int64_t>(integer(i));
    }
    std::optional<std::string> optional_text(int i) const {
        return null(i) ? std::nullopt : std::optional<std::string>(text(i));
    }

private:
    Statement& check(int rc) {
        if (rc != SQLITE_OK) {
            fail(db_, "cannot bind a value");
        }
        return *this;
    }

    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
};

/// BEGIN IMMEDIATE ... COMMIT, rolled back unless committed.
class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { exec(db, "BEGIN IMMEDIATE"); }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    ~Transaction() {
        if (!done_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    void commit() {
        exec(db_, "COMMIT");
        done_ = true;
    }

private:
    sqlite3* db_;
    bool done_ = false;
};

bool has_table(sqlite3* db, const std::string& name) {
    Statement s(db, "SELECT 1 FROM sqlite_master WHERE type IN ('table', 'view') AND name = ?");
    s.bind(1, name);
    return s.step();
}

// ----------------------------------------------------------------- entries

/// The tile set's entry with its name, as MapGlobe's table keeps it.
ordered_json entry_json(const gt::TileSet& ts) {
    ordered_json entry = ordered_json::parse(gt::tile_set_entry(ts));
    if (!entry.is_object()) {
        throw StoreError(ts.name + ": its entry is not a JSON object");
    }
    entry["name"] = ts.name;
    return entry;
}

void check_grid(const gt::TileSet& ts, const std::string& where) {
    if (!(ts.tile_size > 0) || !(ts.resolution_z0 > 0.0) || ts.matrix_size_z0[0] < 1 ||
        ts.matrix_size_z0[1] < 1 || ts.min_zoom < 0 || ts.max_zoom < ts.min_zoom ||
        ts.max_zoom > MAX_ZOOM || !std::isfinite(ts.top_left[0]) ||
        !std::isfinite(ts.top_left[1]) || !std::isfinite(ts.resolution_z0)) {
        throw StoreError(where + ": " + ts.name + " is not a tile grid");
    }
}

void check_name(const std::string& name, const std::string& where) {
    const std::string n = lower(name);
    for (const char* reserved : {"gpkg_", "sqlite_", "rtree_", "mapglobe_"}) {
        if (n.rfind(reserved, 0) == 0) {
            throw StoreError(where + ": the name " + name + " is reserved in a GeoPackage");
        }
    }
    if (name.empty()) {
        throw StoreError(where + ": a tile set needs a name");
    }
}

/// The bounds for gpkg_contents: the entry's "bounds" (four numbers), else the matrix's.
std::array<double, 4> content_bounds(const ordered_json& entry, const gt::TileSet& ts) {
    const auto found = entry.find("bounds");
    if (found != entry.end() && found->is_array() && found->size() == 4 &&
        std::all_of(found->begin(), found->end(), [](const auto& v) { return v.is_number(); })) {
        return {(*found)[0].get<double>(), (*found)[1].get<double>(), (*found)[2].get<double>(),
                (*found)[3].get<double>()};
    }
    return matrix_bounds(ts);
}

} // namespace

// ----------------------------------------------------------------- the format

int epsg_code(const std::string& projection) {
    const std::string p = upper(projection);
    if (p == "CRS:84") {
        return 4326;
    }
    if (p.rfind("EPSG:", 0) != 0 || !all_digits(p.substr(5))) {
        return 0;
    }
    const int code = std::stoi(p.substr(5));
    return code == 900913 || code == 3785 ? 3857 : code;
}

std::array<double, 4> matrix_bounds(const gt::TileSet& ts) {
    const double width = ts.matrix_size_z0[0] * ts.tile_size * ts.resolution_z0;
    const double height = ts.matrix_size_z0[1] * ts.tile_size * ts.resolution_z0;
    return {ts.top_left[0], ts.top_left[1] - height, ts.top_left[0] + width, ts.top_left[1]};
}

bool same_grid(const gt::TileSet& a, const gt::TileSet& b) {
    const auto close = [](double u, double v) {
        return std::abs(u - v) <= 1e-9 * std::max({1.0, std::abs(u), std::abs(v)});
    };
    const int ca = epsg_code(a.projection);
    const int cb = epsg_code(b.projection);
    const bool same_crs = (ca != 0 || cb != 0) ? ca == cb : upper(a.projection) == upper(b.projection);
    return same_crs && close(a.top_left[0], b.top_left[0]) && close(a.top_left[1], b.top_left[1]) &&
           close(a.resolution_z0, b.resolution_z0) &&
           a.matrix_size_z0[0] == b.matrix_size_z0[0] &&
           a.matrix_size_z0[1] == b.matrix_size_z0[1] && a.tile_size == b.tile_size;
}

std::string image_type(std::span<const std::uint8_t> d) {
    static constexpr std::uint8_t PNG[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (d.size() >= 8 && std::equal(std::begin(PNG), std::end(PNG), d.begin())) {
        return "png";
    }
    if (d.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) {
        return "jpg";
    }
    if (d.size() >= 12 && std::memcmp(d.data(), "RIFF", 4) == 0 &&
        std::memcmp(d.data() + 8, "WEBP", 4) == 0) {
        return "webp";
    }
    return "";
}

std::optional<std::array<int, 2>> image_size(std::span<const std::uint8_t> d) {
    const auto be16 = [&](std::size_t i) { return d[i] << 8 | d[i + 1]; };
    const auto le16 = [&](std::size_t i) { return d[i] | d[i + 1] << 8; };
    const std::string type = image_type(d);
    if (type == "png") {
        if (d.size() < 24 || std::memcmp(d.data() + 12, "IHDR", 4) != 0) {
            return std::nullopt;
        }
        const auto be32 = [&](std::size_t i) {
            return static_cast<int>(static_cast<std::uint32_t>(d[i]) << 24 | d[i + 1] << 16 |
                                    d[i + 2] << 8 | d[i + 3]);
        };
        return std::array<int, 2>{be32(16), be32(20)};
    }
    if (type == "jpg") {
        std::size_t i = 2;
        while (i + 4 <= d.size()) {
            if (d[i] != 0xFF) {
                return std::nullopt;
            }
            const std::uint8_t marker = d[i + 1];
            if (marker == 0xFF) { // fill byte
                i += 1;
                continue;
            }
            if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) { // no length
                i += 2;
                continue;
            }
            const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 &&
                               marker != 0xC8 && marker != 0xCC;
            if (frame) {
                if (i + 9 > d.size()) {
                    return std::nullopt;
                }
                return std::array<int, 2>{be16(i + 7), be16(i + 5)};
            }
            i += 2 + static_cast<std::size_t>(be16(i + 2));
        }
        return std::nullopt;
    }
    if (type == "webp" && d.size() >= 30) {
        if (std::memcmp(d.data() + 12, "VP8 ", 4) == 0) {
            return std::array<int, 2>{le16(26) & 0x3FFF, le16(28) & 0x3FFF};
        }
        if (std::memcmp(d.data() + 12, "VP8L", 4) == 0) {
            const std::uint32_t bits = static_cast<std::uint32_t>(d[21]) | d[22] << 8 |
                                       d[23] << 16 | static_cast<std::uint32_t>(d[24]) << 24;
            return std::array<int, 2>{static_cast<int>(bits & 0x3FFF) + 1,
                                      static_cast<int>(bits >> 14 & 0x3FFF) + 1};
        }
        if (std::memcmp(d.data() + 12, "VP8X", 4) == 0) {
            return std::array<int, 2>{(d[24] | d[25] << 8 | d[26] << 16) + 1,
                                      (d[27] | d[28] << 8 | d[29] << 16) + 1};
        }
    }
    return std::nullopt;
}

// ----------------------------------------------------------------- the rules

bool expired(const TileInfo& info, std::optional<double> cache_days, std::int64_t now) {
    return info.downloaded && cache_days &&
           static_cast<double>(*info.downloaded) <
               static_cast<double>(now) - *cache_days * static_cast<double>(DAY);
}

bool still_missing(std::int64_t checked, std::int64_t now) {
    return now - checked < MISSING_DAYS * DAY;
}

bool use_is_old(std::int64_t used, std::int64_t now) {
    return now - used >= DAY;
}

namespace {

/// Days since 1970-01-01 of a date in the proleptic Gregorian calendar (H. Hinnant).
std::int64_t days_from_civil(std::int64_t y, int m, int d) {
    if (m <= 2) {
        y -= 1;
    }
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/// A number of `count` digits at text[at], or -1.
int digits_at(const std::string& text, std::size_t at, std::size_t count) {
    if (at + count > text.size()) {
        return -1;
    }
    int value = 0;
    for (std::size_t i = at; i < at + count; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return -1;
        }
        value = value * 10 + (text[i] - '0');
    }
    return value;
}

} // namespace

std::optional<std::int64_t> parse_http_date(const std::string& text) {
    // IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT"
    static constexpr const char* DAYS[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    static constexpr const char* MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                             "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (text.size() != 29 || text.compare(3, 2, ", ") != 0 || text[7] != ' ' ||
        text[11] != ' ' || text[16] != ' ' || text[19] != ':' || text[22] != ':' ||
        text.compare(25, 4, " GMT") != 0 ||
        std::none_of(std::begin(DAYS), std::end(DAYS),
                     [&](const char* day) { return text.compare(0, 3, day) == 0; })) {
        return std::nullopt;
    }
    int month = 0;
    for (int m = 0; m < 12; ++m) {
        if (text.compare(8, 3, MONTHS[m]) == 0) {
            month = m + 1;
        }
    }
    const int day = digits_at(text, 5, 2);
    const int year = digits_at(text, 12, 4);
    const int hour = digits_at(text, 17, 2);
    const int minute = digits_at(text, 20, 2);
    const int second = digits_at(text, 23, 2);
    if (month == 0 || day < 1 || day > 31 || year < 0 || hour < 0 || hour > 23 || minute < 0 ||
        minute > 59 || second < 0 || second > 60) {
        return std::nullopt;
    }
    return days_from_civil(year, month, day) * DAY + hour * 3600 + minute * 60 + second;
}

std::optional<std::int64_t> expires_from(const std::string& cache_control,
                                         const std::string& expires, std::int64_t now) {
    // Cache-Control: max-age=N among comma-separated directives
    std::size_t at = 0;
    const std::string cc = lower(cache_control);
    while (at <= cc.size()) {
        std::size_t end = cc.find(',', at);
        if (end == std::string::npos) {
            end = cc.size();
        }
        std::string directive = cc.substr(at, end - at);
        directive.erase(0, directive.find_first_not_of(" \t"));
        directive.erase(directive.find_last_not_of(" \t") + 1);
        if (directive.rfind("max-age=", 0) == 0) {
            std::string value = directive.substr(8);
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            if (all_digits(value)) {
                return now + std::stoll(value);
            }
        }
        at = end + 1;
    }
    std::string e = expires;
    e.erase(0, e.find_first_not_of(" \t"));
    e.erase(e.find_last_not_of(" \t") + 1);
    if (e.empty()) {
        return std::nullopt;
    }
    // An invalid date (especially "0") means a time in the past (RFC 9111, 5.3).
    const std::optional<std::int64_t> date = parse_http_date(e);
    return date ? *date : now;
}

// ----------------------------------------------------------------- the store

struct TileStore::Impl {
    sqlite3* db = nullptr;
    std::string path;
    std::string table;
    Kind kind = Kind::package;
    bool read_only = true;
    bool mapglobe = false;
    std::optional<CoverageValues> coverage; // a gridded coverage made elsewhere: the file's values
    bool tile_ancillary = false;            // ... with gpkg_2d_gridded_tile_ancillary
    std::optional<gt::TileSet> coverage_grid;            // ... its grid and zoom levels
    std::optional<std::array<double, 4>> coverage_bounds; // ... and gpkg_contents' bounds
    std::string entry;
    std::optional<bool> webp_registered;
    std::map<std::string, std::unique_ptr<Statement>> statements;

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl() {
        statements.clear(); // finalized before the connection closes
        if (db) {
            sqlite3_close_v2(db);
        }
    }

    /// A prepared statement, reset and ready for values.
    Statement& sql(const std::string& text) {
        auto& slot = statements[text];
        if (!slot) {
            slot = std::make_unique<Statement>(db, text);
        }
        return slot->reset();
    }

    std::string where() const { return path.empty() ? std::string("(in memory)") : path; }

    void must_write() const {
        if (read_only) {
            throw StoreError(where() + ": the file is read-only (" + kind_text(kind) + ")");
        }
    }
};

TileStore::TileStore(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
TileStore::TileStore(TileStore&&) noexcept = default;
TileStore& TileStore::operator=(TileStore&&) noexcept = default;
TileStore::~TileStore() = default;

namespace {

constexpr const char* COVERAGE_TYPE = "2d-gridded-coverage";

/// A gridded coverage's values (GeoPackage's elevation extension): datatype, scale,
/// offset, data_null and grid_cell_encoding, from gpkg_2d_gridded_coverage_ancillary. A
/// file without a row for the table has the defaults.
ordered_json coverage_json(sqlite3* db, const std::string& table) {
    ordered_json c = ordered_json::object();
    c["datatype"] = "integer";
    c["scale"] = 1.0;
    c["offset"] = 0.0;
    if (!has_table(db, "gpkg_2d_gridded_coverage_ancillary")) {
        return c;
    }
    Statement s(db, "SELECT datatype, scale, \"offset\", data_null, grid_cell_encoding FROM "
                    "gpkg_2d_gridded_coverage_ancillary WHERE tile_matrix_set_name = ?");
    s.bind(1, table);
    if (s.step()) {
        if (!s.null(0)) {
            c["datatype"] = s.text(0);
        }
        if (!s.null(1)) {
            c["scale"] = s.real(1);
        }
        if (!s.null(2)) {
            c["offset"] = s.real(2);
        }
        if (!s.null(3)) {
            c["data_null"] = s.real(3);
        }
        if (!s.null(4)) {
            c["grid_cell_encoding"] = s.text(4);
        }
    }
    return c;
}

/// The entry of a GeoPackage made elsewhere (docs/tile-store.md, section 3.3).
std::string derived_entry(sqlite3* db, const std::string& table, const std::string& where) {
    const auto refuse = [&](const std::string& why) -> StoreError {
        return StoreError(where + ": " + table + " " + why);
    };
    ordered_json entry = ordered_json::object();
    Statement contents(db, "SELECT identifier, srs_id, min_x, min_y, max_x, max_y, data_type "
                           "FROM gpkg_contents WHERE table_name = ?");
    contents.bind(1, table);
    if (!contents.step()) {
        throw refuse("is not in gpkg_contents");
    }
    entry["title"] = contents.null(0) ? table : contents.text(0);
    const std::int64_t srs_id = contents.integer(1);
    std::optional<std::array<double, 4>> bounds;
    if (!contents.null(2) && !contents.null(3) && !contents.null(4) && !contents.null(5)) {
        bounds = std::array<double, 4>{contents.real(2), contents.real(3), contents.real(4),
                                       contents.real(5)};
    }
    std::string projection;
    Statement srs(db, "SELECT organization, organization_coordsys_id FROM gpkg_spatial_ref_sys "
                      "WHERE srs_id = ?");
    srs.bind(1, srs_id);
    if (srs.step() && upper(srs.text(0)) == "EPSG") {
        projection = "EPSG:" + std::to_string(srs.integer(1));
    }
    entry["projection"] = projection;

    Statement set(db, "SELECT min_x, max_y FROM gpkg_tile_matrix_set WHERE table_name = ?");
    set.bind(1, table);
    if (!set.step()) {
        throw refuse("has no tile matrix set");
    }
    entry["top_left"] = {set.real(0), set.real(1)};

    Statement matrix(db, "SELECT zoom_level, matrix_width, matrix_height, tile_width, tile_height, "
                         "pixel_x_size FROM gpkg_tile_matrix WHERE table_name = ? ORDER BY "
                         "zoom_level");
    matrix.bind(1, table);
    int min_zoom = -1;
    int max_zoom = -1;
    int tile_size = 0;
    double resolution_z0 = 0.0;
    std::int64_t w0 = 0;
    std::int64_t h0 = 0;
    while (matrix.step()) {
        const int z = static_cast<int>(matrix.integer(0));
        if (z < 0 || z > MAX_ZOOM || matrix.integer(3) != matrix.integer(4) ||
            matrix.integer(3) <= 0) {
            throw refuse("has a zoom level MapGlobe cannot use (" + std::to_string(z) + ")");
        }
        const std::int64_t scale = std::int64_t{1} << z;
        const double res0 = matrix.real(5) * static_cast<double>(scale);
        if (min_zoom < 0) {
            min_zoom = z;
            tile_size = static_cast<int>(matrix.integer(3));
            resolution_z0 = res0;
            if (matrix.integer(1) % scale != 0 || matrix.integer(2) % scale != 0) {
                throw refuse("has a matrix that is not 2^z times a whole one");
            }
            w0 = matrix.integer(1) / scale;
            h0 = matrix.integer(2) / scale;
        } else if (matrix.integer(3) != tile_size ||
                   std::abs(res0 - resolution_z0) > 1e-9 * resolution_z0 ||
                   matrix.integer(1) != w0 * scale || matrix.integer(2) != h0 * scale) {
            throw refuse("has zoom levels that do not halve the resolution");
        }
        max_zoom = z;
    }
    if (min_zoom < 0) {
        throw refuse("has no zoom levels");
    }
    entry["resolution_z0"] = resolution_z0;
    entry["matrix_size_z0"] = {w0, h0};
    entry["tile_size"] = tile_size;
    entry["min_zoom"] = min_zoom;
    entry["max_zoom"] = max_zoom;
    Statement first(db, "SELECT tile_data FROM " + quote(table) + " LIMIT 1");
    std::string type = first.step() ? image_type(first.blob(0)) : std::string();
    entry["format"] = type.empty() ? "png" : type;
    if (contents.text(6) == COVERAGE_TYPE) {
        // Heights: the height layer reads these
        entry["encoding"] = "gpkg_coverage";
        entry["coverage"] = coverage_json(db, table);
    }
    if (bounds) {
        entry["bounds"] = {(*bounds)[0], (*bounds)[1], (*bounds)[2], (*bounds)[3]};
    }
    entry["name"] = table;
    return entry.dump();
}

/// Read what a file is: MapGlobe's tables, or else the GeoPackage's own.
void load(TileStore::Impl& impl, const std::string& table) {
    sqlite3* db = impl.db;
    if (!has_table(db, "gpkg_contents")) {
        throw StoreError(impl.where() + ": not a GeoPackage");
    }
    impl.mapglobe = has_table(db, "mapglobe_tile_set");
    if (impl.mapglobe) {
        Statement s(db, "SELECT table_name, kind, entry, format FROM mapglobe_tile_set ORDER BY "
                        "table_name");
        bool chosen = false;
        while (s.step()) {
            if (table.empty() || s.text(0) == table) {
                impl.table = s.text(0);
                impl.kind = s.text(1) == "cache" ? Kind::cache : Kind::package;
                impl.entry = s.text(2);
                if (s.integer(3) > FORMAT) {
                    impl.read_only = true; // a newer format: read its tiles only
                }
                chosen = true;
                break;
            }
        }
        if (!chosen) {
            throw StoreError(impl.where() + ": no tile set " + (table.empty() ? "" : table + " ") +
                             "in it");
        }
        if (impl.kind == Kind::package) {
            impl.read_only = true;
        }
        return;
    }
    // Made elsewhere: a package
    impl.kind = Kind::package;
    impl.read_only = true;
    std::vector<std::string> tables;
    std::vector<std::string> coverages;
    Statement s(db, "SELECT table_name, data_type FROM gpkg_contents WHERE data_type IN "
                    "('tiles', '2d-gridded-coverage') ORDER BY table_name");
    while (s.step()) {
        tables.push_back(s.text(0));
        if (s.text(1) == COVERAGE_TYPE) {
            coverages.push_back(s.text(0));
        }
    }
    if (!table.empty()) {
        if (std::find(tables.begin(), tables.end(), table) == tables.end()) {
            throw StoreError(impl.where() + ": no tile table " + table + " in it");
        }
        impl.table = table;
    } else if (tables.size() == 1) {
        impl.table = tables[0];
    } else {
        throw StoreError(impl.where() + (tables.empty()
                                             ? std::string(": no tile table in it")
                                             : ": more than one tile table; name one"));
    }
    impl.entry = derived_entry(db, impl.table, impl.where());
    if (std::find(coverages.begin(), coverages.end(), impl.table) != coverages.end()) {
        const ordered_json c = coverage_json(db, impl.table);
        CoverageValues values;
        values.scale = c["scale"].get<double>();
        values.offset = c["offset"].get<double>();
        if (c.contains("data_null")) {
            values.data_null = c["data_null"].get<double>();
        }
        impl.coverage = values;
        impl.tile_ancillary = has_table(db, "gpkg_2d_gridded_tile_ancillary");
        impl.coverage_grid = gt::parse_tile_set(impl.table, impl.entry);
        const ordered_json entry = ordered_json::parse(impl.entry);
        if (const auto b = entry.find("bounds"); b != entry.end() && b->is_array() && b->size() == 4) {
            impl.coverage_bounds = std::array<double, 4>{(*b)[0].get<double>(), (*b)[1].get<double>(),
                                                         (*b)[2].get<double>(), (*b)[3].get<double>()};
        }
    }
}

} // namespace

TileStore TileStore::create(const std::string& path, const gt::TileSet& ts, Kind kind,
                            std::int64_t now) {
    check_name(ts.name, path);
    check_grid(ts, path);
    std::error_code ec;
    if (fs::is_regular_file(utf8_path(path), ec) && fs::file_size(utf8_path(path), ec) > 0) {
        throw StoreExists(path + ": the file exists");
    }
    const ordered_json entry = entry_json(ts);
    auto impl = std::make_unique<Impl>();
    impl->path = path;
    impl->table = ts.name;
    impl->kind = kind;
    impl->read_only = false;
    impl->mapglobe = true;
    impl->entry = entry.dump();
    impl->webp_registered = false;
    try {
        impl->db = open_connection(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite3* db = impl->db;
        // The write lock first, then a look: another program may be making the same file
        // (the 2D map and the Globe view). The file stays empty until the commit.
        Transaction t(db);
        Statement tables(db, "SELECT count(*) FROM sqlite_master");
        if (tables.step() && tables.integer(0) > 0) {
            throw StoreExists(path + ": the file exists");
        }
        exec(db, "PRAGMA application_id = " + std::to_string(APPLICATION_ID) +
                     "; PRAGMA user_version = " + std::to_string(USER_VERSION));
        exec(db, GPKG_SCHEMA);
        exec(db, "CREATE TABLE " + quote(ts.name) +
                     " (id INTEGER PRIMARY KEY AUTOINCREMENT, zoom_level INTEGER NOT NULL, "
                     "tile_column INTEGER NOT NULL, tile_row INTEGER NOT NULL, tile_data BLOB NOT "
                     "NULL, UNIQUE (zoom_level, tile_column, tile_row))");
        exec(db, MAPGLOBE_SCHEMA);

        Statement srs(db, "INSERT INTO gpkg_spatial_ref_sys (srs_name, srs_id, organization, "
                          "organization_coordsys_id, definition, description) VALUES (?, ?, ?, ?, "
                          "?, ?)");
        const auto wgs84 = bundled_crs(4326);
        srs.bind(1, "WGS 84 geodetic").bind(2, 4326).bind(3, "EPSG").bind(4, 4326);
        srs.bind(5, wgs84 ? wgs84->wkt : std::string("undefined"));
        srs.bind(6, "longitude/latitude coordinates in decimal degrees on the WGS 84 spheroid");
        srs.run();
        srs.bind(1, "Undefined cartesian SRS").bind(2, -1).bind(3, "NONE").bind(4, -1);
        srs.bind(5, "undefined").bind(6, "undefined cartesian coordinate reference system");
        srs.run();
        srs.bind(1, "Undefined geographic SRS").bind(2, 0).bind(3, "NONE").bind(4, 0);
        srs.bind(5, "undefined").bind(6, "undefined geographic coordinate reference system");
        srs.run();
        const int code = epsg_code(ts.projection);
        const int srs_id = code == 0 ? -1 : code;
        if (code != 0 && code != 4326) {
            const auto crs = bundled_crs(code);
            srs.bind(1, crs ? crs->name : ts.projection).bind(2, code).bind(3, "EPSG").bind(4, code);
            srs.bind(5, crs ? crs->wkt : std::string("undefined")).bind_null(6);
            srs.run();
        }

        const auto bounds = content_bounds(entry, ts);
        Statement contents(db, "INSERT INTO gpkg_contents (table_name, data_type, identifier, "
                               "description, last_change, min_x, min_y, max_x, max_y, srs_id) "
                               "VALUES (?, 'tiles', ?, '', strftime('%Y-%m-%dT%H:%M:%fZ', ?, "
                               "'unixepoch'), ?, ?, ?, ?, ?)");
        contents.bind(1, ts.name).bind(2, ts.title.empty() ? ts.name : ts.title).bind(3, now);
        contents.bind(4, bounds[0]).bind(5, bounds[1]).bind(6, bounds[2]).bind(7, bounds[3]);
        contents.bind(8, srs_id).run();

        const auto matrix = matrix_bounds(ts);
        Statement set(db, "INSERT INTO gpkg_tile_matrix_set (table_name, srs_id, min_x, min_y, "
                          "max_x, max_y) VALUES (?, ?, ?, ?, ?, ?)");
        set.bind(1, ts.name).bind(2, srs_id).bind(3, matrix[0]).bind(4, matrix[1]);
        set.bind(5, matrix[2]).bind(6, matrix[3]).run();

        Statement levels(db, "INSERT INTO gpkg_tile_matrix (table_name, zoom_level, matrix_width, "
                             "matrix_height, tile_width, tile_height, pixel_x_size, pixel_y_size) "
                             "VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
        for (int z = ts.min_zoom; z <= ts.max_zoom; ++z) {
            const std::int64_t scale = std::int64_t{1} << z;
            const double pixel = std::ldexp(ts.resolution_z0, -z);
            levels.bind(1, ts.name).bind(2, z).bind(3, ts.matrix_size_z0[0] * scale);
            levels.bind(4, ts.matrix_size_z0[1] * scale).bind(5, ts.tile_size).bind(6, ts.tile_size);
            levels.bind(7, pixel).bind(8, pixel).run();
        }

        Statement extensions(db, "INSERT INTO gpkg_extensions (table_name, column_name, "
                                 "extension_name, definition, scope) VALUES (?, NULL, ?, ?, "
                                 "'read-write')");
        for (const char* name : MAPGLOBE_TABLES) {
            extensions.bind(1, name).bind(2, EXTENSION).bind(3, EXTENSION_DEFINITION).run();
        }

        Statement own(db, "INSERT INTO mapglobe_tile_set (table_name, kind, entry, format) VALUES "
                          "(?, ?, ?, ?)");
        own.bind(1, ts.name).bind(2, kind_text(kind)).bind(3, impl->entry).bind(4, FORMAT).run();
        t.commit();
    } catch (const StoreExists&) {
        throw; // another one's file: kept
    } catch (...) {
        impl.reset();
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            fs::remove(utf8_path(path + suffix), ec);
        }
        throw;
    }
    exec(impl->db, "PRAGMA synchronous = NORMAL");
    try {
        exec(impl->db, std::string("PRAGMA journal_mode = ") + CACHE_JOURNAL); // not in a transaction
    } catch (const StoreError&) {
        // busy: a reader has it open; the next writer to open it switches it
    }
    return TileStore(std::move(impl));
}

TileStore TileStore::open(const std::string& path, bool read_only, const std::string& table) {
    auto impl = std::make_unique<Impl>();
    impl->path = path;
    impl->read_only = read_only;
    impl->db = open_connection(path, read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE);
    load(*impl, table);
    if (!impl->read_only) {
        exec(impl->db, "PRAGMA synchronous = NORMAL");
        if (impl->kind == Kind::cache) {
            try {
                // already so, unless finished as a package once
                exec(impl->db, std::string("PRAGMA journal_mode = ") + CACHE_JOURNAL);
            } catch (const StoreError&) {
                // busy: another program has it open; it stays as it is
            }
        }
    }
    return TileStore(std::move(impl));
}

TileStore TileStore::open_bytes(std::span<const std::uint8_t> bytes, const std::string& table) {
    auto impl = std::make_unique<Impl>();
    impl->read_only = true;
    impl->db = open_connection(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    auto* copy = static_cast<unsigned char*>(sqlite3_malloc64(std::max<std::size_t>(bytes.size(), 1)));
    if (!copy) {
        throw StoreError("(in memory): out of memory");
    }
    std::memcpy(copy, bytes.data(), bytes.size());
    if (bytes.size() >= 20 && copy[18] == 2 && copy[19] == 2) {
        copy[18] = 1; // a WAL file's header: read it as a rollback-journal one (memory has
        copy[19] = 1; // no WAL); its pages are complete once checkpointed
    }
    const int rc = sqlite3_deserialize(impl->db, "main", copy, static_cast<sqlite3_int64>(bytes.size()),
                                       static_cast<sqlite3_int64>(bytes.size()),
                                       SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_READONLY);
    if (rc != SQLITE_OK) {
        fail(impl->db, "cannot read the bytes as a database");
    }
    load(*impl, table);
    return TileStore(std::move(impl));
}

const std::string& TileStore::path() const {
    return impl_->path;
}

const std::string& TileStore::table() const {
    return impl_->table;
}

Kind TileStore::kind() const {
    return impl_->kind;
}

bool TileStore::read_only() const {
    return impl_->read_only;
}

bool TileStore::mapglobe_file() const {
    return impl_->mapglobe;
}

bool TileStore::coverage() const {
    return impl_->coverage.has_value();
}

const std::string& TileStore::entry() const {
    return impl_->entry;
}

gt::TileSet TileStore::tile_set() const {
    return gt::parse_tile_set(impl_->table, impl_->entry);
}

ReadResult TileStore::read(const TileKey& key, std::optional<double> cache_days,
                           std::int64_t now) {
    Impl& m = *impl_;
    ReadResult result;
    const std::string t = quote(m.table);
    if (!m.mapglobe) {
        Statement& s = m.sql("SELECT tile_data, id FROM " + t +
                             " WHERE zoom_level = ? AND tile_column = ? AND tile_row = ?");
        s.bind_key(1, key);
        std::optional<std::int64_t> id;
        if (s.step()) {
            result.found = Found::tile;
            result.data = s.blob(0);
            id = s.integer(1);
        }
        s.reset();
        if (!id && m.coverage && m.coverage_grid && m.coverage_bounds) {
            // GDAL does not write a tile that is all no data: one that is absent inside the
            // file's bounds and zoom levels is no data (section 3.3).
            const gt::TileSet& g = *m.coverage_grid;
            const double span = std::ldexp(g.resolution_z0 * g.tile_size, -key.z);
            const double x0 = g.top_left[0] + key.x * span;
            const double y1 = g.top_left[1] - key.y * span;
            const auto& b = *m.coverage_bounds;
            if (key.z >= g.min_zoom && key.z <= g.max_zoom && x0 < b[2] && x0 + span > b[0] &&
                y1 - span < b[3] && y1 > b[1]) {
                result.found = Found::missing;
            }
            return result;
        }
        if (id && m.coverage) {
            // The tile's own scale and offset, which come before the file's
            result.coverage = *m.coverage;
            if (m.tile_ancillary) {
                Statement& a = m.sql("SELECT scale, \"offset\" FROM gpkg_2d_gridded_tile_ancillary "
                                     "WHERE tpudt_name = ? AND tpudt_id = ?");
                a.bind(1, m.table).bind(2, *id);
                if (a.step()) {
                    if (!a.null(0)) {
                        result.coverage->tile_scale = a.real(0);
                    }
                    if (!a.null(1)) {
                        result.coverage->tile_offset = a.real(1);
                    }
                }
                a.reset();
            }
        }
        return result;
    }
    Statement& info = m.sql("SELECT downloaded, etag, expires, used FROM mapglobe_tile_info "
                            "WHERE zoom_level = ? AND tile_column = ? AND tile_row = ?");
    info.bind_key(1, key);
    if (info.step()) {
        result.info.downloaded = info.optional_integer(0);
        result.info.etag = info.optional_text(1);
        result.info.expires = info.optional_integer(2);
        result.info.used = info.integer(3);
    }
    info.reset();
    if (m.kind == Kind::cache && expired(result.info, cache_days, now)) {
        result.found = Found::expired; // not shown: its bytes are not read
        return result;
    }
    Statement& tile = m.sql("SELECT tile_data FROM " + t +
                            " WHERE zoom_level = ? AND tile_column = ? AND tile_row = ?");
    tile.bind_key(1, key);
    if (tile.step()) {
        result.found = Found::tile;
        result.data = tile.blob(0);
        tile.reset();
        return result;
    }
    tile.reset();
    result.info = TileInfo{};
    Statement& missing = m.sql("SELECT checked FROM mapglobe_missing WHERE zoom_level = ? AND "
                               "tile_column = ? AND tile_row = ?");
    missing.bind_key(1, key);
    if (missing.step() && still_missing(missing.integer(0), now)) {
        result.found = Found::missing;
        result.checked = missing.integer(0);
    }
    missing.reset();
    return result;
}

void TileStore::write(const Batch& batch, std::int64_t now) {
    Impl& m = *impl_;
    m.must_write();
    if (batch.empty()) {
        return;
    }
    const std::string t = quote(m.table);
    Transaction transaction(m.db);
    for (const TileWrite& tile : batch.tiles) {
        m.sql("INSERT INTO " + t +
              " (zoom_level, tile_column, tile_row, tile_data) VALUES (?, ?, ?, ?) ON CONFLICT "
              "(zoom_level, tile_column, tile_row) DO UPDATE SET tile_data = excluded.tile_data")
            .bind_key(1, tile.key)
            .bind(4, std::span<const std::uint8_t>(tile.data))
            .run();
        m.sql("INSERT INTO mapglobe_tile_info (zoom_level, tile_column, tile_row, downloaded, "
              "etag, expires, used) VALUES (?, ?, ?, ?, ?, ?, ?) ON CONFLICT (zoom_level, "
              "tile_column, tile_row) DO UPDATE SET downloaded = excluded.downloaded, etag = "
              "excluded.etag, expires = excluded.expires, used = excluded.used")
            .bind_key(1, tile.key)
            .bind(4, tile.downloaded)
            .bind(5, tile.etag)
            .bind(6, tile.expires)
            .bind(7, now)
            .run();
        m.sql("DELETE FROM mapglobe_missing WHERE zoom_level = ? AND tile_column = ? AND "
              "tile_row = ?")
            .bind_key(1, tile.key)
            .run();
        if (image_type(tile.data) == "webp") {
            if (!m.webp_registered) {
                Statement& s = m.sql("SELECT 1 FROM gpkg_extensions WHERE table_name = ? AND "
                                     "extension_name = 'gpkg_webp'");
                s.bind(1, m.table);
                m.webp_registered = s.step();
                s.reset();
            }
            if (!*m.webp_registered) {
                m.sql("INSERT INTO gpkg_extensions (table_name, column_name, extension_name, "
                      "definition, scope) VALUES (?, 'tile_data', 'gpkg_webp', ?, 'read-write')")
                    .bind(1, m.table)
                    .bind(2, WEBP_DEFINITION)
                    .run();
                m.webp_registered = true;
            }
        }
    }
    for (const TileKey& key : batch.missing) {
        m.sql("INSERT INTO mapglobe_missing (zoom_level, tile_column, tile_row, checked) VALUES "
              "(?, ?, ?, ?) ON CONFLICT (zoom_level, tile_column, tile_row) DO UPDATE SET "
              "checked = excluded.checked")
            .bind_key(1, key)
            .bind(4, now)
            .run();
    }
    for (const TileKey& key : batch.used) {
        m.sql("UPDATE mapglobe_tile_info SET used = ? WHERE zoom_level = ? AND tile_column = ? "
              "AND tile_row = ?")
            .bind(1, now)
            .bind_key(2, key)
            .run();
    }
    m.sql("UPDATE gpkg_contents SET last_change = strftime('%Y-%m-%dT%H:%M:%fZ', ?, "
          "'unixepoch') WHERE table_name = ?")
        .bind(1, now)
        .bind(2, m.table)
        .run();
    transaction.commit();
}

bool TileStore::update_entry(const gt::TileSet& ts) {
    Impl& m = *impl_;
    if (!same_grid(tile_set(), ts)) {
        return false;
    }
    gt::TileSet named = ts;
    named.name = m.table;
    const std::string entry = entry_json(named).dump();
    if (m.read_only || !m.mapglobe) {
        m.entry = entry; // in memory only
        return true;
    }
    const bool new_url = tile_set().url_template != ts.url_template;
    Transaction transaction(m.db);
    if (new_url) {
        m.sql("DELETE FROM mapglobe_missing").run();
    }
    m.sql("UPDATE mapglobe_tile_set SET entry = ? WHERE table_name = ?")
        .bind(1, entry)
        .bind(2, m.table)
        .run();
    transaction.commit();
    m.entry = entry;
    return true;
}

std::int64_t TileStore::purge(double cache_days, std::int64_t now) {
    Impl& m = *impl_;
    if (m.read_only || m.kind != Kind::cache) {
        return 0;
    }
    const double before = static_cast<double>(now) - cache_days * static_cast<double>(DAY);
    Transaction transaction(m.db);
    m.sql("DELETE FROM " + quote(m.table) +
          " WHERE (zoom_level, tile_column, tile_row) IN (SELECT zoom_level, tile_column, "
          "tile_row FROM mapglobe_tile_info WHERE downloaded < ?)")
        .bind(1, before)
        .run();
    const std::int64_t deleted = sqlite3_changes64(m.db);
    m.sql("DELETE FROM mapglobe_tile_info WHERE downloaded < ?").bind(1, before).run();
    transaction.commit();
    return deleted;
}

std::int64_t TileStore::trim(std::int64_t max_bytes) {
    Impl& m = *impl_;
    if (m.read_only || m.kind != Kind::cache) {
        return 0;
    }
    std::int64_t total = tile_bytes();
    if (total <= max_bytes) {
        return 0;
    }
    const double target = TRIM_TO * static_cast<double>(max_bytes);
    const std::string t = quote(m.table);
    std::vector<std::int64_t> ids;
    Statement& s = m.sql("SELECT t.id, length(t.tile_data) FROM " + t +
                         " AS t LEFT JOIN mapglobe_tile_info AS i ON i.zoom_level = t.zoom_level "
                         "AND i.tile_column = t.tile_column AND i.tile_row = t.tile_row ORDER BY "
                         "coalesce(i.used, 0), t.id");
    while (static_cast<double>(total) > target && s.step()) {
        ids.push_back(s.integer(0));
        total -= s.integer(1);
    }
    s.reset();
    Transaction transaction(m.db);
    for (const std::int64_t id : ids) {
        m.sql("DELETE FROM mapglobe_tile_info WHERE (zoom_level, tile_column, tile_row) IN "
              "(SELECT zoom_level, tile_column, tile_row FROM " +
              t + " WHERE id = ?)")
            .bind(1, id)
            .run();
        m.sql("DELETE FROM " + t + " WHERE id = ?").bind(1, id).run();
    }
    transaction.commit();
    return static_cast<std::int64_t>(ids.size());
}

std::int64_t TileStore::tile_count() {
    Statement& s = impl_->sql("SELECT count(*) FROM " + quote(impl_->table));
    const std::int64_t n = s.step() ? s.integer(0) : 0;
    s.reset();
    return n;
}

std::map<int, std::int64_t> TileStore::zoom_counts() {
    std::map<int, std::int64_t> counts;
    Statement& s = impl_->sql("SELECT zoom_level, count(*) FROM " + quote(impl_->table) +
                              " GROUP BY zoom_level ORDER BY zoom_level");
    while (s.step()) {
        counts[static_cast<int>(s.integer(0))] = s.integer(1);
    }
    s.reset();
    return counts;
}

std::int64_t TileStore::tile_bytes() {
    Statement& s = impl_->sql("SELECT coalesce(sum(length(tile_data)), 0) FROM " +
                              quote(impl_->table));
    const std::int64_t n = s.step() ? s.integer(0) : 0;
    s.reset();
    return n;
}

std::int64_t TileStore::missing_count() {
    if (!impl_->mapglobe) {
        return 0;
    }
    Statement& s = impl_->sql("SELECT count(*) FROM mapglobe_missing");
    const std::int64_t n = s.step() ? s.integer(0) : 0;
    s.reset();
    return n;
}

void TileStore::finish() {
    Impl& m = *impl_;
    if (m.read_only) {
        return;
    }
    exec(m.db, "PRAGMA wal_checkpoint(TRUNCATE)");
    exec(m.db, "PRAGMA journal_mode = DELETE");
}

// ----------------------------------------------------------------- conversion and import

ConvertReport convert_folder(const std::string& folder, const gt::TileSet& ts,
                             const std::string& path, std::int64_t now) {
    const fs::path root = utf8_path(folder);
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        throw StoreError(folder + ": not a folder");
    }
    const Kind kind = ts.url_template.empty() ? Kind::package : Kind::cache;
    ConvertReport report;
    struct Item {
        TileKey key;
        fs::path file;
    };
    std::vector<Item> found;
    const auto skip = [&](const fs::path& p, const std::string& why) {
        report.skipped.push_back(path_text(p) + ": " + why);
    };
    for (const auto& zd : fs::directory_iterator(root)) {
        const std::string zn = path_text(zd.path().filename());
        if (!zd.is_directory() || !all_digits(zn)) {
            skip(zd.path(), "not a zoom folder");
            continue;
        }
        const int z = std::stoi(zn);
        if (z < ts.min_zoom || z > ts.max_zoom) {
            skip(zd.path(), "outside the tile set's zooms");
            continue;
        }
        const std::int64_t width = ts.matrix_size_z0[0] * (std::int64_t{1} << z);
        const std::int64_t height = ts.matrix_size_z0[1] * (std::int64_t{1} << z);
        for (const auto& yd : fs::directory_iterator(zd.path())) {
            const std::string yn = path_text(yd.path().filename());
            if (!yd.is_directory() || !all_digits(yn)) {
                skip(yd.path(), "not a row folder");
                continue;
            }
            const int y = std::stoi(yn);
            for (const auto& file : fs::directory_iterator(yd.path())) {
                const std::string xn = path_text(file.path().stem());
                if (!file.is_regular_file() || !all_digits(xn) ||
                    file.path().extension().empty()) {
                    skip(file.path(), "not a tile's name");
                    continue;
                }
                const int x = std::stoi(xn);
                if (x >= width || y >= height) {
                    skip(file.path(), "outside the matrix");
                    continue;
                }
                found.push_back({{z, x, y}, file.path()});
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const Item& a, const Item& b) {
        return std::tie(a.key.z, a.key.y, a.key.x) < std::tie(b.key.z, b.key.y, b.key.x);
    });
    TileStore store = TileStore::create(path, ts, kind, now);
    Batch batch;
    const auto flush = [&]() {
        store.write(batch, now);
        report.tiles += static_cast<std::int64_t>(batch.tiles.size());
        batch = Batch{};
    };
    for (const Item& f : found) {
        TileWrite tile;
        tile.key = f.key;
        tile.data = read_file(f.file);
        if (image_type(tile.data).empty()) {
            skip(f.file, "not a PNG, JPEG or WebP image");
            continue;
        }
        if (kind == Kind::cache) {
            tile.downloaded = unix_time(fs::last_write_time(f.file, ec));
        }
        batch.tiles.push_back(std::move(tile));
        if (batch.tiles.size() >= CONVERT_BATCH) {
            flush();
        }
    }
    flush();
    store.finish();
    return report;
}

ConvertReport import_mbtiles(const std::string& mbtiles, const std::string& name,
                             const std::string& path, std::int64_t now) {
    struct Source {
        sqlite3* db = nullptr;
        ~Source() { sqlite3_close_v2(db); }
    } source;
    source.db = open_connection(mbtiles, SQLITE_OPEN_READONLY);
    std::map<std::string, std::string> metadata;
    if (has_table(source.db, "metadata")) {
        Statement s(source.db, "SELECT name, value FROM metadata");
        while (s.step()) {
            metadata[lower(s.text(0))] = s.text(1);
        }
    }
    const std::string format = lower(metadata["format"]);
    if (format == "pbf" || format == "mvt") {
        throw StoreError(mbtiles + ": vector tiles cannot be imported");
    }
    if (!has_table(source.db, "tiles")) {
        throw StoreError(mbtiles + ": not an MBTiles file (no tiles table)");
    }
    Statement first(source.db, "SELECT tile_data FROM tiles LIMIT 1");
    if (!first.step()) {
        throw StoreError(mbtiles + ": no tiles in it");
    }
    const std::vector<std::uint8_t> sample = first.blob(0);
    const std::string type = image_type(sample);
    const auto size = image_size(sample);
    if (type.empty() || !size || (*size)[0] != (*size)[1] || (*size)[0] <= 0) {
        throw StoreError(mbtiles + ": its tiles are not square PNG, JPEG or WebP images");
    }
    Statement zooms(source.db, "SELECT min(zoom_level), max(zoom_level) FROM tiles");
    zooms.step();
    const int tile_size = (*size)[0];
    ordered_json entry = ordered_json::object();
    entry["title"] = metadata.count("name") && !metadata["name"].empty() ? metadata["name"] : name;
    entry["projection"] = "EPSG:3857";
    entry["top_left"] = {-gt::MERCATOR_HALF, gt::MERCATOR_HALF};
    entry["resolution_z0"] = 2.0 * gt::MERCATOR_HALF / tile_size;
    entry["matrix_size_z0"] = {1, 1};
    entry["tile_size"] = tile_size;
    entry["min_zoom"] = zooms.integer(0);
    entry["max_zoom"] = zooms.integer(1);
    entry["format"] = type;
    if (!metadata["attribution"].empty()) {
        entry["attribution"] = metadata["attribution"];
    }
    // bounds: "west,south,east,north" in degrees -> Web Mercator metres
    std::vector<double> lonlat;
    std::string b = metadata["bounds"];
    for (std::size_t at = 0; at <= b.size();) {
        std::size_t end = b.find(',', at);
        if (end == std::string::npos) {
            end = b.size();
        }
        const std::optional<double> number =
            py::parse_float(std::string_view(b).substr(at, end - at));
        if (!number) {
            break;
        }
        lonlat.push_back(*number);
        at = end + 1;
    }
    if (lonlat.size() == 4) {
        const double r = gt::MERCATOR_HALF / std::numbers::pi;
        const auto mx = [&](double lon) { return r * lon * std::numbers::pi / 180.0; };
        const auto my = [&](double lat) { return r * gt::mercator_y(lat); };
        entry["bounds"] = {mx(lonlat[0]), my(lonlat[1]), mx(lonlat[2]), my(lonlat[3])};
    }
    const gt::TileSet ts = gt::parse_tile_set(name, entry.dump());
    ConvertReport report;
    TileStore store = TileStore::create(path, ts, Kind::package, now);
    Statement tiles(source.db, "SELECT zoom_level, tile_column, tile_row, tile_data FROM tiles "
                               "ORDER BY zoom_level, tile_row DESC, tile_column");
    Batch batch;
    while (tiles.step()) {
        const int z = static_cast<int>(tiles.integer(0));
        const std::int64_t rows = std::int64_t{1} << std::clamp(z, 0, MAX_ZOOM);
        const std::int64_t column = tiles.integer(1);
        const std::int64_t row = tiles.integer(2);
        const std::string where = std::to_string(z) + "/" + std::to_string(column) + "/" +
                                  std::to_string(row);
        if (z < 0 || z > MAX_ZOOM || column < 0 || column >= rows || row < 0 || row >= rows) {
            report.skipped.push_back(where + ": outside the matrix");
            continue;
        }
        TileWrite tile;
        tile.key = {z, static_cast<int>(column), static_cast<int>(rows - 1 - row)};
        tile.data = tiles.blob(3);
        if (image_type(tile.data).empty()) {
            report.skipped.push_back(where + ": not a PNG, JPEG or WebP image");
            continue;
        }
        batch.tiles.push_back(std::move(tile));
        if (batch.tiles.size() >= CONVERT_BATCH) {
            store.write(batch, now);
            report.tiles += static_cast<std::int64_t>(batch.tiles.size());
            batch = Batch{};
        }
    }
    store.write(batch, now);
    report.tiles += static_cast<std::int64_t>(batch.tiles.size());
    store.finish();
    return report;
}

} // namespace mapglobe::tile_store
