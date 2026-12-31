// Surface tiles and imagery (the tests that need no scene):
// Web Mercator draws (also tests/cases/web_mercator.json), fills and caps, downloads and
// retries, ancestors; a Web Mercator layer's cap colour, polar
// projections (against pyproj) and polar layers at the caps.

#include "case_runner.hpp"

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace gd = mapglobe::globe_device;
namespace gt = mapglobe::globe_tiles;

const char* BASEMAPS = R"({
  "natural_earth_50m": {
    "projection": "EPSG:4326", "top_left": [-180.0, 90.0], "resolution_z0": 0.703125,
    "matrix_size_z0": [2, 1], "tile_size": 256, "min_zoom": 0, "max_zoom": 5,
    "folder": "natural_earth_50m", "extension": "jpg", "background_color": "#74a3c5"
  },
  "osm_like": {
    "projection": "EPSG:3857", "top_left": [-20037508.342789244, 20037508.342789244],
    "resolution_z0": 156543.03392804097, "matrix_size_z0": [1, 1], "tile_size": 256,
    "min_zoom": 0, "max_zoom": 19, "folder": "osm_cache", "extension": "png",
    "url_template": "https://tiles.example.org/{z}/{x}/{y}.png"
  },
  "arctic": {
    "projection": "EPSG:3413", "top_left": [-4194304, 4194304], "resolution_z0": 8192,
    "matrix_size_z0": [2, 2], "tile_size": 512, "min_zoom": 0, "max_zoom": 4,
    "folder": "arctic", "extension": "jpg"
  },
  "antarctic": {
    "projection": "EPSG:3031", "top_left": [-4194304, 4194304], "resolution_z0": 8192,
    "matrix_size_z0": [2, 2], "tile_size": 512, "min_zoom": 0, "max_zoom": 4,
    "folder": "antarctic", "extension": "jpg"
  },
  "arctic_laea": {
    "projection": "EPSG:3575", "top_left": [-4889334.802955, 4889334.802955],
    "resolution_z0": 38197.92805, "matrix_size_z0": [1, 1], "tile_size": 256,
    "min_zoom": 0, "max_zoom": 10, "folder": "arctic_laea", "extension": "png"
  }
})";

class FakeHost : public gd::Host {
public:
    std::vector<std::pair<std::string, gd::RequestId>> reads;
    std::vector<std::tuple<std::string, std::string, std::string, gd::RequestId>> fetches;

    void read_image(const std::string& path, gd::RequestId request_id, double) override {
        reads.emplace_back(path, request_id);
    }
    void fetch_image(const std::string& url, const std::string& user_agent,
                     const std::string& save_path, gd::RequestId request_id) override {
        fetches.emplace_back(url, user_agent, save_path, request_id);
    }

    // The tile store's requests (docs/tile-store.md)
    std::vector<std::pair<gd::StoreTile, gd::RequestId>> store_reads;
    std::vector<std::tuple<std::string, gd::StoreTile, gd::RequestId>> store_fetches;

    void read_tile(const gd::StoreTile& tile, gd::RequestId request_id) override {
        store_reads.emplace_back(tile, request_id);
    }
    void fetch_tile(const std::string& url, const std::string&, const gd::StoreTile& tile,
                    gd::RequestId request_id) override {
        store_fetches.emplace_back(url, tile, request_id);
    }
    void clear() {
        reads.clear();
        fetches.clear();
        store_reads.clear();
        store_fetches.clear();
    }
    /// The one request of the zoom 0 tile since the last clear, as (kind, where, id): kind
    /// "store", "file" or "fetch"; where the store file, the file, or the URL and the store.
    std::tuple<std::string, std::string, gd::RequestId> root_request() const {
        std::vector<std::tuple<std::string, std::string, gd::RequestId>> found;
        for (const auto& [tile, id] : store_reads) {
            if (tile.z == 0) {
                found.emplace_back("store", tile.store, id);
            }
        }
        for (const auto& [path, id] : reads) {
            if (path.find("/0/0/0.") != std::string::npos) {
                found.emplace_back("file", path, id);
            }
        }
        for (const auto& [url, tile, id] : store_fetches) {
            if (tile.z == 0) {
                found.emplace_back("fetch", url + " -> " + tile.store, id);
            }
        }
        REQUIRE(found.size() == 1);
        return found[0];
    }
};

gt::TileSet tile_set(const std::string& name) {
    const std::vector<gt::TileSet> sets = gt::parse_tile_sets(BASEMAPS);
    return *gt::find_tile_set(sets, name);
}

std::shared_ptr<gt::ImageryLayer> geographic_layer() {
    return std::make_shared<gt::ImageryLayer>("natural_earth_50m", tile_set("natural_earth_50m"),
                                              "tiles");
}

std::shared_ptr<gt::ImageryLayer> mercator_layer(const std::string& root) {
    return std::make_shared<gt::ImageryLayer>("osm_like", tile_set("osm_like"), root);
}

std::shared_ptr<gt::ImageryLayer> polar_layer(const std::string& name) {
    return std::make_shared<gt::ImageryLayer>(name, tile_set(name), "tiles");
}

void use_layers(gt::SurfaceTiles& surface,
                const std::vector<std::shared_ptr<gt::ImageryLayer>>& layers) {
    surface.set_layers(layers);
    surface.visible = surface.visible_layers();
}

gt::ImageryTile& mark_loaded(gt::ImageryLayer& layer, int z, int x, int y, int texture) {
    gt::ImageryTile& imagery = layer.tile(z, x, y);
    imagery.state = gt::STATE_LOADED;
    imagery.texture = texture;
    return imagery;
}

/// A tile at level 2 asks for its imagery; the requests go out.
void request_root(gt::SurfaceTiles& surface, FakeHost& host, double now) {
    gt::SurfaceTile tile(2, 0, 0, nullptr);
    tile.distance = 1000.0;
    surface.tile_specs(tile, static_cast<long long>(now * 10) + 1, now);
    surface.issue_requests(host);
}

/// The zoom 0 tile of a Web Mercator layer arrives: its top row (r, g, b), its bottom row
/// (v, v, v), the rest black.
void deliver_root(gt::SurfaceTiles& surface, gt::ImageryLayer& layer,
                  std::array<std::uint8_t, 3> top, std::uint8_t bottom) {
    std::vector<std::uint8_t> pixels(256 * 256 * 4, 0);
    for (std::size_t i = 0; i < 256 * 256; ++i) {
        pixels[4 * i + 3] = 255;
    }
    for (std::size_t x = 0; x < 256; ++x) {
        pixels[4 * x] = top[0];
        pixels[4 * x + 1] = top[1];
        pixels[4 * x + 2] = top[2];
        const std::size_t last = 4 * (255 * 256 + x);
        pixels[last] = pixels[last + 1] = pixels[last + 2] = bottom;
    }
    auto imagery = layer.tile_ptr(0, 0, 0);
    imagery->state = gt::STATE_REQUESTED;
    surface.requests[42] = imagery;
    imagery->source = gt::SOURCE_URL;
    layer.urls_in_flight = 1;
    REQUIRE(surface.image_ready(42, 256, 256, pixels));
}

/// One tile's story at a time: the request caps are lifted so that the other tiles asked
/// for at the same time do not get in the way.
void lift_caps(gt::SurfaceTiles& surface) {
    surface.max_in_flight_files = 1000;
    surface.max_in_flight_urls = 1000;
}

const std::string ROOT_URL = "https://tiles.example.org/0/0/0.png";

} // namespace

TEST_CASE("tiles: points land where pyproj puts them (web_mercator.json)") {
    const cases::json document = cases::load("web_mercator");
    for (const cases::json& c : document["cases"]) {
        const double lon = c["lon"].get<double>();
        const double lat = c["lat"].get<double>();
        const int level = c["level"].get<int>();
        CAPTURE(lon);
        CAPTURE(lat);
        auto layer = mercator_layer("");
        layer->tile_set.min_zoom = level;
        layer->tile_set.max_zoom = level;
        gt::SurfaceTiles surface;
        use_layers(surface, {layer});
        const int z = std::max(level - 1, 0);
        const double size = 180.0 / (1 << z);
        gt::SurfaceTile tile(z, static_cast<int>(std::floor((lon + 180.0) / size)),
                             static_cast<int>(std::floor((90.0 - lat) / size)), nullptr);
        tile.distance = 1000.0;
        mark_loaded(*layer, level, c["tile_x"].get<int>(), c["tile_y"].get<int>(), 77);
        std::vector<gt::DrawSpec> mine;
        for (const gt::DrawSpec& spec : surface.mercator_draws(*layer, tile, 1, 0.0)) {
            if (spec.texture == 77) {
                mine.push_back(spec);
            }
        }
        REQUIRE(mine.size() == 1);
        const gt::DrawSpec& spec = mine[0];
        const double u = (lon - tile.west) / (tile.east - tile.west);
        const double v = (gt::mercator_y(tile.north) - gt::mercator_y(lat)) /
                         (gt::mercator_y(tile.north) - gt::mercator_y(tile.south));
        const double s = spec.s_scale * u + spec.s_offset;
        const double t = spec.t_scale * v + spec.t_offset;
        CHECK(std::abs(s - c["s"].get<double>()) <= 1e-6);
        CHECK(std::abs(t - c["t"].get<double>()) <= 1e-6);
        CHECK((spec.clip[0] <= s && s <= spec.clip[1] && spec.clip[2] <= t && t <= spec.clip[3]));
    }
}

TEST_CASE("tiles: the Mercator level matches the surface texels") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    CHECK(surface.layer_level(*layer, gt::SurfaceTile(6, 70, 31, nullptr)) == 7); // the equator
    CHECK(surface.layer_level(*layer, gt::SurfaceTile(6, 70, 9, nullptr)) == 6);  // 61.9 to 64.7 N
}

TEST_CASE("tiles: rows cover the tile and fall back to an ancestor") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    gt::SurfaceTile tile(5, 34, 6, nullptr); // 56.25 to 61.875 N
    tile.distance = 1000.0;
    mark_loaded(*layer, 0, 0, 0, 5); // only the root tile is loaded
    const std::vector<gt::DrawSpec> specs = surface.mercator_draws(*layer, tile, 1, 0.0);
    const int level = surface.layer_level(*layer, tile);
    REQUIRE(specs.size() >= 2);
    const double count = 1 << level;
    const double pi = std::numbers::pi;
    const double y_top = (pi - gt::mercator_y(tile.north)) / (2.0 * pi) * count;
    const double y_bottom = (pi - gt::mercator_y(tile.south)) / (2.0 * pi) * count;
    std::vector<std::pair<double, double>> covered;
    for (const gt::DrawSpec& spec : specs) {
        CHECK(spec.texture == 5);
        covered.emplace_back(spec.clip[2] * count, spec.clip[3] * count);
    }
    std::sort(covered.begin(), covered.end());
    CHECK(covered.front().first <= y_top + 1e-9);
    CHECK(covered.back().second >= y_bottom - 1e-9);
    for (std::size_t i = 1; i < covered.size(); ++i) {
        // neighbouring rows overlap a little (no gaps), by much less than a texel
        CHECK(covered[i].first < covered[i - 1].second);
        CHECK(covered[i - 1].second - covered[i].first < 1e-3);
    }
    // every row was asked for at its own level, before its ancestors
    std::set<int> wanted_levels;
    for (const auto& imagery : surface.wanted) {
        wanted_levels.insert(imagery->z);
    }
    CHECK(wanted_levels.contains(level));
}

TEST_CASE("tiles: the pole edge fades and stops") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    mark_loaded(*layer, 0, 0, 0, 5);
    CHECK(surface.mercator_draws(*layer, gt::SurfaceTile(7, 10, 2, nullptr), 1, 0.0).empty());
    gt::SurfaceTile edge(7, 10, 3, nullptr); // 84.38 to 85.78 N: across the limit
    edge.distance = 1000.0;
    const std::vector<gt::DrawSpec> specs = surface.mercator_draws(*layer, edge, 1, 0.0);
    REQUIRE(specs.size() == 1);
    CHECK(specs[0].limit == doctest::Approx(gt::MERCATOR_LIMIT)); // the shader fades it out
}

TEST_CASE("tiles: no refining for Mercator beyond its limit") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    mapglobe::globe_camera::GlobeCamera camera;
    gt::SelectionContext ctx(camera, 1.0, 1e7);
    ctx.sse_factor = 1000.0;
    // At 200 km a level 6 tile's texels are about 6 pixels (split for sharper imagery)
    // while its mesh is within a hundredth of a pixel (no split for the geometry).
    gt::SurfaceTile cap(6, 10, 0, nullptr); // 87.19 to 90 N
    cap.distance = 2.0e5;
    CHECK_FALSE(surface.should_refine(cap, ctx));
    gt::SurfaceTile below(6, 10, 3, nullptr); // 78.75 to 81.56 N
    below.distance = 2.0e5;
    CHECK(surface.should_refine(below, ctx));
}

TEST_CASE("tiles: a narrower field of view draws finer tiles") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    mapglobe::globe_camera::GlobeCamera camera;
    camera.lon = 10.7;
    camera.lat = 59.9;
    camera.height = 20000.0;
    camera.set_viewport(800.0, 600.0, 1.0);
    long long frame = 0;
    const auto deepest = [&](double fov) {
        camera.fov_y = fov;
        const gt::SelectionContext ctx(camera, 1.0, camera.near_far(0.0, 0.0).far_plane);
        int z = 0;
        for (const gt::SurfaceTile* tile : surface.select(ctx, ++frame)) {
            z = std::max(z, tile->z);
        }
        return z;
    };
    const int at_40 = deepest(40.0);
    CHECK(at_40 > 8);
    // tan(20 degrees) / tan(5 degrees) = 4.2: a pixel shows a quarter as much, two levels
    CHECK(deepest(10.0) == at_40 + 2);
    CHECK(deepest(90.0) < at_40);
    CHECK(deepest(40.0) == at_40);

    // From the Moon's distance at 0.01 degrees, a pixel is 110 m (at 40 degrees from
    // 20 km, 24 m): two levels coarser, not the whole Earth's
    const mapglobe::Vec3 target = mapglobe::globe_math::geodetic_point(10.7, 59.9, 0.0);
    const mapglobe::Vec3 eye = mapglobe::globe_math::geodetic_point(10.7, 30.0, 3.8e8);
    camera.set_pose_with_roll(eye, (target - eye) / norm(target - eye),
                              mapglobe::globe_math::enu_axes(10.7, 59.9).north);
    const int from_the_moon = deepest(0.01);
    CHECK(from_the_moon >= at_40 - 3);
    CHECK(from_the_moon <= at_40 - 1);
}

TEST_CASE("tiles: the fill and caps under a Mercator layer") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    gt::SurfaceTile tile(3, 2, 0, nullptr);
    tile.distance = 1000.0;
    const std::vector<gt::DrawSpec> specs = surface.tile_specs(tile, 1, 0.0);
    CHECK(specs[0].mode == gd::SURFACE_MODE_FILL);
    CHECK(specs[0].limit == doctest::Approx(gt::MERCATOR_LIMIT));
    // The zoom 0 tile arrives: the caps take its top and bottom rows.
    std::vector<std::uint8_t> pixels(256 * 256 * 4, 0);
    for (std::size_t i = 0; i < 256 * 256; ++i) {
        pixels[4 * i + 3] = 255;
    }
    for (std::size_t x = 0; x < 256; ++x) {
        pixels[4 * x] = 200;
        pixels[4 * x + 1] = 220;
        pixels[4 * x + 2] = 240;
        const std::size_t last = 4 * (255 * 256 + x);
        pixels[last] = pixels[last + 1] = pixels[last + 2] = 250;
    }
    auto imagery = layer->tile_ptr(0, 0, 0);
    imagery->state = gt::STATE_REQUESTED;
    surface.requests[42] = imagery;
    imagery->source = gt::SOURCE_URL;
    layer->urls_in_flight = 1;
    surface.image_ready(42, 256, 256, pixels);
    const auto caps = layer->cap_colours(gt::DEFAULT_BACKGROUND);
    CHECK(caps[0][2] == doctest::Approx(240.0 / 255.0).epsilon(1e-6));
    CHECK(caps[1][0] == doctest::Approx(250.0 / 255.0).epsilon(1e-6));
    layer->cap_north = gt::Rgba{1.0, 0.0, 0.0, 1.0}; // set in basemaps.json: wins
    CHECK(layer->cap_colours(gt::DEFAULT_BACKGROUND)[0] == gt::Rgba{1.0, 0.0, 0.0, 1.0});
}

TEST_CASE("tiles: no fill when the base layer covers the tile") {
    auto base = geographic_layer();
    auto top = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {base, top});
    gt::SurfaceTile tile(3, 2, 0, nullptr);
    tile.distance = 1000.0;
    mark_loaded(*base, 0, 0, 0, 3);
    mark_loaded(*top, 0, 0, 0, 4);
    const std::vector<gt::DrawSpec> specs = surface.tile_specs(tile, 1, 0.0);
    CHECK(specs[0].mode == gd::SURFACE_MODE_GEOGRAPHIC);
    CHECK(specs[0].texture == 3);
    CHECK(specs.back().mode == gd::SURFACE_MODE_MERCATOR);
    base->opacity = 0.5; // a see-through base needs the fill
    CHECK(surface.tile_specs(tile, 2, 0.0)[0].mode == gd::SURFACE_MODE_FILL);
}

TEST_CASE("tiles: a local file first, then a download into the cache") {
    auto layer = mercator_layer("cache_root");
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    surface.user_agent = "TestApp/1.0";
    request_root(surface, host, 0.0);
    CHECK(host.fetches.empty());
    const auto [path, request_id] = host.reads.at(0);
    CHECK(path == "cache_root/osm_cache/0/0/0.png");
    surface.image_failed(request_id, true, 0.0, 0.0); // not in the cache
    host.reads.clear();
    request_root(surface, host, 0.1);
    const auto [url, agent, save_path, fetch_id] = host.fetches.at(0);
    CHECK(url == ROOT_URL);
    CHECK(agent == "TestApp/1.0");
    CHECK(save_path == path);
    const std::uint8_t pixel[4] = {0, 0, 0, 0};
    surface.image_ready(fetch_id, 1, 1, pixel);
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_DECODED);
}

TEST_CASE("tiles: downloads switched off wait") {
    auto layer = mercator_layer(""); // no cache folder: download only
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    surface.download_enabled = false;
    FakeHost host;
    request_root(surface, host, 0.0);
    CHECK(host.fetches.empty());
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_NONE); // not given up
    surface.download_enabled = true;
    request_root(surface, host, 0.1);
    CHECK(std::any_of(host.fetches.begin(), host.fetches.end(),
                      [](const auto& f) { return std::get<0>(f) == ROOT_URL; }));
}

TEST_CASE("tiles: retries back off, and Retry-After") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    request_root(surface, host, 0.0);
    const auto [url, agent, save_path, request_id] = host.fetches.at(0);
    CHECK(save_path.empty());
    surface.image_failed(request_id, false, 0.0, 0.0); // a 503, say
    const gt::ImageryTile& imagery = layer->tile(0, 0, 0);
    CHECK(imagery.state == gt::STATE_WAITING);
    CHECK(imagery.retry_at == doctest::Approx(2.0));
    host.fetches.clear();
    request_root(surface, host, 1.0);
    CHECK_FALSE(std::any_of(host.fetches.begin(), host.fetches.end(),
                            [](const auto& f) { return std::get<0>(f) == ROOT_URL; }));
    host.fetches.clear();
    request_root(surface, host, 2.5);
    std::vector<gd::RequestId> retry;
    for (const auto& f : host.fetches) {
        if (std::get<0>(f) == ROOT_URL) {
            retry.push_back(std::get<3>(f));
        }
    }
    REQUIRE(retry.size() == 1);
    surface.image_failed(retry[0], false, 30.0, 2.5); // Retry-After: 30
    CHECK(imagery.retry_at == doctest::Approx(32.5));
}

TEST_CASE("tiles: missing, and too many attempts") {
    auto layer = mercator_layer("");
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    request_root(surface, host, 0.0);
    gd::RequestId root = -1;
    for (const auto& f : host.fetches) {
        if (std::get<0>(f) == ROOT_URL) {
            root = std::get<3>(f);
        }
    }
    surface.image_failed(root, true, 0.0, 0.0); // 404
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_MISSING);
    auto imagery = layer->tile_ptr(1, 0, 0);
    for (int attempt = 0; attempt < gt::MAX_ATTEMPTS; ++attempt) {
        imagery->state = gt::STATE_REQUESTED;
        imagery->source = gt::SOURCE_URL;
        surface.requests[100 + attempt] = imagery;
        layer->urls_in_flight += 1;
        surface.image_failed(100 + attempt, false, 0.0, 0.0);
    }
    CHECK(imagery->state == gt::STATE_MISSING);
}

TEST_CASE("tiles: a store layer reads its packages, its cache, its folder, then downloads") {
    auto layer = mercator_layer("root");
    layer->packages = {"root/norway.gpkg", "root/europe.gpkg"};
    layer->cache = "root/osm_cache.gpkg";
    layer->tile_set.cache_days = 30.0;
    layer->tile_set.cache_mb = 500.0;
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    double now = 0.0;
    const std::vector<std::pair<std::string, std::string>> expected = {
        {"store", "root/norway.gpkg"},
        {"store", "root/europe.gpkg"},
        {"store", "root/osm_cache.gpkg"},
        {"file", "root/osm_cache/0/0/0.png"},
        {"fetch", ROOT_URL + " -> root/osm_cache.gpkg"}};
    for (const auto& [kind, where] : expected) {
        CAPTURE(kind);
        CAPTURE(where);
        host.clear();
        request_root(surface, host, now);
        const auto [got_kind, got_where, id] = host.root_request();
        CHECK(got_kind == kind);
        CHECK(got_where == where);
        if (kind != "fetch") {
            surface.image_failed(id, true, 0.0, now); // not there
        } else {
            const std::uint8_t pixel[4] = {0, 0, 0, 0};
            surface.image_ready(id, 1, 1, pixel);
        }
        now += 0.1;
    }
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_DECODED);
    // What a store request carries: the tile set, to make the cache file, and its rules
    const gd::StoreTile& tile = std::get<1>(host.store_fetches.at(0));
    CHECK(tile.name == "osm_like");
    CHECK(gt::parse_tile_set(tile.name, tile.entry).url_template ==
          "https://tiles.example.org/{z}/{x}/{y}.png");
    CHECK(tile.cache_days == 30.0);
    CHECK(tile.cache_mb == 500.0);
    CHECK(host.fetches.empty()); // never the folder's old download path
}

TEST_CASE("tiles: a store's recorded 404 is not asked for") {
    auto layer = mercator_layer("root");
    layer->cache = "root/osm_cache.gpkg";
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    request_root(surface, host, 0.0);
    const auto [kind, where, id] = host.root_request();
    CHECK(kind == "store");
    CHECK(surface.tile_missing(id));
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_MISSING);
    CHECK(layer->files_in_flight == static_cast<int>(host.store_reads.size()) - 1);
    host.clear();
    request_root(surface, host, 0.1);
    for (const auto& [url, tile, fetch_id] : host.store_fetches) {
        CHECK(tile.z != 0);
    }
    CHECK_FALSE(surface.tile_missing(id)); // answered already
}

TEST_CASE("tiles: a store layer without a URL, and with downloads off") {
    auto layer = geographic_layer();
    layer->cache = "tiles/natural_earth_50m.gpkg";
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    double now = 0.0;
    for (const char* where : {"tiles/natural_earth_50m.gpkg", "tiles/natural_earth_50m/0/0/0.jpg"}) {
        host.clear();
        request_root(surface, host, now); // a new frame each time
        const auto [kind, got, id] = host.root_request();
        CHECK(got == where);
        surface.image_failed(id, true, 0.0, now);
        now += 0.1;
    }
    host.clear();
    request_root(surface, host, now);
    CHECK(layer->tile(0, 0, 0).state == gt::STATE_MISSING); // no URL: nothing left
    CHECK(host.store_fetches.empty());

    auto online = mercator_layer(""); // no folder
    online->cache = "osm_cache.gpkg";
    gt::SurfaceTiles other;
    lift_caps(other);
    use_layers(other, {online});
    other.download_enabled = false;
    host.clear();
    request_root(other, host, 0.0);
    const auto [kind, got, id] = host.root_request();
    CHECK(got == "osm_cache.gpkg");
    other.image_failed(id, true, 0.0, 0.0);
    host.clear();
    request_root(other, host, 0.1);
    CHECK(host.store_fetches.empty());
    CHECK(online->tile(0, 0, 0).state == gt::STATE_NONE); // waits for downloads
    other.download_enabled = true;
    host.clear();
    request_root(other, host, 0.2);
    CHECK(std::get<1>(host.root_request()) == ROOT_URL + " -> osm_cache.gpkg");
}

TEST_CASE("tiles: with packages only, a download is not kept") {
    auto layer = mercator_layer("");
    layer->packages = {"offline.gpkg"};
    gt::SurfaceTiles surface;
    lift_caps(surface);
    use_layers(surface, {layer});
    FakeHost host;
    request_root(surface, host, 0.0);
    const auto [kind, where, id] = host.root_request();
    CHECK(where == "offline.gpkg");
    surface.image_failed(id, true, 0.0, 0.0);
    host.clear();
    request_root(surface, host, 0.1);
    CHECK(std::get<1>(host.root_request()) == ROOT_URL + " -> ");
}

TEST_CASE("tiles: store reads count as file reads") {
    auto layer = mercator_layer("root");
    layer->cache = "root/osm_cache.gpkg";
    gt::SurfaceTiles surface;
    surface.max_in_flight_files = 2;
    use_layers(surface, {layer});
    FakeHost host;
    request_root(surface, host, 0.0);
    CHECK(host.store_reads.size() == 2);
    CHECK(layer->files_in_flight == 2);
    surface.image_failed(host.store_reads[0].second, true, 0.0, 0.0);
    CHECK(layer->files_in_flight == 1);
}

TEST_CASE("tiles: an ancestor's texture, then the tile's own") {
    auto layer = geographic_layer();
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    gd::RecordingDevice device;
    gt::SurfaceTile tile(7, 70, 15, nullptr);
    tile.distance = 1000.0;
    CHECK(surface.geographic_draws(*layer, tile, 1, 0.0).empty());
    // Load the level 5 tile that contains it: (5, 70 >> 2, 15 >> 2) = (5, 17, 3).
    auto imagery = layer->tile_ptr(5, 17, 3);
    imagery->state = gt::STATE_DECODED;
    imagery->pixels.assign(256 * 256 * 4, 0);
    imagery->width = 256;
    imagery->height = 256;
    surface.decoded.push_back(imagery);
    surface.upload_decoded(device, 10);
    const gt::DrawSpec spec = surface.geographic_draws(*layer, tile, 2, 0.0).at(0);
    CHECK(spec.texture == imagery->texture);
    CHECK(spec.s_scale == 0.25);
    CHECK(spec.t_scale == 0.25);
    CHECK(spec.s_offset == 0.5);  // 70 - 68 = 2
    CHECK(spec.t_offset == 0.75); // 15 - 12 = 3
}

// ----------------------------------------------------------------- the caps

TEST_CASE("tiles: a Web Mercator layer paints its cap colour beyond the limit") {
    auto base = geographic_layer();
    auto top = mercator_layer("");
    gt::SurfaceTiles surface;
    use_layers(surface, {base, top});
    mark_loaded(*base, 0, 0, 0, 3);
    mark_loaded(*base, 0, 1, 0, 3);
    gt::SurfaceTile cap(7, 10, 2, nullptr); // 85.78 to 87.19 N: wholly beyond the limit
    gt::SurfaceTile edge(7, 10, 3, nullptr); // 84.38 to 85.78 N: across it
    edge.distance = 1000.0;
    mark_loaded(*top, 0, 0, 0, 4);
    // No colour yet (neither set nor taken from the zoom 0 tile): the old fade
    CHECK(surface.mercator_draws(*top, cap, 1, 0.0).empty());
    REQUIRE(surface.mercator_draws(*top, edge, 1, 0.0).size() == 1);
    CHECK_FALSE(surface.mercator_draws(*top, edge, 1, 0.0)[0].cap_north[3] > 0.0);

    deliver_root(surface, *top, {14, 36, 78}, 232);
    auto imagery = top->tile_ptr(0, 0, 0);
    imagery->state = gt::STATE_LOADED;
    imagery->texture = 4;
    const gt::Rgba north = {14.0 / 255.0, 36.0 / 255.0, 78.0 / 255.0, 1.0};
    const std::vector<gt::DrawSpec> beyond = surface.mercator_draws(*top, cap, 2, 0.0);
    REQUIRE(beyond.size() == 1);
    CHECK(beyond[0].mode == gd::SURFACE_MODE_CAP);
    CHECK(beyond[0].cap_north == north);
    CHECK(beyond[0].limit == doctest::Approx(gt::MERCATOR_LIMIT));

    const std::vector<gt::DrawSpec> across = surface.mercator_draws(*top, edge, 2, 0.0);
    REQUIRE(across.size() == 2);
    CHECK(across[0].mode == gd::SURFACE_MODE_MERCATOR);
    CHECK(across[0].to_caps); // the imagery turns into the colour over the band
    CHECK(across[0].cap_north == north);
    CHECK(surface.spec_row(across[0], edge)[31] == 1.0); // params.w in surface.frag
    CHECK(across[1].mode == gd::SURFACE_MODE_CAP);

    // Over Natural Earth: the base, the imagery, the cap colour on top
    const std::vector<gt::DrawSpec> specs = surface.tile_specs(edge, 3, 0.0);
    REQUIRE(specs.size() == 3);
    CHECK(specs[0].mode == gd::SURFACE_MODE_GEOGRAPHIC);
    CHECK(specs[2].mode == gd::SURFACE_MODE_CAP);

    // A colour set in basemaps.json wins; a tile far from the poles has no cap draw
    top->cap_north = gt::Rgba{1.0, 0.0, 0.0, 1.0};
    CHECK(surface.mercator_draws(*top, cap, 4, 0.0)[0].cap_north == gt::Rgba{1.0, 0.0, 0.0, 1.0});
    gt::SurfaceTile middle(5, 34, 6, nullptr);
    middle.distance = 1000.0;
    for (const gt::DrawSpec& spec : surface.mercator_draws(*top, middle, 4, 0.0)) {
        CHECK(spec.mode == gd::SURFACE_MODE_MERCATOR);
    }
    // The south cap
    gt::SurfaceTile south(7, 10, 125, nullptr); // 85.78 to 87.19 S
    const std::vector<gt::DrawSpec> southern = surface.mercator_draws(*top, south, 4, 0.0);
    REQUIRE(southern.size() == 1);
    CHECK(southern[0].cap_south[0] == doctest::Approx(232.0 / 255.0));
}

TEST_CASE("tiles: polar projections land where pyproj puts them") {
    struct Point {
        const char* code;
        double lon;
        double lat;
        double x;
        double y;
    };
    // pyproj 3.8: Transformer.from_crs("EPSG:4326", code, always_xy=True)
    const Point points[] = {
        {"EPSG:3413", -45.0, 90.0, 0.0000, 0.0000},
        {"EPSG:3413", 0.0, 80.0, 767861.6061, -767861.6061},
        {"EPSG:3413", 100.0, 85.05, 307747.0025, 439508.2682},
        {"EPSG:3413", -170.5, 70.0, -1781225.8523, 1270536.0528},
        {"EPSG:3031", 0.0, -90.0, 0.0000, 0.0000},
        {"EPSG:3031", 45.0, -82.0, 615591.1516, 615591.1516},
        {"EPSG:3031", -120.0, -75.0, -1419227.9158, -819391.6192},
        {"EPSG:3575", 10.0, 85.0, 0.0000, -558278.4075},
        {"EPSG:3575", -80.0, 82.05, -887197.7098, -0.0000},
        {"EPSG:3575", 170.0, 60.0, 1132024.9572, 3110213.0082},
        {"EPSG:3995", 20.0, 88.0, 74329.8902, -204219.6948},
        {"EPSG:3976", -60.0, -84.0, -563379.4302, 325267.2657},
        {"EPSG:3571", 180.0, 89.999, 0.0000, -111.6940},
    };
    for (const Point& point : points) {
        CAPTURE(point.code);
        CAPTURE(point.lat);
        const std::optional<gt::PolarProjection> p = gt::polar_projection(point.code);
        REQUIRE(p);
        const std::array<double, 2> xy = gt::polar_xy(*p, point.lon, point.lat);
        CHECK(std::abs(xy[0] - point.x) < 1e-3);
        CHECK(std::abs(xy[1] - point.y) < 1e-3);
    }
    CHECK(gt::polar_projection(" epsg:3413 "));
    CHECK_FALSE(gt::polar_projection("EPSG:3857"));
    CHECK_FALSE(gt::polar_projection("EPSG:32633"));
}

TEST_CASE("tiles: polar tile sets") {
    CHECK(tile_set("arctic").kind() == gt::KIND_POLAR);
    CHECK(tile_set("antarctic").kind() == gt::KIND_POLAR);
    CHECK(tile_set("arctic_laea").kind() == gt::KIND_POLAR);
    gt::TileSet broken = tile_set("arctic");
    broken.resolution_z0 = 0.0;
    CHECK(broken.kind() == gt::KIND_UNSUPPORTED);
    const auto layer = polar_layer("antarctic");
    REQUIRE(layer->polar);
    CHECK(layer->polar->sign == -1.0);
    CHECK_FALSE(mercator_layer("")->polar);
}

TEST_CASE("tiles: a polar layer draws its tiles only at its cap") {
    for (const std::string name : {"arctic", "antarctic", "arctic_laea"}) {
        CAPTURE(name);
        auto layer = polar_layer(name);
        gt::SurfaceTiles surface;
        use_layers(surface, {mercator_layer(""), layer});
        const gt::TileSet& ts = layer->tile_set;
        for (int y = 0; y < ts.matrix_size_z0[1]; ++y) {
            for (int x = 0; x < ts.matrix_size_z0[0]; ++x) {
                mark_loaded(*layer, 0, x, y, 10 + 2 * y + x);
            }
        }
        const double sign = layer->polar->sign;
        // Level 5 tiles (5.625 degrees) from the pole to the equator, at 5.6 to 11.25 E:
        // only those reaching past 82.05 draw
        int drawing = 0;
        for (int row = 0; row < 16; ++row) {
            gt::SurfaceTile tile(5, 33, sign > 0.0 ? row : 31 - row, nullptr);
            tile.distance = 1000.0;
            const std::vector<gt::DrawSpec> specs = surface.polar_draws(*layer, tile, 1, 0.0);
            const double nearest = sign > 0.0 ? tile.north : -tile.south;
            CHECK(specs.empty() == (nearest <= surface.cap_from()));
            drawing += specs.empty() ? 0 : 1;
            CHECK(surface.reaches_cap(*layer, tile) == !specs.empty());
            for (const gt::DrawSpec& spec : specs) {
                CHECK(spec.mode == gd::SURFACE_MODE_POLAR);
                CHECK(spec.limit == doctest::Approx(surface.cap_from()));
                const std::array<double, 32> r = surface.spec_row(spec, tile);
                CHECK(r[18] == sign); // fill.z in surface.frag: the pole
                CHECK(r[22] == doctest::Approx(1.0 / (ts.tile_size * ts.resolution_z0)));
            }
            // Every point of the tile's part of the cap is in a draw's clip, and the
            // vertex shader's s and t are its longitude and latitude
            for (int i = 0; i <= 8; ++i) {
                for (int j = 0; j <= 8; ++j) {
                    const double u = i / 8.0;
                    const double v = j / 8.0;
                    const double lon = tile.west + u * (tile.east - tile.west);
                    const double lat = tile.north - v * (tile.north - tile.south);
                    if (sign * lat < surface.cap_from()) {
                        continue;
                    }
                    int inside = 0;
                    for (const gt::DrawSpec& spec : specs) {
                        CHECK(spec.s_scale * u + spec.s_offset == doctest::Approx(lon));
                        CHECK(spec.t_scale * v + spec.t_offset == doctest::Approx(lat));
                        const std::array<double, 2> xy = gt::polar_xy(*layer->polar, lon, lat);
                        const double s = (xy[0] - spec.place[0]) * spec.place[2];
                        const double t = (spec.place[1] - xy[1]) * spec.place[2];
                        if (spec.clip[0] <= s && s <= spec.clip[1] && spec.clip[2] <= t &&
                            t <= spec.clip[3]) {
                            inside += 1;
                        }
                    }
                    CHECK(inside >= 1);
                }
            }
        }
        CHECK(drawing == 2); // 82.05 to 90: two tiles of 5.625 degrees
    }
}

TEST_CASE("tiles: a polar layer's level, and its tiles asked for at the cap") {
    auto layer = polar_layer("arctic");
    gt::SurfaceTiles surface;
    use_layers(surface, {layer});
    // Level 5 surface texels are about 2.4 km: Blue Marble's 2 km pixels (zoom 2)
    CHECK(surface.layer_level(*layer, gt::SurfaceTile(5, 10, 0, nullptr)) == 2);
    CHECK(surface.layer_level(*layer, gt::SurfaceTile(12, 10, 0, nullptr)) == 4); // its max
    gt::SurfaceTile tile(5, 34, 0, nullptr); // 84.4 to 90 N, 11.25 to 16.9 E
    tile.distance = 1000.0;
    CHECK(surface.polar_draws(*layer, tile, 1, 0.0).empty()); // nothing loaded yet
    std::set<std::tuple<int, int, int>> wanted;
    for (const auto& imagery : surface.wanted) {
        wanted.insert({imagery->z, imagery->x, imagery->y});
    }
    // EPSG:3413 turns 45 E to the right (+x) of the pole: the tile is right of it and
    // below (-y), in the bottom right tile of the 2 x 2 at zoom 0, and its ancestors are
    // asked for too
    CHECK(wanted == std::set<std::tuple<int, int, int>>{{2, 4, 4}, {1, 2, 2}, {0, 1, 1}});
}

TEST_CASE("tiles: polar layers refine only at their cap, and draw over the Web Mercator") {
    auto top = mercator_layer("");
    auto arctic = polar_layer("arctic_laea");
    gt::SurfaceTiles surface;
    use_layers(surface, {top, arctic});
    mapglobe::globe_camera::GlobeCamera camera;
    gt::SelectionContext ctx(camera, 1.0, 1e7);
    ctx.sse_factor = 1000.0;
    gt::SurfaceTile cap(6, 10, 0, nullptr); // 87.19 to 90 N: Mercator has nothing there
    cap.distance = 2.0e5;
    CHECK(surface.should_refine(cap, ctx)); // but the polar layer has
    gt::SurfaceTile south(6, 10, 63, nullptr); // 87.19 to 90 S: no polar layer there
    south.distance = 2.0e5;
    CHECK_FALSE(surface.should_refine(south, ctx));

    mark_loaded(*top, 0, 0, 0, 4);
    mark_loaded(*arctic, 0, 0, 0, 5);
    gt::SurfaceTile edge(7, 10, 3, nullptr); // 84.38 to 85.78 N
    edge.distance = 1000.0;
    const std::vector<gt::DrawSpec> specs = surface.tile_specs(edge, 1, 0.0);
    REQUIRE(specs.size() >= 3);
    CHECK(specs[0].mode == gd::SURFACE_MODE_FILL);
    CHECK(specs[1].mode == gd::SURFACE_MODE_MERCATOR);
    CHECK(specs.back().mode == gd::SURFACE_MODE_POLAR);

    surface.feather = 0.0; // a hard edge at the Mercator limit
    CHECK(surface.cap_from() == doctest::Approx(gt::MERCATOR_LIMIT));
}

TEST_CASE("tiles: quadkeys") {
    CHECK(gt::quadkey(0, 0, 0).empty());
    CHECK(gt::quadkey(1, 0, 0) == "0");
    CHECK(gt::quadkey(1, 1, 0) == "1");
    CHECK(gt::quadkey(1, 0, 1) == "2");
    CHECK(gt::quadkey(1, 1, 1) == "3");
    CHECK(gt::quadkey(3, 3, 5) == "213"); // the example in Bing Maps' description
    CHECK(gt::quadkey(3, 0, 0) == "000"); // the zeros in front stay
    // A tile's key begins with the key of the tile above it
    CHECK(gt::quadkey(19, 277811, 152474).substr(0, 18) == gt::quadkey(18, 138905, 76237));

    gt::TileSet ts = gt::parse_tile_set("t", R"({"projection": "EPSG:3857",
        "matrix_size_z0": [1, 1], "subdomains": ["t0", "t1"],
        "url_template": "https://{s}.example.org/a{quadkey}.jpeg?q={q}&z={z}"})");
    CHECK(ts.tile_url(3, 3, 5) == "https://t0.example.org/a213.jpeg?q=213&z=3");
    // A grid of two tiles at level 0 has no quadkeys: the URL is not that of a wrong tile
    ts = gt::parse_tile_set("t", R"({"matrix_size_z0": [2, 1], "url_template": "{z}/{q}"})");
    CHECK(ts.tile_url(1, 2, 0) == "1/{q}");
}

TEST_CASE("tiles: URL templates with {-y}, {s} and {apikey}") {
    gt::TileSet ts = gt::parse_tile_set("t", R"({"projection": "EPSG:3857",
        "matrix_size_z0": [1, 1], "url_template": "https://{s}.example.org/{z}/{x}/{y}/{-y}"})");
    CHECK(ts.subdomains.empty());
    // Row 1 of the 4 at level 2 is row 2 counted from the bottom; (x + y) % 3 picks a, b, c
    CHECK(ts.tile_url(2, 0, 1) == "https://b.example.org/2/0/1/2");
    CHECK(ts.tile_url(2, 1, 1) == "https://c.example.org/2/1/1/2");
    CHECK(ts.tile_url(2, 3, 3) == "https://a.example.org/2/3/3/0");
    CHECK(ts.tile_url(0, 0, 0) == "https://a.example.org/0/0/0/0");

    // Subdomains as a list, or as a text of letters
    ts = gt::parse_tile_set("t", R"({"url_template": "https://{s}.t.org/{z}/{x}/{y}",
        "subdomains": ["one", "two"]})");
    CHECK(ts.subdomains == std::vector<std::string>{"one", "two"});
    CHECK(ts.tile_url(5, 4, 3) == "https://two.t.org/5/4/3");
    ts = gt::parse_tile_set("t", R"({"url_template": "{s}", "subdomains": "1234"})");
    CHECK(ts.subdomains == std::vector<std::string>{"1", "2", "3", "4"});
    CHECK(ts.tile_url(0, 2, 1) == "4");

    // {-y} counts the rows of the grid: 2 at level 0 here
    ts = gt::parse_tile_set("t", R"({"matrix_size_z0": [2, 2], "url_template": "{z}/{-y}"})");
    CHECK(ts.tile_url(1, 0, 0) == "1/3");

    // The key goes into the URL, percent-encoded, and nowhere else
    ts = gt::parse_tile_set("t", R"({"projection": "EPSG:3857",
        "url_template": "https://k.example.org/{z}/{x}/{y}.png?key={apikey}"})");
    CHECK(ts.tile_url(1, 0, 1) == "https://k.example.org/1/0/1.png?key=");
    ts.api_key = "Ab1-_.~ +/=&";
    CHECK(ts.tile_url(1, 0, 1) ==
          "https://k.example.org/1/0/1.png?key=Ab1-_.~%20%2B%2F%3D%26");
    CHECK(gt::tile_set_entry(ts).find("Ab1") == std::string::npos);
    ts.entry.clear(); // an entry made from the fields
    CHECK(gt::tile_set_entry(ts).find("{apikey}") != std::string::npos);
    CHECK(gt::tile_set_entry(ts).find("Ab1") == std::string::npos);
}
