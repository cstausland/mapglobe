#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/py.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace mapglobe::globe_tiles {

namespace gm = globe_math;

// The height store prepares one mesh step around a tile for its normals
static_assert(GRID - 1 == globe_terrain::MESH_STEPS);

const double MERCATOR_LIMIT = py::degrees(std::atan(std::sinh(std::numbers::pi)));

namespace {

std::string strip(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

/// Two hex digits -> 0..255, or -1.
int hex_byte(const std::string& text, std::size_t at) {
    int value = 0;
    for (std::size_t i = at; i < at + 2; ++i) {
        const char c = text[i];
        int digit = -1;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        }
        if (digit < 0) {
            return -1;
        }
        value = value * 16 + digit;
    }
    return value;
}

std::string upper(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return text;
}

void replace_all(std::string& text, const std::string& from, const std::string& to) {
    std::size_t at = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
        text.replace(at, from.size(), to);
        at += to.size();
    }
}

using ordered_json = nlohmann::ordered_json;

/// entry.get(key, fallback) as a string (Python's str() of a non-string value).
std::string text_of(const ordered_json& entry, const char* key, const std::string& fallback) {
    const auto found = entry.find(key);
    if (found == entry.end()) {
        return fallback;
    }
    return found->is_string() ? found->get<std::string>() : found->dump();
}

double number_of(const ordered_json& entry, const char* key, double fallback) {
    const auto found = entry.find(key);
    return found == entry.end() ? fallback : found->get<double>();
}

int int_of(const ordered_json& value) {
    return static_cast<int>(value.get<double>()); // Python's int() truncates
}

TileSet tile_set_of(const std::string& name, const ordered_json& entry) {
    TileSet s;
    s.name = name;
    s.title = text_of(entry, "title", name);
    s.projection = text_of(entry, "projection", "");
    if (entry.contains("top_left")) {
        s.top_left[0] = entry["top_left"][0].get<double>();
        s.top_left[1] = entry["top_left"][1].get<double>();
    }
    s.resolution_z0 = number_of(entry, "resolution_z0", 0.0);
    if (entry.contains("matrix_size_z0")) {
        s.matrix_size_z0[0] = int_of(entry["matrix_size_z0"][0]);
        s.matrix_size_z0[1] = int_of(entry["matrix_size_z0"][1]);
    }
    s.tile_size = entry.contains("tile_size") ? int_of(entry["tile_size"]) : 256;
    s.min_zoom = entry.contains("min_zoom") ? int_of(entry["min_zoom"]) : 0;
    s.max_zoom = entry.contains("max_zoom") ? int_of(entry["max_zoom"]) : 0;
    s.folder = text_of(entry, "folder", name);
    s.extension = text_of(entry, "extension", text_of(entry, "format", "png"));
    s.url_template = text_of(entry, "url_template", "");
    if (const auto found = entry.find("subdomains"); found != entry.end()) {
        if (found->is_array()) {
            for (const auto& subdomain : *found) {
                if (subdomain.is_string() && !subdomain.get<std::string>().empty()) {
                    s.subdomains.push_back(subdomain.get<std::string>());
                }
            }
        } else if (found->is_string()) {
            for (const char letter : found->get<std::string>()) {
                s.subdomains.emplace_back(1, letter);
            }
        }
    }
    s.background_color = text_of(entry, "background_color", "");
    s.north_fill_color = text_of(entry, "north_fill_color", "");
    s.south_fill_color = text_of(entry, "south_fill_color", "");
    s.attribution = text_of(entry, "attribution", "");
    // The tile store's fields (docs/tile-store.md); values of the wrong type are ignored
    if (const auto found = entry.find("packages"); found != entry.end() && found->is_array()) {
        for (const auto& package : *found) {
            if (package.is_string()) {
                s.packages.push_back(package.get<std::string>());
            }
        }
    }
    if (const auto found = entry.find("cache_days"); found != entry.end() && found->is_number()) {
        s.cache_days = found->get<double>();
    }
    if (const auto found = entry.find("cache_mb"); found != entry.end() && found->is_number()) {
        s.cache_mb = found->get<double>();
    }
    if (const auto found = entry.find("offline_allowed");
        found != entry.end() && found->is_boolean()) {
        s.offline_allowed = found->get<bool>();
    }
    s.entry = entry.dump();
    return s;
}

} // namespace

std::optional<Rgba> parse_colour(const std::string& text) {
    std::string t = strip(text);
    if (!t.empty() && t[0] == '#') {
        t = t.substr(1);
    }
    if (t.size() == 6) {
        const int r = hex_byte(t, 0);
        const int g = hex_byte(t, 2);
        const int b = hex_byte(t, 4);
        if (r < 0 || g < 0 || b < 0) {
            return std::nullopt;
        }
        return Rgba{r / 255.0, g / 255.0, b / 255.0, 1.0};
    }
    if (t.size() == 8) {
        const int a = hex_byte(t, 0);
        const int r = hex_byte(t, 2);
        const int g = hex_byte(t, 4);
        const int b = hex_byte(t, 6);
        if (a < 0 || r < 0 || g < 0 || b < 0) {
            return std::nullopt;
        }
        return Rgba{r / 255.0, g / 255.0, b / 255.0, a / 255.0};
    }
    return std::nullopt;
}

double mercator_y(double lat) {
    lat = std::max(-MERCATOR_LIMIT, std::min(MERCATOR_LIMIT, lat));
    return std::log(std::tan(std::numbers::pi * 0.25 + py::radians(lat) * 0.5));
}

namespace {

/// The polar projections the globe draws: EPSG code, equal-area, sign, lon0, lat_ts.
struct PolarEntry {
    const char* code;
    bool equal_area;
    double sign;
    double lon0;
    double lat_ts;
};
constexpr PolarEntry POLAR_PROJECTIONS[] = {
    {"EPSG:3413", false, 1.0, -45.0, 70.0},  // NSIDC Sea Ice Polar Stereographic North
    {"EPSG:3995", false, 1.0, 0.0, 71.0},    // Arctic Polar Stereographic
    {"EPSG:3031", false, -1.0, 0.0, -71.0},  // Antarctic Polar Stereographic
    {"EPSG:3976", false, -1.0, 0.0, -70.0},  // NSIDC Sea Ice Polar Stereographic South
    {"EPSG:3571", true, 1.0, 180.0, 90.0},   // North Pole LAEA Bering Sea
    {"EPSG:3572", true, 1.0, -150.0, 90.0},  // North Pole LAEA Alaska
    {"EPSG:3573", true, 1.0, -100.0, 90.0},  // North Pole LAEA Canada
    {"EPSG:3574", true, 1.0, -40.0, 90.0},   // North Pole LAEA Atlantic
    {"EPSG:3575", true, 1.0, 10.0, 90.0},    // North Pole LAEA Europe
    {"EPSG:3576", true, 1.0, 90.0, 90.0},    // North Pole LAEA Russia
};

double eccentricity() {
    return std::sqrt(gm::WGS84_E2);
}

} // namespace

std::optional<PolarProjection> polar_projection(const std::string& projection) {
    const std::string p = upper(strip(projection));
    for (const PolarEntry& entry : POLAR_PROJECTIONS) {
        if (p != entry.code) {
            continue;
        }
        PolarProjection result;
        result.equal_area = entry.equal_area;
        result.sign = entry.sign;
        result.lon0 = entry.lon0;
        result.lat_ts = entry.lat_ts;
        if (entry.equal_area) {
            result.k = gm::WGS84_A;
        } else {
            // Snyder (1987), 21-34 and 15-9: rho = a m_c t / t_c
            const double e = eccentricity();
            const double phi_c = py::radians(entry.sign * entry.lat_ts);
            const double sin_c = std::sin(phi_c);
            const double m_c = std::cos(phi_c) / std::sqrt(1.0 - gm::WGS84_E2 * sin_c * sin_c);
            const double t_c = std::tan(std::numbers::pi / 4.0 - phi_c / 2.0) *
                               std::pow((1.0 + e * sin_c) / (1.0 - e * sin_c), e / 2.0);
            result.k = gm::WGS84_A * m_c / t_c;
        }
        return result;
    }
    return std::nullopt;
}

std::array<double, 2> polar_xy(const PolarProjection& p, double lon, double lat) {
    // Written from the colatitude, so that nothing cancels near the pole (surface.frag
    // does the same sums in float32).
    const double e = eccentricity();
    const double e2 = gm::WGS84_E2;
    const double chi = py::radians(90.0 - p.sign * lat);
    const double s = std::cos(chi); // sin of the latitude towards the pole
    double rho = 0.0;
    if (!p.equal_area) {
        rho = p.k * std::tan(chi / 2.0) * std::pow((1.0 + e * s) / (1.0 - e * s), e / 2.0);
    } else {
        // Snyder 24-23 with q_p - q = d (1 + e2 s) / (1 - e2 s^2)
        //                             + (1 - e2) / e * atanh(e d / (1 - e2 s)),  d = 1 - s
        const double half = std::sin(chi / 2.0);
        const double d = 2.0 * half * half;
        const double q = d * (1.0 + e2 * s) / (1.0 - e2 * s * s) +
                         (1.0 - e2) / e * std::atanh(e * d / (1.0 - e2 * s));
        rho = p.k * std::sqrt(std::max(q, 0.0));
    }
    const double theta = py::radians(lon - p.lon0);
    return {rho * std::sin(theta), -p.sign * rho * std::cos(theta)};
}

int TileSet::kind() const {
    const std::string p = upper(projection);
    if (p == "EPSG:4326" || p == "EPSG:4979" || p == "CRS:84") {
        if (std::abs(top_left[0] + 180.0) < 1e-9 && std::abs(top_left[1] - 90.0) < 1e-9 &&
            matrix_size_z0[0] == 2 && matrix_size_z0[1] == 1 &&
            std::abs(resolution_z0 * tile_size - 180.0) < 1e-6) {
            return KIND_GEOGRAPHIC;
        }
    }
    if (p == "EPSG:3857" || p == "EPSG:900913" || p == "EPSG:3785") {
        if (std::abs(top_left[0] + MERCATOR_HALF) < 1.0 &&
            std::abs(top_left[1] - MERCATOR_HALF) < 1.0 && matrix_size_z0[0] == 1 &&
            matrix_size_z0[1] == 1 &&
            std::abs(resolution_z0 * tile_size - 2.0 * MERCATOR_HALF) < 1.0) {
            return KIND_MERCATOR;
        }
    }
    if (polar_projection(p) && resolution_z0 > 0.0 && tile_size > 0 && matrix_size_z0[0] > 0 &&
        matrix_size_z0[1] > 0) {
        return KIND_POLAR;
    }
    return KIND_UNSUPPORTED;
}

bool TileSet::is_geographic_pyramid() const {
    return kind() == KIND_GEOGRAPHIC;
}

std::string TileSet::tile_path(const std::string& root, int z, int x, int y) const {
    if (root.empty() || folder.empty()) {
        return "";
    }
    return root + "/" + folder + "/" + std::to_string(z) + "/" + std::to_string(y) + "/" +
           std::to_string(x) + "." + extension;
}

std::string quadkey(int z, int x, int y) {
    std::string key;
    for (int level = z - 1; level >= 0; --level) {
        key += static_cast<char>('0' + ((x >> level) & 1) + 2 * ((y >> level) & 1));
    }
    return key;
}

std::string TileSet::tile_url(int z, int x, int y) const {
    std::string url = url_template;
    replace_all(url, "{z}", std::to_string(z));
    replace_all(url, "{x}", std::to_string(x));
    replace_all(url, "{y}", std::to_string(y));
    if (url.find("{-y}") != std::string::npos) {
        const long long rows = static_cast<long long>(std::max(matrix_size_z0[1], 1)) << z;
        replace_all(url, "{-y}", std::to_string(rows - 1 - y));
    }
    if (matrix_size_z0[0] == 1 && matrix_size_z0[1] == 1) {
        const std::string key = quadkey(z, x, y);
        replace_all(url, "{quadkey}", key);
        replace_all(url, "{q}", key);
    }
    if (url.find("{s}") != std::string::npos) {
        static const std::vector<std::string> abc = {"a", "b", "c"};
        const std::vector<std::string>& names = subdomains.empty() ? abc : subdomains;
        const auto n = static_cast<long long>(names.size());
        // As Leaflet: the same tile always from the same subdomain
        const long long at = ((static_cast<long long>(x) + y) % n + n) % n;
        replace_all(url, "{s}", names[static_cast<std::size_t>(at)]);
    }
    if (url.find("{apikey}") != std::string::npos) {
        std::string key;
        static const char* hex = "0123456789ABCDEF";
        for (const char c : api_key) {
            const auto u = static_cast<unsigned char>(c);
            if (std::isalnum(u) != 0 || c == '-' || c == '.' || c == '_' || c == '~') {
                key += c;
            } else {
                key += '%';
                key += hex[u >> 4];
                key += hex[u & 15];
            }
        }
        replace_all(url, "{apikey}", key);
    }
    return url;
}

std::string TileSet::cache_path(const std::string& root) const {
    if (root.empty() || folder.empty()) {
        return "";
    }
    return root + "/" + folder + ".gpkg";
}

std::vector<TileSet> parse_tile_sets(const std::string& text) {
    std::vector<TileSet> result;
    const ordered_json data = ordered_json::parse(text);
    for (auto it = data.begin(); it != data.end(); ++it) {
        result.push_back(tile_set_of(it.key(), it.value()));
    }
    return result;
}

TileSet parse_tile_set(const std::string& name, const std::string& entry) {
    return tile_set_of(name, ordered_json::parse(entry));
}

std::string tile_set_entry(const TileSet& ts) {
    if (!ts.entry.empty()) {
        return ts.entry;
    }
    ordered_json entry = ordered_json::object();
    entry["title"] = ts.title;
    entry["projection"] = ts.projection;
    entry["top_left"] = {ts.top_left[0], ts.top_left[1]};
    entry["resolution_z0"] = ts.resolution_z0;
    entry["matrix_size_z0"] = {ts.matrix_size_z0[0], ts.matrix_size_z0[1]};
    entry["tile_size"] = ts.tile_size;
    entry["min_zoom"] = ts.min_zoom;
    entry["max_zoom"] = ts.max_zoom;
    entry["folder"] = ts.folder;
    entry["extension"] = ts.extension;
    const std::pair<const char*, const std::string*> texts[] = {
        {"url_template", &ts.url_template},
        {"background_color", &ts.background_color},
        {"north_fill_color", &ts.north_fill_color},
        {"south_fill_color", &ts.south_fill_color},
        {"attribution", &ts.attribution}};
    for (const auto& [key, value] : texts) {
        if (!value->empty()) {
            entry[key] = *value;
        }
    }
    if (!ts.subdomains.empty()) {
        entry["subdomains"] = ts.subdomains;
    }
    if (!ts.packages.empty()) {
        entry["packages"] = ts.packages;
    }
    if (ts.cache_days) {
        entry["cache_days"] = *ts.cache_days;
    }
    if (ts.cache_mb) {
        entry["cache_mb"] = *ts.cache_mb;
    }
    if (ts.offline_allowed) {
        entry["offline_allowed"] = true;
    }
    return entry.dump();
}

const TileSet* find_tile_set(const std::vector<TileSet>& sets, const std::string& name) {
    for (const TileSet& s : sets) {
        if (s.name == name) {
            return &s;
        }
    }
    return nullptr;
}

// ----------------------------------------------------------------- mesh kernels

std::vector<double> linspace(double start, double stop, int num) {
    std::vector<double> y(static_cast<std::size_t>(std::max(num, 0)));
    if (num <= 0) {
        return y;
    }
    if (num == 1) {
        y[0] = start;
        return y;
    }
    const double div = num - 1;
    const double delta = stop - start;
    const double step = delta / div;
    for (int i = 0; i < num; ++i) {
        y[i] = step == 0.0 ? (i / div) * delta + start : i * step + start;
    }
    y[num - 1] = stop;
    return y;
}

std::array<std::vector<int>, 4> edge_indices(int n) {
    std::array<std::vector<int>, 4> edges;
    for (int k = 0; k < n; ++k) {
        edges[0].push_back(k);
        edges[1].push_back(k * n + (n - 1));
        edges[2].push_back((n - 1) * n + k);
        edges[3].push_back(k * n);
    }
    return edges;
}

std::vector<std::uint16_t> build_indices(int n) {
    std::vector<std::uint16_t> out;
    out.reserve(static_cast<std::size_t>(6 * (n - 1) * (n - 1) + 24 * (n - 1)));
    for (int r = 0; r < n - 1; ++r) {
        for (int c = 0; c < n - 1; ++c) {
            const int i0 = r * n + c;
            const int i1 = i0 + 1;
            const int i2 = i0 + n;
            const int i3 = i2 + 1;
            for (int v : {i0, i2, i1, i1, i2, i3}) {
                out.push_back(static_cast<std::uint16_t>(v));
            }
        }
    }
    const auto edges = edge_indices(n);
    for (int e = 0; e < 4; ++e) {
        for (int k = 0; k + 1 < n; ++k) {
            const int a = edges[e][k];
            const int b = edges[e][k + 1];
            const int sa = n * n + e * n + k;
            const int sb = sa + 1;
            for (int v : {a, sa, b, b, sa, sb}) {
                out.push_back(static_cast<std::uint16_t>(v));
            }
        }
    }
    return out;
}

TileMesh build_tile_mesh(double west, double east, double south, double north, int n,
                         double skirt_depth) {
    const std::vector<double> lons = linspace(west, east, n);
    const std::vector<double> lats = linspace(north, south, n);
    const std::vector<double> steps = linspace(0.0, 1.0, n);
    const std::size_t grid = static_cast<std::size_t>(n) * n;
    std::vector<Vec3> positions(grid);
    std::vector<Vec3> normals(grid);
    std::vector<double> u(grid);
    std::vector<double> v(grid);
    std::vector<double> w(grid);
    const double merc_north = mercator_y(north);
    const double merc_span = merc_north - mercator_y(south);
    for (int r = 0; r < n; ++r) {
        for (int c = 0; c < n; ++c) {
            const std::size_t i = static_cast<std::size_t>(r) * n + c;
            positions[i] = gm::geodetic_to_ecef_scalar(lons[c], lats[r], 0.0);
            normals[i] = gm::surface_normal(lons[c], lats[r]);
            u[i] = steps[c];
            v[i] = steps[r];
            // wholly beyond the Mercator limit: 0
            w[i] = merc_span > 1e-12 ? (merc_north - mercator_y(lats[r])) / merc_span : 0.0;
        }
    }
    TileMesh mesh;
    mesh.centre = gm::geodetic_point((west + east) * 0.5, (south + north) * 0.5, 0.0);
    const std::size_t count = grid + 4 * static_cast<std::size_t>(n);
    mesh.vertices.reserve(count * 9);
    auto add = [&](Vec3 p, Vec3 normal, double uu, double vv, double ww) {
        const Vec3 rel = p - mesh.centre;
        for (double value : {rel.x, rel.y, rel.z, normal.x, normal.y, normal.z, uu, vv, ww}) {
            mesh.vertices.push_back(static_cast<float>(value));
        }
    };
    for (std::size_t i = 0; i < grid; ++i) {
        add(positions[i], normals[i], u[i], v[i], w[i]);
    }
    const auto edges = edge_indices(n);
    for (int e = 0; e < 4; ++e) {
        for (int i : edges[e]) {
            add(positions[i] - normals[i] * skirt_depth, normals[i], u[i], v[i], w[i]);
        }
    }
    return mesh;
}

std::array<std::vector<double>, 2> mesh_ring(double west, double east, double south,
                                             double north, int n) {
    const std::vector<double> lons = linspace(west, east, n);
    const std::vector<double> lats = linspace(north, south, n);
    std::vector<double> ring_lon(static_cast<std::size_t>(n) + 2);
    std::vector<double> ring_lat(static_cast<std::size_t>(n) + 2);
    // As the height store's prepared_area: one step of (east - west) / (n - 1) around
    ring_lon[0] = west - (east - west) / (n - 1);
    ring_lon[static_cast<std::size_t>(n) + 1] = east + (east - west) / (n - 1);
    ring_lat[0] = std::min(north + (north - south) / (n - 1), 90.0);
    ring_lat[static_cast<std::size_t>(n) + 1] = std::max(south - (north - south) / (n - 1), -90.0);
    for (int k = 0; k < n; ++k) {
        ring_lon[static_cast<std::size_t>(k) + 1] = lons[static_cast<std::size_t>(k)];
        ring_lat[static_cast<std::size_t>(k) + 1] = lats[static_cast<std::size_t>(k)];
    }
    return {std::move(ring_lon), std::move(ring_lat)};
}

TileMesh build_terrain_mesh(double west, double east, double south, double north, int n,
                            std::span<const double> heights, double skirt_depth) {
    const auto [ring_lon, ring_lat] = mesh_ring(west, east, south, north, n);
    const std::size_t m = static_cast<std::size_t>(n) + 2;
    if (heights.size() != m * m) {
        throw std::invalid_argument("build_terrain_mesh: (n + 2) x (n + 2) heights");
    }
    const auto height = [&](std::size_t k) {
        return std::isfinite(heights[k]) ? heights[k] : 0.0;
    };
    std::vector<Vec3> ring(m * m);
    for (std::size_t r = 0; r < m; ++r) {
        for (std::size_t c = 0; c < m; ++c) {
            ring[r * m + c] = gm::geodetic_to_ecef_scalar(ring_lon[c], ring_lat[r], height(r * m + c));
        }
    }
    const std::vector<double> steps = linspace(0.0, 1.0, n);
    const double merc_north = mercator_y(north);
    const double merc_span = merc_north - mercator_y(south);
    const std::size_t grid = static_cast<std::size_t>(n) * n;
    std::vector<Vec3> normals(grid);
    std::vector<Vec3> ups(grid);
    std::vector<double> u(grid);
    std::vector<double> v(grid);
    std::vector<double> w(grid);
    TileMesh mesh;
    mesh.points.resize(grid);
    mesh.lowest = std::numeric_limits<double>::infinity();
    mesh.highest = -std::numeric_limits<double>::infinity();
    for (int r = 0; r < n; ++r) {
        for (int c = 0; c < n; ++c) {
            const std::size_t i = static_cast<std::size_t>(r) * n + c;
            const std::size_t k = (static_cast<std::size_t>(r) + 1) * m + c + 1;
            const double lon = ring_lon[static_cast<std::size_t>(c) + 1];
            const double lat = ring_lat[static_cast<std::size_t>(r) + 1];
            mesh.points[i] = ring[k];
            mesh.lowest = std::min(mesh.lowest, height(k));
            mesh.highest = std::max(mesh.highest, height(k));
            const Vec3 up = gm::surface_normal(lon, lat);
            ups[i] = up;
            normals[i] = up;
            // East across north is up; at a pole the eastward neighbours are one point
            const Vec3 eastward = ring[k + 1] - ring[k - 1];
            const Vec3 northward = ring[k - m] - ring[k + m];
            if (norm(eastward) > 1e-6 && norm(northward) > 1e-6) {
                const Vec3 n3 = cross(eastward, northward);
                const double length = norm(n3);
                if (length > 0.0 && std::isfinite(length) && dot(n3, up) > 0.0) {
                    normals[i] = n3 / length;
                }
            }
            u[i] = steps[static_cast<std::size_t>(c)];
            v[i] = steps[static_cast<std::size_t>(r)];
            w[i] = merc_span > 1e-12 ? (merc_north - mercator_y(lat)) / merc_span : 0.0;
        }
    }
    mesh.skirt = skirt_depth + (mesh.highest - mesh.lowest);
    mesh.centre = gm::geodetic_point((west + east) * 0.5, (south + north) * 0.5, 0.0);
    mesh.vertices.reserve((grid + 4 * static_cast<std::size_t>(n)) * 9);
    auto add = [&](Vec3 p, Vec3 normal, double uu, double vv, double ww) {
        const Vec3 rel = p - mesh.centre;
        for (double value : {rel.x, rel.y, rel.z, normal.x, normal.y, normal.z, uu, vv, ww}) {
            mesh.vertices.push_back(static_cast<float>(value));
        }
    };
    for (std::size_t i = 0; i < grid; ++i) {
        add(mesh.points[i], normals[i], u[i], v[i], w[i]);
    }
    // A skirt shows on terrain, where a neighbour is lower: its texture coordinates a hair
    // inside the tile, so that the clip of the imagery draws (surface.frag) keeps it whole
    const auto inside = [](double f) { return std::clamp(f, SKIRT_INSET, 1.0 - SKIRT_INSET); };
    const auto edges = edge_indices(n);
    for (int e = 0; e < 4; ++e) {
        for (int i : edges[e]) {
            const auto j = static_cast<std::size_t>(i);
            add(mesh.points[j] - ups[j] * mesh.skirt, normals[j], inside(u[j]), inside(v[j]),
                inside(w[j]));
        }
    }
    return mesh;
}

TerrainGrid TerrainGrid::of_mesh(const TileMesh& mesh, double west, double east, double south,
                                 double north, int n) {
    TerrainGrid grid;
    grid.west = west;
    grid.east = east;
    grid.south = south;
    grid.north = north;
    grid.n = n;
    grid.centre = mesh.centre;
    grid.skirt = mesh.skirt;
    const std::size_t count = static_cast<std::size_t>(n) * n;
    grid.offsets.resize(count);
    grid.normals.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float* v = &mesh.vertices[i * globe_device::SURFACE_VERTEX_FLOATS];
        grid.offsets[i] = {v[0], v[1], v[2]};
        grid.normals[i] = {v[3], v[4], v[5]};
    }
    return grid;
}

Vec3 TerrainGrid::vertex(std::size_t i) const {
    const std::array<float, 3>& o = offsets[i];
    return {centre.x + static_cast<double>(o[0]), centre.y + static_cast<double>(o[1]),
            centre.z + static_cast<double>(o[2])};
}

GroundPoint TerrainGrid::on_triangle(double x, double y, int c, int r, bool north_west) const {
    // The corners: i0 north-west, i1 north-east, i2 south-west, i3 south-east
    const std::size_t i0 = static_cast<std::size_t>(r) * n + c;
    const std::size_t i1 = i0 + 1;
    const std::size_t i2 = i0 + static_cast<std::size_t>(n);
    const std::size_t i3 = i2 + 1;
    const double s = x - c;
    const double t = y - r;
    std::size_t a;
    std::size_t b;
    std::size_t d;
    double wb;
    double wd;
    if (north_west) {
        // i0 + s (i1 - i0) + t (i2 - i0)
        a = i0;
        b = i1;
        d = i2;
        wb = s;
        wd = t;
    } else {
        // i3 + (1 - s) (i2 - i3) + (1 - t) (i1 - i3)
        a = i3;
        b = i2;
        d = i1;
        wb = 1.0 - s;
        wd = 1.0 - t;
    }
    const double wa = 1.0 - wb - wd;
    const Vec3 pa = vertex(a);
    const Vec3 pb = vertex(b);
    const Vec3 pd = vertex(d);
    GroundPoint out;
    out.point = pa + (pb - pa) * wb + (pd - pa) * wd;
    const auto normal = [&](std::size_t i) {
        return Vec3{normals[i][0], normals[i][1], normals[i][2]};
    };
    const Vec3 sum = normal(a) * wa + normal(b) * wb + normal(d) * wd;
    const double length = norm(sum);
    out.normal = length > 1e-12 ? sum / length : normal(a);
    return out;
}

GroundPoint TerrainGrid::at(double x, double y) const {
    const double last = n - 1;
    x = std::clamp(x, 0.0, last);
    y = std::clamp(y, 0.0, last);
    const int c = std::min(static_cast<int>(std::floor(x)), n - 2);
    const int r = std::min(static_cast<int>(std::floor(y)), n - 2);
    return on_triangle(x, y, c, r, (x - c) + (y - r) <= 1.0);
}

// ----------------------------------------------------------------- tiles and layers

SurfaceTile::SurfaceTile(int z_, int x_, int y_, SurfaceTile* parent_)
    : z(z_), x(x_), y(y_), parent(parent_) {
    const double size = 180.0 / static_cast<double>(1LL << z);
    west = -180.0 + x * size;
    east = west + size;
    north = 90.0 - y * size;
    south = north - size;
}

void SurfaceTile::compute_bounds() {
    compute_bounds(0.0, 0.0);
}

void SurfaceTile::compute_bounds(double low, double high) {
    const std::vector<double> lons = linspace(west, east, GRID);
    const std::vector<double> lats = linspace(north, south, GRID);
    std::vector<Vec3> points;
    points.reserve(static_cast<std::size_t>(GRID) * GRID * (high != low ? 2 : 1));
    for (const double h : {low, high}) {
        for (int r = 0; r < GRID; ++r) {
            for (int c = 0; c < GRID; ++c) {
                points.push_back(gm::geodetic_to_ecef_scalar(lons[c], lats[r], h));
            }
        }
        if (high == low) {
            break;
        }
    }
    bounds_from(points, low, high);
}

void SurfaceTile::bounds_from(std::span<const Vec3> points, double low, double high) {
    lowest = low;
    highest = high;
    Vec3 lo = points[0];
    Vec3 hi = points[0];
    for (const Vec3& p : points) {
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    const Vec3 c = (lo + hi) * 0.5;
    cx = c.x;
    cy = c.y;
    cz = c.z;
    double largest = 0.0;
    for (const Vec3& p : points) {
        largest = std::max(largest, norm(p - c));
    }
    radius = largest * 1.0001 + 1.0;
    horizon = gm::horizon_culling_point(points, c);
    bounds_ready = true;
}

void SurfaceTile::split() {
    const int cz_ = z + 1;
    const int x2 = x * 2;
    const int y2 = y * 2;
    children.clear();
    children.push_back(std::make_unique<SurfaceTile>(cz_, x2, y2, this));
    children.push_back(std::make_unique<SurfaceTile>(cz_, x2 + 1, y2, this));
    children.push_back(std::make_unique<SurfaceTile>(cz_, x2, y2 + 1, this));
    children.push_back(std::make_unique<SurfaceTile>(cz_, x2 + 1, y2 + 1, this));
}

double SurfaceTile::equator_side_latitude() const {
    if (south <= 0.0 && 0.0 <= north) {
        return 0.0;
    }
    return std::min(std::abs(south), std::abs(north));
}

SelectionContext::SelectionContext(const globe_camera::GlobeCamera& camera, double near_plane,
                                   double far_plane) {
    const Vec3 e = camera.eye();
    ex = e.x;
    ey = e.y;
    ez = e.z;
    lon = camera.lon;
    lat = camera.lat;
    height = camera.height;
    const Mat4 m =
        camera.projection_gl(near_plane, far_plane) * gm::view_matrix_4(camera.view_rotation());
    int i = 0;
    for (int k = 0; k < 3; ++k) {
        for (double sign : {1.0, -1.0}) {
            double p[4];
            for (int j = 0; j < 4; ++j) {
                p[j] = m.m[3][j] + sign * m.m[k][j];
            }
            const double length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            planes[i++] = {p[0] / length, p[1] / length, p[2] / length, p[3] / length};
        }
    }
    sx = ex / gm::WGS84_A;
    sy = ey / gm::WGS84_A;
    sz = ez / gm::WGS84_B;
    vh2 = sx * sx + sy * sy + sz * sz - 1.0;
    sse_factor = camera.view_height * camera.pixel_ratio / (2.0 * camera.tan_half_fov());
}

bool SelectionContext::sphere_visible(const SurfaceTile& tile) const {
    const double x = tile.cx - ex;
    const double y = tile.cy - ey;
    const double z = tile.cz - ez;
    for (const auto& p : planes) {
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < -tile.radius) {
            return false;
        }
    }
    return true;
}

bool SelectionContext::occluded(const SurfaceTile& tile) const {
    if (!tile.horizon) {
        return false;
    }
    return gm::scaled_point_occluded(sx, sy, sz, vh2, *tile.horizon);
}

std::vector<bool> SelectionContext::visible_spheres(std::span<const Vec3> centres,
                                                    std::span<const double> radii,
                                                    std::span<const Vec3> horizons) const {
    std::vector<bool> visible(radii.size(), true);
    for (std::size_t i = 0; i < radii.size(); ++i) {
        const double x = centres[i].x - ex;
        const double y = centres[i].y - ey;
        const double z = centres[i].z - ez;
        for (const auto& p : planes) {
            if (!(p[0] * x + p[1] * y + p[2] * z + p[3] >= -radii[i])) {
                visible[i] = false;
            }
        }
        if (visible[i] && gm::scaled_point_occluded(sx, sy, sz, vh2, horizons[i])) {
            visible[i] = false;
        }
    }
    return visible;
}

double SelectionContext::distance_to(const SurfaceTile& tile) const {
    double l = lon;
    const double middle = (tile.west + tile.east) * 0.5;
    while (l - middle > 180.0) {
        l -= 360.0;
    }
    while (l - middle < -180.0) {
        l += 360.0;
    }
    l = std::max(tile.west, std::min(tile.east, l));
    const double b = std::max(tile.south, std::min(tile.north, lat));
    // On the ellipsoid: 0 (lowest and highest are 0 there)
    const double h = std::max(tile.lowest, std::min(tile.highest, height));
    const Vec3 p = gm::geodetic_to_ecef_scalar(l, b, h);
    const double dx = ex - p.x;
    const double dy = ey - p.y;
    const double dz = ez - p.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::array<Rgba, 2> edge_row_colours(std::span<const std::uint8_t> rgba, int width, int height) {
    std::array<Rgba, 2> rows;
    for (int k = 0; k < 2; ++k) {
        const std::size_t row = k == 0 ? 0 : static_cast<std::size_t>(height - 1);
        double sums[3] = {0.0, 0.0, 0.0};
        for (int x = 0; x < width; ++x) {
            for (int ch = 0; ch < 3; ++ch) {
                sums[ch] += rgba[(row * width + x) * 4 + ch];
            }
        }
        rows[k] = {sums[0] / width / 255.0, sums[1] / width / 255.0, sums[2] / width / 255.0, 1.0};
    }
    return rows;
}

// ----------------------------------------------------------------- imagery

ImageryTile::ImageryTile(std::weak_ptr<ImageryLayer> layer_, int z_, int x_, int y_)
    : layer(std::move(layer_)), z(z_), x(x_), y(y_) {}

ImageryLayer::ImageryLayer(std::string layer_id_, TileSet tile_set_, std::string root_)
    : layer_id(std::move(layer_id_)), tile_set(std::move(tile_set_)), root(std::move(root_)),
      kind(tile_set.kind()), background(parse_colour(tile_set.background_color)),
      cap_north(parse_colour(tile_set.north_fill_color)),
      cap_south(parse_colour(tile_set.south_fill_color)) {
    if (kind == KIND_POLAR) {
        polar = polar_projection(tile_set.projection);
    }
}

std::shared_ptr<ImageryTile> ImageryLayer::tile_ptr(int z, int x, int y) {
    const auto key = std::make_tuple(z, x, y);
    const auto it = index_.find(key);
    if (it != index_.end()) {
        return it->second;
    }
    auto tile = std::make_shared<ImageryTile>(weak_from_this(), z, x, y);
    tile->has_url = !tile_set.url_template.empty();
    index_[key] = tile;
    tiles.push_back(tile);
    return tile;
}

ImageryTile& ImageryLayer::tile(int z, int x, int y) {
    return *tile_ptr(z, x, y);
}

void ImageryLayer::clear_tiles() {
    tiles.clear();
    index_.clear();
}

std::array<Rgba, 2> ImageryLayer::cap_colours(const Rgba& fallback) const {
    return {cap_colour(true).value_or(fallback), cap_colour(false).value_or(fallback)};
}

std::optional<Rgba> ImageryLayer::cap_colour(bool north) const {
    const std::optional<Rgba>& set = north ? cap_north : cap_south;
    return set ? set : north ? auto_cap_north : auto_cap_south;
}

// ----------------------------------------------------------------- the surface

SurfaceTiles::SurfaceTiles() {
    roots.push_back(std::make_unique<SurfaceTile>(0, 0, 0, nullptr));
    roots.push_back(std::make_unique<SurfaceTile>(0, 1, 0, nullptr));
    for (int z = 0; z <= MAX_LEVEL; ++z) {
        const double tile_m = std::numbers::pi * gm::WGS84_A / static_cast<double>(1 << z);
        const double cell = py::radians(180.0 / static_cast<double>(1 << z) / (GRID - 1));
        const double chord = gm::WGS84_A * (1.0 - std::cos(cell * 0.5));
        texel_error.push_back(tile_m / 256.0);
        chord_error.push_back(chord);
        skirt_depth.push_back(4.0 * chord + 1.0);
    }
}

void SurfaceTiles::set_layers(const std::vector<std::shared_ptr<ImageryLayer>>& new_layers) {
    for (const auto& old : layers) {
        if (std::find(new_layers.begin(), new_layers.end(), old) == new_layers.end()) {
            retired.push_back(old);
        }
    }
    for (const auto& layer : new_layers) {
        const auto it = std::find(retired.begin(), retired.end(), layer);
        if (it != retired.end()) {
            retired.erase(it);
        }
    }
    layers = new_layers;
}

ImageryLayer* SurfaceTiles::layer(const std::string& layer_id) const {
    for (const auto& l : layers) {
        if (l->layer_id == layer_id) {
            return l.get();
        }
    }
    return nullptr;
}

std::vector<std::shared_ptr<ImageryLayer>> SurfaceTiles::visible_layers() const {
    std::vector<std::shared_ptr<ImageryLayer>> result;
    for (const auto& l : layers) {
        if (l->visible && l->opacity > 0.0 && l->kind != KIND_UNSUPPORTED &&
            !(recorded_poles && l->kind == KIND_POLAR)) {
            result.push_back(l);
        }
    }
    return result;
}

int SurfaceTiles::layer_level(const ImageryLayer& layer, const SurfaceTile& tile) const {
    const TileSet& ts = layer.tile_set;
    int level = tile.z;
    if (layer.kind == KIND_POLAR) {
        // polar pixels no larger than the surface tile's texels
        const double texel = texel_error[static_cast<std::size_t>(tile.z)];
        level = static_cast<int>(std::ceil(std::log2(ts.resolution_z0 / texel) - 1e-9));
    } else if (layer.kind != KIND_GEOGRAPHIC) {
        const double lat = std::min(tile.equator_side_latitude(), MERCATOR_LIMIT);
        const double shrink = std::max(std::cos(py::radians(lat)), 1e-9);
        level = static_cast<int>(std::ceil(tile.z + 1 + std::log2(shrink) - 1e-9));
    }
    return std::max(ts.min_zoom, std::min(ts.max_zoom, level));
}

double SurfaceTiles::cap_from() const {
    return MERCATOR_LIMIT - 2.0 * feather;
}

bool SurfaceTiles::reaches_cap(const ImageryLayer& layer, const SurfaceTile& tile) const {
    if (!layer.polar) {
        return false;
    }
    const double nearest_pole = layer.polar->sign > 0.0 ? tile.north : -tile.south;
    return nearest_pole > cap_from();
}

// ----------------------------------------------------------------- selection

std::vector<SurfaceTile*> SurfaceTiles::select(const SelectionContext& ctx, long long) {
    std::vector<SurfaceTile*> result;
    visible = visible_layers();
    held_for.clear();
    for (auto& root : roots) {
        visit(*root, ctx, result);
    }
    return result;
}

void SurfaceTiles::visit(SurfaceTile& tile, const SelectionContext& ctx,
                         std::vector<SurfaceTile*>& result) {
    follow_heights(tile);
    if (!ctx.sphere_visible(tile) || ctx.occluded(tile)) {
        return;
    }
    tile.distance = ctx.distance_to(tile);
    if (tile.z < MAX_LEVEL && should_refine(tile, ctx)) {
        if (tile.children.empty()) {
            tile.split();
        }
        for (auto& child : tile.children) {
            visit(*child, ctx, result);
        }
        return;
    }
    if (holds_finer(tile)) {
        held_for.push_back(&tile);
        for (auto& child : tile.children) {
            visit_held(*child, ctx, result);
        }
        return;
    }
    result.push_back(&tile);
}

void SurfaceTiles::visit_held(SurfaceTile& tile, const SelectionContext& ctx,
                              std::vector<SurfaceTile*>& result) {
    follow_heights(tile);
    if (!ctx.sphere_visible(tile) || ctx.occluded(tile)) {
        return;
    }
    tile.distance = ctx.distance_to(tile);
    if (tile.drawn_frame != drawn_frame && tile.cover_frame == drawn_frame &&
        !tile.children.empty()) {
        for (auto& child : tile.children) {
            visit_held(*child, ctx, result); // drawn deeper down
        }
        return;
    }
    result.push_back(&tile); // drawn in the last frame, or new in view: drawn as it is
}

bool SurfaceTiles::holds_finer(const SurfaceTile& tile) const {
    if (heights == nullptr || !heights->layer() || tile.children.empty() || drawn_frame == 0) {
        return false;
    }
    // Not drawn with its own heights, not drawn in the last frame, and tiles inside it were,
    // with finer heights than it has
    return tile.heights.z < tile.z && tile.drawn_frame != drawn_frame &&
           tile.cover_frame == drawn_frame && tile.cover_level > tile.heights.z;
}

bool SurfaceTiles::should_refine(const SurfaceTile& tile, const SelectionContext& ctx) const {
    if (tile.z < MIN_LEVEL) {
        return true;
    }
    const double distance = std::max(tile.distance, 1e-3);
    const auto z = static_cast<std::size_t>(tile.z);
    if (chord_error[z] * ctx.sse_factor / distance > MAX_GEOMETRY_SSE) {
        return true;
    }
    if (texel_error[z] * ctx.sse_factor / distance > MAX_TEXTURE_SSE) {
        const bool beyond_mercator = tile.south >= MERCATOR_LIMIT || tile.north <= -MERCATOR_LIMIT;
        for (const auto& l : visible) {
            if (l->kind == KIND_MERCATOR && beyond_mercator) {
                continue; // no data there to show more sharply
            }
            if (l->kind == KIND_POLAR && !reaches_cap(*l, tile)) {
                continue; // drawn only at its cap
            }
            if (layer_level(*l, tile) < l->tile_set.max_zoom) {
                return true;
            }
        }
        // The ground: until the mesh is as fine as its heights (a step of 8 texels)
        const double finest = heights != nullptr ? heights->finest_detail_m() : 0.0;
        if (finest > 0.0 && texel_error[z] * 256.0 / (GRID - 1) > finest) {
            return true;
        }
    }
    return false;
}

// ----------------------------------------------------------------- imagery for a tile

void ImageryRequests::want(const std::shared_ptr<ImageryTile>& imagery, long long frame_no,
                        double distance, double now) {
    if (imagery->state == STATE_WAITING && now >= imagery->retry_at) {
        imagery->state = STATE_NONE;
    }
    if (imagery->state != STATE_NONE || imagery->want_frame == frame_no) {
        return;
    }
    imagery->want_frame = frame_no;
    imagery->priority = imagery->z * 1.0e12 + distance; // coarse levels first, then near
    wanted.push_back(imagery);
}

ImageryTile* SurfaceTiles::loaded_ancestor(ImageryLayer& layer, int z, long long x, long long y,
                                           long long frame_no, double distance, double now) {
    const int min_zoom = layer.tile_set.min_zoom;
    const int wanted_zoom = z;
    while (z >= min_zoom) {
        std::shared_ptr<ImageryTile> imagery =
            layer.tile_ptr(z, static_cast<int>(x), static_cast<int>(y));
        if (imagery->state == STATE_LOADED) {
            imagery->last_frame = frame_no;
            return imagery.get();
        }
        if (z == wanted_zoom && imagery->missed_frame != frame_no) {
            imagery->missed_frame = frame_no;
            missed.push_back(imagery);
        }
        want(imagery, frame_no, distance, now);
        z -= 1;
        x >>= 1;
        y >>= 1;
    }
    return nullptr;
}

std::vector<DrawSpec> SurfaceTiles::geographic_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                                     long long frame_no, double now) {
    const int level = layer_level(layer, tile);
    int shift = tile.z - level;
    if (shift < 0) {
        return {};
    }
    const ImageryTile* found = loaded_ancestor(layer, level, tile.x >> shift, tile.y >> shift,
                                               frame_no, tile.distance, now);
    if (!found) {
        return {};
    }
    shift = tile.z - found->z;
    const auto n = static_cast<double>(1LL << shift);
    DrawSpec spec;
    spec.texture = found->texture;
    spec.mode = globe_device::SURFACE_MODE_GEOGRAPHIC;
    spec.opacity = layer.opacity;
    spec.shading = layer.shading;
    spec.s_scale = 1.0 / n;
    spec.s_offset = static_cast<double>(tile.x - (static_cast<long long>(found->x) << shift)) / n;
    spec.t_scale = 1.0 / n;
    spec.t_offset = static_cast<double>(tile.y - (static_cast<long long>(found->y) << shift)) / n;
    spec.level = found->z;
    return {spec};
}

namespace {

constexpr Rgba NO_COLOUR = {0.0, 0.0, 0.0, 0.0};

/// A Web Mercator layer's cap colour over the tile's part beyond the limit, if the layer
/// has a colour for that cap.
std::optional<DrawSpec> mercator_cap(const ImageryLayer& layer, const SurfaceTile& tile) {
    const std::optional<Rgba> north = layer.cap_colour(true);
    const std::optional<Rgba> south = layer.cap_colour(false);
    const bool in_north = tile.north > MERCATOR_LIMIT && north;
    const bool in_south = tile.south < -MERCATOR_LIMIT && south;
    if (!in_north && !in_south) {
        return std::nullopt;
    }
    DrawSpec spec;
    spec.mode = globe_device::SURFACE_MODE_CAP;
    spec.opacity = layer.opacity;
    spec.shading = layer.shading;
    spec.limit = MERCATOR_LIMIT;
    spec.cap_north = north.value_or(NO_COLOUR);
    spec.cap_south = south.value_or(NO_COLOUR);
    return spec;
}

} // namespace

std::vector<DrawSpec> SurfaceTiles::mercator_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                                   long long frame_no, double now) {
    const double limit = MERCATOR_LIMIT;
    const std::optional<DrawSpec> cap = recorded_poles ? std::nullopt : mercator_cap(layer, tile);
    if (tile.south >= limit || tile.north <= -limit) {
        // wholly in a cap: the layer has no data there, only its cap colour
        return cap ? std::vector<DrawSpec>{*cap} : std::vector<DrawSpec>{};
    }
    const double pi = std::numbers::pi;
    const int level = layer_level(layer, tile);
    const long long count = 1LL << level;
    const double merc_north = mercator_y(tile.north);
    const double merc_south = mercator_y(tile.south);
    const auto c = static_cast<double>(count);
    const double y_top = (pi - merc_north) / (2.0 * pi) * c;
    const double y_bottom = (pi - merc_south) / (2.0 * pi) * c;
    const double x_west = (tile.west + 180.0) / 360.0 * c;
    const double x_east = (tile.east + 180.0) / 360.0 * c;
    auto clamp_index = [&](double v) {
        return std::max(0LL, std::min(count - 1, static_cast<long long>(std::floor(v))));
    };
    const long long first_row = clamp_index(y_top);
    const long long last_row = clamp_index(y_bottom - 1e-9);
    const long long first_col = clamp_index(x_west);
    const long long last_col = clamp_index(x_east - 1e-9);
    std::vector<DrawSpec> specs;
    for (long long row = first_row; row <= last_row; ++row) {
        for (long long col = first_col; col <= last_col; ++col) {
            const ImageryTile* found =
                loaded_ancestor(layer, level, col, row, frame_no, tile.distance, now);
            if (!found) {
                continue;
            }
            const int k = level - found->z;
            const auto n = static_cast<double>(1LL << found->z);
            DrawSpec spec;
            spec.texture = found->texture;
            spec.mode = globe_device::SURFACE_MODE_MERCATOR;
            spec.opacity = layer.opacity;
            spec.shading = layer.shading;
            spec.s_scale = n * (tile.east - tile.west) / 360.0;
            spec.s_offset = n * (tile.west + 180.0) / 360.0 - found->x;
            spec.t_scale = n * (merc_north - merc_south) / (2.0 * pi);
            spec.t_offset = n * (pi - merc_north) / (2.0 * pi) - found->y;
            const auto part = static_cast<double>(1LL << k);
            const double s0 =
                static_cast<double>(col - (static_cast<long long>(found->x) << k)) / part;
            const double t0 =
                static_cast<double>(row - (static_cast<long long>(found->y) << k)) / part;
            const double margin = 2e-4 / part; // well under a texel, above the GPU's rounding
            spec.clip = {s0 - margin, s0 + 1.0 / part + margin, t0 - margin,
                         t0 + 1.0 / part + margin};
            spec.limit = limit;
            spec.level = found->z;
            if (!recorded_poles) {
                spec.to_caps = true;
                spec.cap_north = layer.cap_colour(true).value_or(NO_COLOUR);
                spec.cap_south = layer.cap_colour(false).value_or(NO_COLOUR);
            }
            specs.push_back(spec);
        }
    }
    if (cap) {
        specs.push_back(*cap);
    }
    return specs;
}

std::vector<DrawSpec> SurfaceTiles::polar_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                                long long frame_no, double now) {
    if (!reaches_cap(layer, tile)) {
        return {};
    }
    const PolarProjection& p = *layer.polar;
    // The tile's part of the cap, as latitudes towards the pole: from `outer` to `inner`.
    // Seen from the pole it is a ring's sector; its box holds the corners and the points
    // where the outer arc crosses an axis.
    const double inner = p.sign > 0.0 ? tile.north : -tile.south;
    const double outer = std::max(p.sign > 0.0 ? tile.south : -tile.north, cap_from());
    std::vector<std::array<double, 2>> points;
    for (const double lon : {tile.west, tile.east}) {
        points.push_back(polar_xy(p, lon, p.sign * inner));
        points.push_back(polar_xy(p, lon, p.sign * outer));
    }
    for (double k = std::ceil((tile.west - p.lon0) / 90.0); p.lon0 + 90.0 * k < tile.east; k += 1.0) {
        points.push_back(polar_xy(p, p.lon0 + 90.0 * k, p.sign * outer));
    }
    double x_min = points[0][0];
    double x_max = x_min;
    double y_min = points[0][1];
    double y_max = y_min;
    for (const auto& [x, y] : points) {
        x_min = std::min(x_min, x);
        x_max = std::max(x_max, x);
        y_min = std::min(y_min, y);
        y_max = std::max(y_max, y);
    }
    const TileSet& ts = layer.tile_set;
    const int level = layer_level(layer, tile);
    const double size = ts.tile_size * ts.resolution_z0 / static_cast<double>(1LL << level);
    const long long columns = static_cast<long long>(ts.matrix_size_z0[0]) << level;
    const long long rows = static_cast<long long>(ts.matrix_size_z0[1]) << level;
    const double x0 = ts.top_left[0];
    const double y0 = ts.top_left[1];
    const double first_x = (x_min - x0) / size;
    const double last_x = (x_max - x0) / size;
    const double first_y = (y0 - y_max) / size;
    const double last_y = (y0 - y_min) / size;
    if (last_x < 0.0 || first_x >= static_cast<double>(columns) || last_y < 0.0 ||
        first_y >= static_cast<double>(rows)) {
        return {}; // beyond the tile set's extent
    }
    auto clamp_index = [](double v, long long count) {
        return std::max(0LL, std::min(count - 1, static_cast<long long>(std::floor(v))));
    };
    std::vector<DrawSpec> specs;
    for (long long row = clamp_index(first_y, rows); row <= clamp_index(last_y, rows); ++row) {
        for (long long col = clamp_index(first_x, columns); col <= clamp_index(last_x, columns);
             ++col) {
            const ImageryTile* found =
                loaded_ancestor(layer, level, col, row, frame_no, tile.distance, now);
            if (!found) {
                continue;
            }
            const int k = level - found->z;
            const double found_size = size * static_cast<double>(1LL << k);
            DrawSpec spec;
            spec.texture = found->texture;
            spec.mode = globe_device::SURFACE_MODE_POLAR;
            spec.opacity = layer.opacity;
            spec.shading = layer.shading;
            // the vertex shader's s and t are the longitude and the latitude
            spec.s_scale = tile.east - tile.west;
            spec.s_offset = tile.west;
            spec.t_scale = -(tile.north - tile.south);
            spec.t_offset = tile.north;
            const auto part = static_cast<double>(1LL << k);
            const double s0 =
                static_cast<double>(col - (static_cast<long long>(found->x) << k)) / part;
            const double t0 =
                static_cast<double>(row - (static_cast<long long>(found->y) << k)) / part;
            const double margin = 2e-4 / part;
            spec.clip = {s0 - margin, s0 + 1.0 / part + margin, t0 - margin,
                         t0 + 1.0 / part + margin};
            spec.limit = cap_from();
            spec.level = found->z;
            spec.polar = {p.k, p.lon0, p.sign, p.equal_area ? 1.0 : 0.0};
            spec.place = {x0 + found->x * found_size, y0 - found->y * found_size,
                          1.0 / found_size, 0.0};
            specs.push_back(spec);
        }
    }
    return specs;
}

std::vector<DrawSpec> SurfaceTiles::layer_draws(ImageryLayer& layer, const SurfaceTile& tile,
                                                long long frame_no, double now) {
    if (layer.kind == KIND_GEOGRAPHIC) {
        return geographic_draws(layer, tile, frame_no, now);
    }
    if (layer.kind == KIND_POLAR) {
        return polar_draws(layer, tile, frame_no, now);
    }
    return mercator_draws(layer, tile, frame_no, now);
}

DrawSpec SurfaceTiles::fill_spec() const {
    Rgba background = DEFAULT_BACKGROUND;
    if (!visible.empty() && visible[0]->background) {
        background = *visible[0]->background;
    }
    DrawSpec spec;
    spec.mode = globe_device::SURFACE_MODE_FILL;
    spec.fill = background;
    spec.cap_north = background;
    spec.cap_south = background;
    for (const auto& l : visible) {
        if (l->kind == KIND_MERCATOR) {
            const std::array<Rgba, 2> caps = l->cap_colours(background);
            spec.cap_north = caps[0];
            spec.cap_south = caps[1];
            spec.limit = MERCATOR_LIMIT;
            break;
        }
    }
    return spec;
}

// ----------------------------------------------------------------- requests

void ImageryRequests::issue_requests(globe_device::Host& host) {
    std::stable_sort(wanted.begin(), wanted.end(),
                     [](const auto& a, const auto& b) { return a->priority < b->priority; });
    for (const auto& imagery : wanted) {
        if (imagery->state != STATE_NONE) {
            continue;
        }
        const std::shared_ptr<ImageryLayer> l = imagery->layer.lock();
        if (!l) {
            continue;
        }
        if (l->has_store()) {
            issue_store_request(host, *l, imagery);
            continue;
        }
        const TileSet& ts = l->tile_set;
        const std::string path = ts.tile_path(l->root, imagery->z, imagery->x, imagery->y);
        const bool use_file = !path.empty() && !imagery->file_checked;
        if (use_file) {
            if (l->files_in_flight >= max_in_flight_files) {
                continue;
            }
        } else if (!ts.url_template.empty()) {
            if (l->urls_in_flight >= max_in_flight_urls || !download_enabled) {
                continue; // downloads off: asked again when on
            }
        } else {
            imagery->state = STATE_MISSING;
            continue;
        }
        const globe_device::RequestId request_id = next_request;
        next_request += 1;
        imagery->state = STATE_REQUESTED;
        imagery->request_id = request_id;
        requests[request_id] = imagery;
        if (use_file) {
            l->files_in_flight += 1;
            imagery->source = SOURCE_FILE;
            host.read_image(path, request_id, 0.0);
        } else {
            l->urls_in_flight += 1;
            imagery->source = SOURCE_URL;
            host.fetch_image(ts.tile_url(imagery->z, imagery->x, imagery->y), user_agent, path,
                             request_id);
        }
    }
    wanted.clear();
}

void ImageryRequests::issue_store_request(globe_device::Host& host, ImageryLayer& l,
                                       const std::shared_ptr<ImageryTile>& imagery) {
    const TileSet& ts = l.tile_set;
    const int packages = static_cast<int>(l.packages.size());
    // The sources in order (docs/tile-store.md, section 2): the packages, the cache, the
    // folder, the URL. Those the layer does not have are passed over.
    std::string path;
    int source = SOURCE_URL;
    while (true) {
        const int at = imagery->next_source;
        if (at < packages) {
            path = l.packages[static_cast<std::size_t>(at)];
            source = SOURCE_STORE;
        } else if (at == packages) {
            path = l.cache;
            source = SOURCE_STORE;
        } else if (at == packages + 1) {
            path = ts.tile_path(l.root, imagery->z, imagery->x, imagery->y);
            source = SOURCE_FILE;
        } else {
            path.clear();
            source = SOURCE_URL;
        }
        if (source != SOURCE_URL && path.empty()) {
            imagery->next_source += 1;
            continue;
        }
        break;
    }
    if (source == SOURCE_URL) {
        if (ts.url_template.empty()) {
            imagery->state = STATE_MISSING;
            return;
        }
        if (l.urls_in_flight >= max_in_flight_urls || !download_enabled) {
            return; // downloads off: asked again when on
        }
    } else if (l.files_in_flight >= max_in_flight_files) {
        return;
    }
    const globe_device::RequestId request_id = next_request;
    next_request += 1;
    imagery->state = STATE_REQUESTED;
    imagery->request_id = request_id;
    imagery->source = source;
    requests[request_id] = imagery;
    globe_device::StoreTile tile;
    tile.name = ts.name;
    tile.entry = tile_set_entry(ts);
    tile.z = imagery->z;
    tile.x = imagery->x;
    tile.y = imagery->y;
    tile.cache_days = ts.cache_days;
    tile.cache_mb = ts.cache_mb;
    if (source == SOURCE_STORE) {
        l.files_in_flight += 1;
        tile.store = path;
        host.read_tile(tile, request_id);
    } else if (source == SOURCE_FILE) {
        l.files_in_flight += 1;
        host.read_image(path, request_id, 0.0);
    } else {
        l.urls_in_flight += 1;
        tile.store = l.cache; // downloads go into the cache, never into the folder
        host.fetch_tile(ts.tile_url(imagery->z, imagery->x, imagery->y), user_agent, tile,
                        request_id);
    }
}

void ImageryRequests::finished(ImageryTile& imagery) {
    if (const std::shared_ptr<ImageryLayer> l = imagery.layer.lock()) {
        if (imagery.source == SOURCE_URL) {
            l->urls_in_flight -= 1;
        } else {
            l->files_in_flight -= 1; // a file or a store file
        }
    }
}

bool ImageryRequests::image_ready(globe_device::RequestId request_id, int width, int height,
                               std::span<const std::uint8_t> rgba) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const std::shared_ptr<ImageryTile> imagery = it->second;
    requests.erase(it);
    finished(*imagery);
    imagery->state = STATE_DECODED;
    imagery->pixels.assign(rgba.begin(), rgba.end());
    imagery->width = width;
    imagery->height = height;
    decoded.push_back(imagery);
    const std::shared_ptr<ImageryLayer> l = imagery->layer.lock();
    if (l && l->kind == KIND_MERCATOR && imagery->z == 0 && imagery->x == 0 && imagery->y == 0) {
        const std::array<Rgba, 2> rows = edge_row_colours(rgba, width, height);
        l->auto_cap_north = rows[0];
        l->auto_cap_south = rows[1];
    }
    return true;
}

bool ImageryRequests::image_failed(globe_device::RequestId request_id, bool missing,
                                double retry_after, double now) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const std::shared_ptr<ImageryTile> imagery = it->second;
    requests.erase(it);
    finished(*imagery);
    const std::shared_ptr<ImageryLayer> l = imagery->layer.lock();
    if (imagery->source == SOURCE_STORE || (imagery->source == SOURCE_FILE && l && l->has_store())) {
        imagery->next_source += 1; // not there: the next source, at the next request
        imagery->state = STATE_NONE;
        return true;
    }
    if (imagery->source == SOURCE_FILE) {
        imagery->file_checked = true;
        imagery->state = imagery->has_url ? STATE_NONE : STATE_MISSING;
        return true;
    }
    imagery->attempts += 1;
    if (missing || imagery->attempts >= MAX_ATTEMPTS) {
        imagery->state = STATE_MISSING;
        return true;
    }
    imagery->state = STATE_WAITING;
    imagery->retry_at =
        now + std::max(retry_after, std::min(60.0, std::pow(2.0, imagery->attempts)));
    return true;
}

bool ImageryRequests::tile_missing(globe_device::RequestId request_id) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const std::shared_ptr<ImageryTile> imagery = it->second;
    requests.erase(it);
    finished(*imagery);
    imagery->state = STATE_MISSING;
    return true;
}

void SurfaceTiles::upload_decoded(globe_device::RenderDevice& device, int budget) {
    int count = 0;
    while (!decoded.empty() && count < budget) {
        const std::shared_ptr<ImageryTile> imagery = decoded.front();
        decoded.erase(decoded.begin());
        if (imagery->state != STATE_DECODED) {
            continue;
        }
        imagery->texture =
            device.create_texture(imagery->width, imagery->height, imagery->pixels, true);
        imagery->pixels.clear();
        imagery->pixels.shrink_to_fit();
        imagery->state = STATE_LOADED;
        loaded_count += 1;
        count += 1;
    }
}

int SurfaceTiles::in_flight() const {
    int total = 0;
    for (const auto& l : layers) {
        total += l->files_in_flight + l->urls_in_flight;
    }
    return total;
}

// ----------------------------------------------------------------- drawing

void SurfaceTiles::ensure_shared(globe_device::RenderDevice& device) {
    if (index_buffer == 0) {
        const std::vector<std::uint16_t> indices = build_indices(GRID);
        index_count = static_cast<int>(indices.size());
        std::vector<std::uint8_t> bytes(indices.size() * 2);
        for (std::size_t i = 0; i < indices.size(); ++i) {
            bytes[2 * i] = static_cast<std::uint8_t>(indices[i] & 0xff);
            bytes[2 * i + 1] = static_cast<std::uint8_t>(indices[i] >> 8);
        }
        index_buffer = device.create_buffer(globe_device::BUFFER_INDEX, bytes);
    }
}

void SurfaceTiles::make_mesh(globe_device::RenderDevice& device, SurfaceTile& tile) {
    const double skirt = skirt_depth[static_cast<std::size_t>(tile.z)];
    TileMesh mesh;
    if (heights != nullptr && heights->layer()) {
        // On the ground: its heights at the vertices and one step around them
        const auto [ring_lon, ring_lat] = mesh_ring(tile.west, tile.east, tile.south, tile.north, GRID);
        const std::size_t m = ring_lon.size();
        std::vector<double> lons(m * m);
        std::vector<double> lats(m * m);
        for (std::size_t r = 0; r < m; ++r) {
            for (std::size_t c = 0; c < m; ++c) {
                lons[r * m + c] = ring_lon[c];
                lats[r * m + c] = ring_lat[r];
            }
        }
        std::vector<double> ground(m * m);
        heights->sample(tile.heights, lons, lats, ground);
        mesh = build_terrain_mesh(tile.west, tile.east, tile.south, tile.north, GRID, ground, skirt);
        if (tile.heights.z < 0) {
            // At sea level until its heights come: the bounds keep the height allowed for
            tile.compute_bounds(mesh.lowest, std::max(tile.highest, mesh.highest));
        } else {
            tile.bounds_from(mesh.points, mesh.lowest, mesh.highest);
        }
        tile.skirt = mesh.skirt;
        auto grid = std::make_shared<TerrainGrid>(
            TerrainGrid::of_mesh(mesh, tile.west, tile.east, tile.south, tile.north, GRID));
        grid->version = ++grid_versions;
        tile.grid = std::move(grid);
    } else {
        mesh = build_tile_mesh(tile.west, tile.east, tile.south, tile.north, GRID, skirt);
        tile.skirt = skirt;
        if (tile.lowest != 0.0 || tile.highest != 0.0) {
            tile.compute_bounds(); // back on the ellipsoid
        }
        tile.grid.reset();
        release_drapes(device, tile); // nothing is draped on a flat tile
    }
    // On a new grid, the drapes made on the one before stand in until they are made again
    if (tile.mesh != 0) {
        device.destroy_buffer(tile.mesh);
    } else {
        meshed.push_back(&tile);
    }
    tile.centre = mesh.centre;
    tile.mesh =
        device.create_buffer(globe_device::BUFFER_VERTEX, globe_device::float_bytes(mesh.vertices));
    tile.mesh_stale = false;
    last_mesh_builds += 1;
}

const SurfaceTile* SurfaceTiles::drawn_at(double lon, double lat) const {
    if (roots.size() != 2 || drawn_frame == 0 || !std::isfinite(lon) || !std::isfinite(lat)) {
        return nullptr;
    }
    lon = gm::wrap_lon(lon);
    lat = std::clamp(lat, -90.0, 90.0);
    const SurfaceTile* tile = roots[lon < 0.0 ? 0 : 1].get();
    while (tile != nullptr) {
        if (tile->drawn_frame == drawn_frame) {
            return tile;
        }
        if (tile->children.size() != 4) {
            return nullptr;
        }
        const bool east_half = lon >= 0.5 * (tile->west + tile->east);
        const bool south_half = lat < 0.5 * (tile->north + tile->south);
        tile = tile->children[(east_half ? 1 : 0) + (south_half ? 2 : 0)].get();
    }
    return nullptr;
}

std::optional<GroundPoint> SurfaceTiles::drawn_ground(double lon, double lat) const {
    const SurfaceTile* tile = drawn_at(lon, lat);
    if (tile == nullptr || !tile->grid) {
        return std::nullopt;
    }
    const TerrainGrid& g = *tile->grid;
    return g.at(g.grid_x(gm::wrap_lon(lon)), g.grid_y(std::clamp(lat, -90.0, 90.0)));
}

namespace {

/// The drawn tiles with terrain meshes, and how near each one's bounding sphere comes:
/// nearest first.
struct NearTile {
    double near = 0.0;
    const SurfaceTile* tile = nullptr;
};

void sort_near(std::vector<NearTile>& tiles) {
    std::sort(tiles.begin(), tiles.end(),
              [](const NearTile& a, const NearTile& b) { return a.near < b.near; });
}

/// The point of triangle (a, b, c) nearest to p (Ericson, Real-Time Collision Detection,
/// 5.1.5).
Vec3 nearest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = b - a;
    const Vec3 ac = c - a;
    const Vec3 ap = p - a;
    const double d1 = dot(ab, ap);
    const double d2 = dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) {
        return a;
    }
    const Vec3 bp = p - b;
    const double d3 = dot(ab, bp);
    const double d4 = dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) {
        return b;
    }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
        return a + ab * (d1 / (d1 - d3));
    }
    const Vec3 cp = p - c;
    const double d5 = dot(ab, cp);
    const double d6 = dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) {
        return c;
    }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
        return a + ac * (d2 / (d2 - d6));
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0) {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    const double denominator = 1.0 / (va + vb + vc);
    return a + ab * (vb * denominator) + ac * (vc * denominator);
}

/// A grid vertex relative to the grid's centre, as drawn.
Vec3 local_vertex(const TerrainGrid& g, std::size_t i) {
    const std::array<float, 3>& o = g.offsets[i];
    return {static_cast<double>(o[0]), static_cast<double>(o[1]), static_cast<double>(o[2])};
}

} // namespace

std::optional<double> SurfaceTiles::ray_ground(Vec3 origin, Vec3 direction) const {
    std::vector<NearTile> tiles;
    for (const SurfaceTile* tile : drawn) {
        if (!tile->grid) {
            continue;
        }
        const Vec3 to_centre = Vec3{tile->cx, tile->cy, tile->cz} - origin;
        const double along = dot(to_centre, direction);
        const double miss2 = dot(to_centre, to_centre) - along * along;
        const double r2 = tile->radius * tile->radius;
        if (miss2 > r2) {
            continue;
        }
        const double half = std::sqrt(r2 - miss2);
        if (along + half < 0.0) {
            continue; // behind the origin
        }
        tiles.push_back({std::max(0.0, along - half), tile});
    }
    sort_near(tiles);
    double best = std::numeric_limits<double>::infinity();
    for (const NearTile& near : tiles) {
        if (near.near > best) {
            break;
        }
        const TerrainGrid& g = *near.tile->grid;
        const Vec3 o = origin - g.centre;
        const auto n = static_cast<std::size_t>(g.n);
        for (std::size_t r = 0; r + 1 < n; ++r) {
            for (std::size_t c = 0; c + 1 < n; ++c) {
                const std::size_t i0 = r * n + c;
                const std::size_t i1 = i0 + 1;
                const std::size_t i2 = i0 + n;
                const std::size_t i3 = i2 + 1;
                // The cell's two triangles, as build_indices makes them (Moller-Trumbore)
                for (const auto& [ia, ib, ic] : {std::array{i0, i2, i1}, std::array{i1, i2, i3}}) {
                    const Vec3 a = local_vertex(g, ia);
                    const Vec3 e1 = local_vertex(g, ib) - a;
                    const Vec3 e2 = local_vertex(g, ic) - a;
                    const Vec3 p = cross(direction, e2);
                    const double det = dot(e1, p);
                    if (std::abs(det) < 1e-12) {
                        continue;
                    }
                    const double inverse = 1.0 / det;
                    const Vec3 s = o - a;
                    const double u = dot(s, p) * inverse;
                    if (u < 0.0 || u > 1.0) {
                        continue;
                    }
                    const Vec3 q = cross(s, e1);
                    const double v = dot(q, direction) * inverse;
                    if (v < 0.0 || u + v > 1.0) {
                        continue;
                    }
                    const double t = dot(e2, q) * inverse;
                    if (t > 0.0 && t < best) {
                        best = t;
                    }
                }
            }
        }
    }
    if (!std::isfinite(best)) {
        return std::nullopt;
    }
    return best;
}

double SurfaceTiles::nearest_ground(Vec3 point, double within) const {
    std::vector<NearTile> tiles;
    for (const SurfaceTile* tile : drawn) {
        if (!tile->grid) {
            continue;
        }
        const double near = norm(Vec3{tile->cx, tile->cy, tile->cz} - point) - tile->radius;
        if (near < within) {
            tiles.push_back({std::max(0.0, near), tile});
        }
    }
    sort_near(tiles);
    double best = within;
    for (const NearTile& near : tiles) {
        if (near.near >= best) {
            break;
        }
        const TerrainGrid& g = *near.tile->grid;
        const Vec3 p = point - g.centre;
        const auto n = static_cast<std::size_t>(g.n);
        // Each cell, unless its corners are all farther than the best by more than its size
        for (std::size_t r = 0; r + 1 < n; ++r) {
            for (std::size_t c = 0; c + 1 < n; ++c) {
                const std::size_t i0 = r * n + c;
                const std::size_t i1 = i0 + 1;
                const std::size_t i2 = i0 + n;
                const std::size_t i3 = i2 + 1;
                const Vec3 v0 = local_vertex(g, i0);
                const Vec3 v1 = local_vertex(g, i1);
                const Vec3 v2 = local_vertex(g, i2);
                const Vec3 v3 = local_vertex(g, i3);
                const double corner = std::sqrt(
                    std::min({dot(v0 - p, v0 - p), dot(v1 - p, v1 - p), dot(v2 - p, v2 - p),
                              dot(v3 - p, v3 - p)}));
                const double size = std::max({norm(v3 - v0), norm(v2 - v1), norm(v1 - v0),
                                              norm(v2 - v0), norm(v3 - v1), norm(v3 - v2)});
                if (corner - size >= best) {
                    continue;
                }
                for (const auto& [a, b, t] : {std::array{v0, v2, v1}, std::array{v1, v2, v3}}) {
                    const Vec3 q = nearest_on_triangle(p, a, b, t);
                    best = std::min(best, norm(q - p));
                }
            }
        }
    }
    return best;
}

int SurfaceTiles::crack_sides(const SurfaceTile& tile) const {
    // Just beyond the middle of each side (a millionth of the tile)
    const double mid_lon = 0.5 * (tile.west + tile.east);
    const double mid_lat = 0.5 * (tile.south + tile.north);
    const double step_lon = 1e-6 * (tile.east - tile.west);
    const double step_lat = 1e-6 * (tile.north - tile.south);
    const std::array<std::array<double, 2>, 4> beyond = {{
        {mid_lon, tile.north + step_lat}, // SIDE_NORTH
        {mid_lon, tile.south - step_lat}, // SIDE_SOUTH
        {tile.west - step_lon, mid_lat},  // SIDE_WEST
        {tile.east + step_lon, mid_lat},  // SIDE_EAST
    }};
    int sides = 0;
    for (int side = 0; side < 4; ++side) {
        const auto [lon, lat] = beyond[static_cast<std::size_t>(side)];
        if (lat > 90.0 || lat < -90.0) {
            continue; // a pole: nothing beyond
        }
        const SurfaceTile* other = drawn_at(lon, lat);
        if (other == nullptr) {
            continue;
        }
        if (other->z != tile.z || !other->grid || !tile.grid ||
            other->heights.z != tile.heights.z ||
            other->heights.generation != tile.heights.generation) {
            sides |= 1 << side;
        }
    }
    return sides;
}

void SurfaceTiles::release_drapes(globe_device::RenderDevice& device, SurfaceTile& tile,
                                  long long before) {
    std::erase_if(tile.drapes, [&](Drape& drape) {
        if (drape.last_frame >= before) {
            return false;
        }
        destroy_drape(device, drape);
        return true;
    });
}

void SurfaceTiles::destroy_drape(globe_device::RenderDevice& device, Drape& drape) {
    for (int* handle : {&drape.buffer, &drape.index_buffer, &drape.skirt_buffer}) {
        if (*handle != 0) {
            device.destroy_buffer(*handle);
            *handle = 0;
        }
    }
}

void SurfaceTiles::follow_heights(SurfaceTile& tile) const {
    if (heights == nullptr) {
        if (!tile.bounds_ready) {
            tile.compute_bounds();
        }
        return;
    }
    const globe_terrain::TileSource now = heights->source(tile.z, tile.x, tile.y);
    const bool changed = !tile.bounds_ready || globe_terrain::replaces(now, tile.heights);
    // No heights over it yet (the store prepares those of the tiles drawn): its bounds
    // reach as high as the highest ground drawn, so that a tile whose hills may rise into
    // view is drawn, and so prepared. Without that, one whose ground at sea level is out of
    // view was never drawn: next to the camera, its hills were missing.
    const bool unknown = heights->layer() && now.z < 0;
    const double assumed = std::max(heights->max_height(), globe_terrain::GEOID_HIGHEST);
    if (!changed && !(unknown && assumed > tile.assumed_highest)) {
        return;
    }
    tile.heights = now;
    if (heights->layer()) {
        std::array<double, 2> b = heights->bounds(now, {tile.west, tile.south, tile.east, tile.north});
        if (unknown) {
            b[1] = std::max(b[1], assumed);
            tile.assumed_highest = assumed;
        }
        tile.compute_bounds(b[0], b[1]);
    } else {
        tile.compute_bounds();
    }
    if (changed) {
        tile.mesh_stale = tile.mesh != 0;
    }
}

std::vector<DrawSpec> SurfaceTiles::tile_specs(const SurfaceTile& tile, long long frame_no,
                                               double now) {
    std::vector<DrawSpec> specs;
    if (!visible.empty()) {
        const std::vector<DrawSpec> bottom = layer_draws(*visible[0], tile, frame_no, now);
        const bool covered =
            visible[0]->kind == KIND_GEOGRAPHIC && visible[0]->opacity >= 1.0 && !bottom.empty();
        if (!covered) {
            specs.push_back(fill_spec());
        }
        specs.insert(specs.end(), bottom.begin(), bottom.end());
        for (std::size_t i = 1; i < visible.size(); ++i) {
            const std::vector<DrawSpec> more = layer_draws(*visible[i], tile, frame_no, now);
            specs.insert(specs.end(), more.begin(), more.end());
        }
    } else {
        specs.push_back(fill_spec());
    }
    if (!ground_images.empty()) {
        const std::vector<DrawSpec> images = image_specs(tile);
        specs.insert(specs.end(), images.begin(), images.end());
    }
    return specs;
}

/// A grid's draws on a tile (image_specs): s, t from the tile's u, v through to_image's
/// affine rows; with a seam once, else once for each turn of the tile's longitudes that
/// overlaps the grid.
static void grid_specs(const GroundImage& grid, const SurfaceTile& tile,
                       std::vector<DrawSpec>& specs) {
    const double width = tile.east - tile.west;
    const double height = tile.north - tile.south;
    std::vector<double> wests;
    bool overlaps = false;
    for (const double turn : {-360.0, 0.0, 360.0}) {
        const double west = tile.west + turn;
        if (west < grid.bounds[2] && west + width > grid.bounds[0]) {
            overlaps = true;
            wests.push_back(west);
        }
    }
    if (grid.seam && overlaps) {
        const double middle = tile.west + 0.5 * width;
        const double turned =
            *grid.seam + std::fmod(std::fmod(middle - *grid.seam, 360.0) + 360.0, 360.0);
        wests = {tile.west + (turned - middle)};
    }
    const std::array<double, 9>& h = grid.to_image;
    for (const double west : wests) {
        // u, v -> (west + u x width, north - v x height) -> s = a lon + c, t = e lat + f
        DrawSpec spec;
        spec.texture = grid.texture;
        spec.mode = globe_device::SURFACE_MODE_GRID;
        spec.opacity = grid.opacity;
        spec.s_scale = h[0] * width;
        spec.s_offset = h[0] * west + h[2];
        spec.t_scale = -h[4] * height;
        spec.t_offset = h[4] * tile.north + h[5];
        spec.clip = {grid.constants[0], grid.constants[1], grid.constants[2], grid.constants[3]};
        spec.fill = {grid.constants[4], grid.constants[5], grid.constants[6], grid.constants[7]};
        spec.cap_north = {grid.constants[8], grid.constants[9], grid.constants[10],
                          grid.constants[11]};
        spec.cap_south = {grid.constants[12], grid.constants[13], grid.constants[14],
                          grid.constants[15]};
        spec.level = tile.z;
        specs.push_back(spec);
    }
}

std::vector<DrawSpec> SurfaceTiles::image_specs(const SurfaceTile& tile) const {
    std::vector<DrawSpec> specs;
    const double width = tile.east - tile.west;
    const double height = tile.north - tile.south;
    for (const GroundImage& image : ground_images) {
        if (image.texture == 0 || tile.south >= image.bounds[3] || tile.north <= image.bounds[1]) {
            continue;
        }
        if (image.mode == globe_device::SURFACE_MODE_GRID) {
            grid_specs(image, tile, specs);
            continue;
        }
        for (const double turn : {-360.0, 0.0, 360.0}) {
            const double west = tile.west + turn;
            if (west >= image.bounds[2] || west + width <= image.bounds[0]) {
                continue;
            }
            // u, v -> (west + u x width, north - v x height) -> the image's s, t
            const std::array<double, 9>& h = image.to_image;
            DrawSpec spec;
            spec.texture = image.texture;
            spec.mode = globe_device::SURFACE_MODE_IMAGE;
            spec.opacity = image.opacity;
            spec.clip = {0.0, 1.0, 0.0, 1.0};
            spec.level = tile.z;
            Rgba* rows[3] = {&spec.fill, &spec.cap_north, &spec.cap_south};
            for (std::size_t r = 0; r < 3; ++r) {
                const double a = h[r * 3];
                const double b = h[r * 3 + 1];
                const double c = h[r * 3 + 2];
                *rows[r] = {a * width, -b * height, a * west + b * tile.north + c, 0.0};
            }
            specs.push_back(spec);
        }
    }
    return specs;
}

void SurfaceTiles::build_draws(globe_device::RenderDevice& device,
                               const std::vector<SurfaceTile*>& tiles,
                               const globe_camera::GlobeCamera& camera,
                               std::vector<globe_device::DepthSlice>& slices, double height_gap,
                               long long frame_no, double now) {
    ensure_shared(device);
    missed.clear(); // this frame's, from here
    const Vec3 eye = camera.eye();
    const Mat3 rotation = camera.view_rotation();
    const std::size_t n = tiles.size();
    std::vector<Vec3> centres(n);
    std::vector<Vec3> bounds(n);
    std::vector<double> radii(n);
    std::vector<globe_device::DrawCommand> draws;
    std::vector<std::size_t> tile_index;
    std::vector<std::array<double, 32>> rows;
    std::vector<double> shadings;
    int max_level = 0;
    last_mesh_builds = 0;
    for (std::size_t i = 0; i < n; ++i) {
        SurfaceTile& tile = *tiles[i];
        if (heights != nullptr) {
            // Heights that came during the frame; or, for a new mesh, what there is now
            const globe_terrain::TileSource source = heights->source(tile.z, tile.x, tile.y);
            if (globe_terrain::replaces(source, tile.heights) ||
                (tile.mesh == 0 && !(source == tile.heights))) {
                tile.heights = source;
                tile.mesh_stale = true;
            }
        }
        if (tile.mesh == 0 || tile.mesh_stale) {
            make_mesh(device, tile);
        }
        tile.last_frame = frame_no;
        tile.drawn_frame = frame_no;
        for (SurfaceTile* p = &tile; p != nullptr; p = p->parent) {
            if (p->cover_frame != frame_no) {
                p->cover_frame = frame_no;
                p->cover_level = tile.heights.z;
            } else {
                p->cover_level = std::max(p->cover_level, tile.heights.z);
            }
        }
        if (!tile.drapes.empty()) {
            release_drapes(device, tile, frame_no - DRAPE_KEEP_FRAMES);
        }
        centres[i] = *tile.centre;
        bounds[i] = {tile.cx, tile.cy, tile.cz};
        radii[i] = tile.radius + tile.skirt;
        max_level = std::max(max_level, tile.z);
        for (const DrawSpec& spec : tile_specs(tile, frame_no, now)) {
            draws.push_back({globe_device::PIPELINE_SURFACE, tile.mesh, index_buffer, index_count,
                             spec.texture, 0, 0});
            tile_index.push_back(i);
            rows.push_back(spec_row(spec, tile));
            shadings.push_back(spec.shading);
        }
    }
    last_draw_count = static_cast<int>(draws.size());
    last_tile_count = static_cast<int>(n);
    last_max_level = max_level;
    const double gap[1] = {height_gap};
    const globe_depth::DepthRange range =
        globe_depth::view_depths(bounds, radii, eye, rotation, gap, camera.cos_half_diagonal());
    drawn = tiles;
    drawn_nearest = range.nearest;
    drawn_farthest = range.farthest;
    drawn_frame = frame_no;
    drape_budget = DRAPES_PER_FRAME;
    drapes_wanted = false;
    drawn_cracks.assign(n, 0);
    if (heights != nullptr && heights->layer() != nullptr) {
        for (std::size_t i = 0; i < n; ++i) {
            drawn_cracks[i] = crack_sides(*tiles[i]);
        }
    }
    // FNV-1a over the tiles and their meshes' grids
    std::uint64_t signature = 14695981039346656037ull;
    const auto mix = [&](std::uint64_t value) {
        signature = (signature ^ value) * 1099511628211ull;
    };
    for (const SurfaceTile* tile : tiles) {
        mix(reinterpret_cast<std::uintptr_t>(tile));
        mix(tile->grid ? static_cast<std::uint64_t>(tile->grid->version) : 0u);
    }
    drawn_signature = signature;
    if (draws.empty()) {
        return;
    }
    const Mat4 view = gm::view_matrix_4(rotation);
    for (globe_device::DepthSlice& slice : slices) {
        std::vector<std::size_t> keep;
        for (std::size_t k = 0; k < draws.size(); ++k) {
            const std::size_t t = tile_index[k];
            if (range.farthest[t] >= slice.near_plane && range.nearest[t] <= slice.far_plane) {
                keep.push_back(k);
            }
        }
        if (keep.empty()) {
            continue;
        }
        const Mat4 vp = slice.projection * view;
        // Each tile's matrix: the view-projection with its last column relative to the
        // tile's centre, in float64, column-major.
        std::vector<std::array<double, 16>> mvps(n);
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 rel = centres[i] - eye;
            Mat4 m = vp;
            for (int r = 0; r < 4; ++r) {
                m.m[r][3] =
                    rel.x * vp.m[r][0] + rel.y * vp.m[r][1] + rel.z * vp.m[r][2] + vp.m[r][3];
            }
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    mvps[i][static_cast<std::size_t>(c * 4 + r)] = m.m[r][c];
                }
            }
        }
        std::vector<globe_device::DrawCommand> kept;
        std::vector<globe_device::Row> block;
        for (std::size_t k : keep) {
            globe_device::Row row{};
            for (int j = 0; j < 16; ++j) {
                row[static_cast<std::size_t>(j)] = mvps[tile_index[k]][static_cast<std::size_t>(j)];
            }
            for (int j = 0; j < 32; ++j) {
                row[static_cast<std::size_t>(16 + j)] = rows[k][static_cast<std::size_t>(j)];
            }
            row[45] = slice.cut_near;
            row[46] = slice.cut_far;
            if (lit) {
                const Vec3& c = centres[tile_index[k]];
                row[48] = c.x;
                row[49] = c.y;
                row[50] = c.z;
                row[51] = shadings[k];
                // The tile's centre from the eye, for the shadows' lookup (surface.vert)
                row[52] = c.x - eye.x;
                row[53] = c.y - eye.y;
                row[54] = c.z - eye.z;
            }
            kept.push_back(draws[k]);
            block.push_back(row);
        }
        slice.add(kept, block);
    }
}

std::vector<globe_shadows::Caster> SurfaceTiles::shadow_casters() const {
    std::vector<globe_shadows::Caster> out;
    out.reserve(drawn.size());
    for (const SurfaceTile* tile : drawn) {
        if (tile->mesh == 0 || !tile->centre) {
            continue;
        }
        out.push_back({{globe_device::PIPELINE_SURFACE_SHADOW, tile->mesh, index_buffer,
                        index_count, 0, 0, 0},
                       {tile->cx, tile->cy, tile->cz},
                       tile->radius + tile->skirt,
                       *tile->centre,
                       std::nullopt,
                       std::nullopt});
    }
    return out;
}

std::array<double, 32> SurfaceTiles::spec_row(const DrawSpec& spec, const SurfaceTile& tile) const {
    // A polar draw has no colours: its projection and placement take their places.
    const bool polar = spec.mode == globe_device::SURFACE_MODE_POLAR;
    const Rgba& f = polar ? spec.polar : spec.fill;
    const Rgba& cn = polar ? spec.place : spec.cap_north;
    const Rgba& cs = spec.cap_south;
    return {spec.s_scale,
            spec.s_offset,
            0.0,
            0.0,
            spec.t_scale,
            spec.t_offset,
            static_cast<double>(spec.mode),
            spec.opacity,
            tile.north,
            tile.north - tile.south,
            spec.limit,
            feather,
            spec.clip[0],
            spec.clip[1],
            spec.clip[2],
            spec.clip[3],
            f[0],
            f[1],
            f[2],
            f[3],
            cn[0],
            cn[1],
            cn[2],
            cn[3],
            cs[0],
            cs[1],
            cs[2],
            cs[3],
            static_cast<double>(spec.level),
            0.0,
            0.0,
            spec.to_caps ? 1.0 : 0.0};
}

// ----------------------------------------------------------------- memory

void SurfaceTiles::evict(globe_device::RenderDevice& device, long long frame_no) {
    if (loaded_count > texture_budget) {
        std::vector<ImageryTile*> candidates;
        for (const auto& l : layers) {
            for (const auto& imagery : l->tiles) {
                if (imagery->state == STATE_LOADED && imagery->last_frame < frame_no &&
                    imagery->z > 1) {
                    candidates.push_back(imagery.get());
                }
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const ImageryTile* a, const ImageryTile* b) {
                             return a->last_frame < b->last_frame;
                         });
        for (ImageryTile* imagery : candidates) {
            if (loaded_count <= texture_budget) {
                break;
            }
            device.destroy_texture(imagery->texture);
            imagery->texture = 0;
            imagery->state = STATE_NONE;
            loaded_count -= 1;
        }
    }
    if (static_cast<int>(meshed.size()) > MESH_BUDGET) {
        std::stable_sort(meshed.begin(), meshed.end(),
                         [](const SurfaceTile* a, const SurfaceTile* b) {
                             return a->last_frame < b->last_frame;
                         });
        const std::size_t keep_from =
            meshed.size() - static_cast<std::size_t>((MESH_BUDGET * 4) / 5);
        std::vector<SurfaceTile*> kept;
        for (std::size_t i = 0; i < meshed.size(); ++i) {
            SurfaceTile* tile = meshed[i];
            if (i < keep_from && tile->last_frame < frame_no) {
                device.destroy_buffer(tile->mesh);
                tile->mesh = 0;
                tile->centre.reset();
                tile->grid.reset();
                release_drapes(device, *tile);
            } else {
                kept.push_back(tile);
            }
        }
        meshed = std::move(kept);
    }
}

void SurfaceTiles::release_layer(globe_device::RenderDevice& device, ImageryLayer& l) {
    for (const auto& imagery : l.tiles) {
        if (imagery->state == STATE_LOADED) {
            device.destroy_texture(imagery->texture);
            loaded_count -= 1;
        }
        imagery->state = STATE_NONE;
        imagery->texture = 0;
    }
    l.clear_tiles();
}

void SurfaceTiles::release_retired(globe_device::RenderDevice& device) {
    for (const auto& l : retired) {
        release_layer(device, *l);
    }
    retired.clear();
}

void SurfaceTiles::gpu_lost() {
    std::vector<std::shared_ptr<ImageryLayer>> all = layers;
    all.insert(all.end(), retired.begin(), retired.end());
    for (const auto& l : all) {
        for (const auto& imagery : l->tiles) {
            if (imagery->state == STATE_LOADED) {
                imagery->state = STATE_NONE;
                imagery->texture = 0;
            }
        }
    }
    for (SurfaceTile* tile : meshed) {
        tile->mesh = 0;
        tile->centre.reset();
        tile->grid.reset();
        tile->drapes.clear();
    }
    meshed.clear();
    drawn.clear();
    drawn_cracks.clear();
    retired.clear();
    index_buffer = 0;
    loaded_count = 0;
}

} // namespace mapglobe::globe_tiles
