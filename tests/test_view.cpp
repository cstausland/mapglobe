// The globe view without a toolkit (globe_view): made over a Host and drawn on a device
// that records; an application's tile sets; the globe's own data (coastlines, stars, the
// geoid's grid) fetched from the application's address when it is first shown, without the
// globe waiting for it, one that fails stopping nothing; given as bytes instead; and the
// answers that come after the view has gone.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/globe_view.hpp>

#include <doctest/doctest.h>

#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gt = mapglobe::globe_tiles;
namespace gv = mapglobe::globe_view;

namespace {

/// A Host that keeps the downloads asked for, for the test to answer.
class WebHost : public gd::Host {
public:
    struct Fetch {
        std::string url;
        std::string user_agent;
        gd::BytesCallback done;
    };
    std::vector<Fetch> fetches;
    std::vector<std::function<void()>> tasks;
    int redraws = 0;

    void request_redraw() override { redraws += 1; }
    void post(std::function<void()> task) override { tasks.push_back(std::move(task)); }
    void fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                          const gd::StoreTile& tile, gd::BytesCallback done) override {
        CHECK(tile.store.empty()); // kept nowhere
        fetches.push_back({url, user_agent, std::move(done)});
    }
    void answer(std::size_t i, std::vector<std::uint8_t> bytes) {
        gd::BytesAnswer a;
        a.result = gd::BytesAnswer::Result::bytes;
        a.data = std::move(bytes);
        fetches.at(i).done(std::move(a));
    }
    void fail(std::size_t i, const std::string& error) {
        gd::BytesAnswer a;
        a.result = gd::BytesAnswer::Result::failed;
        a.error = error;
        fetches.at(i).done(std::move(a));
    }
    void run() {
        while (!tasks.empty()) {
            const auto now = std::exchange(tasks, {});
            for (const auto& task : now) {
                task();
            }
        }
    }
};

std::vector<std::uint8_t> data_file(const std::string& name) {
    std::ifstream in(std::string(MAPGLOBE_REPOSITORY_DIR) + "/data/" + name, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    REQUIRE_FALSE(bytes.empty());
    return bytes;
}

gt::TileSet web_map(const std::string& name) {
    gt::TileSet map = gt::parse_tile_set(name, R"({"projection": "EPSG:4326",
        "top_left": [-180.0, 90.0], "resolution_z0": 0.703125, "matrix_size_z0": [2, 1],
        "tile_size": 256, "max_zoom": 5, "url": "https://tiles.example/{z}/{x}/{y}.png"})");
    map.title = "Map " + name;
    map.attribution = "(c) " + name;
    return map;
}

bool has_coastlines(const gv::GlobeView& view) {
    return view.scene().lines.find({"coastlines", "", false}) != nullptr;
}

const std::string DATA = "https://app.example/globe/";

/// A view that says when it is given a frame's time, and draws the attribution.
class TestView : public gv::GlobeView {
public:
    using gv::GlobeView::frame_drawn;
    using gv::GlobeView::GlobeView;

protected:
    std::optional<gv::LabelImage> attribution_image(const std::string& text,
                                                    double ratio) override {
        const int width = static_cast<int>(static_cast<double>(text.size()) * ratio);
        return gv::LabelImage{width, 4,
                              std::vector<std::uint8_t>(static_cast<std::size_t>(width) * 16)};
    }
};

} // namespace

TEST_CASE("view: an application's tile sets, over a Host alone") {
    const auto host = std::make_shared<WebHost>();
    TestView view(host);
    CHECK(view.layer_names().empty());
    CHECK(view.load_basemap_entries({web_map("a"), web_map("b")}) ==
          std::vector<std::string>{"a", "b"});
    CHECK(view.tile_set_title("b") == "Map b");
    view.set_layers({"a", "missing", "b"});
    CHECK(view.layer_names() == std::vector<std::string>{"a", "b"});
    CHECK(view.attribution() == "(c) b | (c) a");

    // The attribution, drawn by the platform
    view.set_attribution_overlay(true);
    REQUIRE(view.scene().overlays.contains("attribution"));
    view.set_layer_visible("b", false);
    CHECK(view.attribution() == "(c) a");
    view.set_attribution_overlay(false);
    CHECK_FALSE(view.scene().overlays.contains("attribution"));

    // The next list replaces the last
    view.load_basemap_entries({web_map("b"), web_map("c")});
    CHECK(view.available_tile_sets() == std::vector<std::string>{"b", "c"});

    view.scene().resize(400, 300, 1.0);
    gd::RecordingDevice device;
    CHECK_FALSE(view.scene().render(device).passes.empty());
    view.frame_drawn(2.0);
    CHECK(view.graphics_info().frames == 1);
    CHECK(view.graphics_info().frame_ms == 2.0);
    CHECK(view.graphics_info().backend == "none");
}

TEST_CASE("view: the globe's data comes when it is first shown, and nothing waits for it") {
    const auto host = std::make_shared<WebHost>();
    gv::GlobeView view(host);
    view.set_data_url(DATA);
    view.set_user_agent("Player/1");
    view.set_coastlines(false);
    view.set_stars(false);
    CHECK(host->fetches.empty()); // not while they are off

    view.set_coastlines(true, "#ff112233", 2.0);
    view.set_coastlines(true, "#ff112233", 2.0);
    view.set_stars(true);
    REQUIRE(host->fetches.size() == 2); // once each
    CHECK(host->fetches[0].url == DATA + gv::COASTLINE_FILE);
    CHECK(host->fetches[0].user_agent == "Player/1");
    CHECK(host->fetches[1].url == DATA + gv::STARS_FILE);
    CHECK(view.is_busy());
    view.scene().resize(400, 300, 1.0);
    gd::RecordingDevice device;
    CHECK_FALSE(view.scene().render(device).passes.empty());

    SUBCASE("both come") {
        host->redraws = 0;
        host->answer(0, data_file(gv::COASTLINE_FILE));
        CHECK(host->redraws > 0);
        REQUIRE(has_coastlines(view));
        host->answer(1, data_file(gv::STARS_FILE));
        CHECK(view.scene().star_count > 8000);
        CHECK(view.data_error().empty());
        CHECK_FALSE(view.is_busy());
        // Off and on again asks for nothing
        view.set_coastlines(false);
        view.set_coastlines(true);
        view.set_stars(false);
        view.set_stars(true);
        CHECK(host->fetches.size() == 2);
    }
    SUBCASE("turned off before they come: they stay off") {
        view.set_coastlines(false);
        view.set_stars(false);
        host->answer(0, data_file(gv::COASTLINE_FILE));
        host->answer(1, data_file(gv::STARS_FILE));
        REQUIRE(has_coastlines(view));
        CHECK_FALSE(view.scene().lines.find({"coastlines", "", false})->visible);
        CHECK_FALSE(view.stars());
    }
    SUBCASE("one fails: said, and the other shows; shown again, it is tried again") {
        host->fail(0, "HTTP 503");
        host->answer(1, data_file(gv::STARS_FILE));
        CHECK(view.data_error() == std::string(gv::COASTLINE_FILE) + ": HTTP 503");
        CHECK(view.status_text().find("HTTP 503") != std::string::npos);
        CHECK(view.scene().star_count > 8000);
        CHECK_FALSE(view.is_busy());
        view.set_coastlines(true);
        REQUIRE(host->fetches.size() == 3);
        CHECK(view.data_error().empty());
        host->answer(2, data_file(gv::COASTLINE_FILE));
        CHECK(has_coastlines(view));
    }
    SUBCASE("bytes that are not the file: said, and nothing thrown") {
        host->answer(0, {1, 2, 3});
        CHECK_FALSE(has_coastlines(view));
        CHECK_FALSE(view.data_error().empty());
    }
    SUBCASE("the application's own stars first: the file's do not replace them") {
        view.set_star_catalogue({});
        host->answer(1, data_file(gv::STARS_FILE));
        CHECK(view.scene().star_count == 0);
    }
}

TEST_CASE("view: the globe's data given as bytes, or with no address") {
    const auto host = std::make_shared<WebHost>();
    gv::GlobeView view(host);
    view.set_data(gv::COASTLINE_FILE, data_file(gv::COASTLINE_FILE));
    view.set_coastlines(true);
    CHECK(has_coastlines(view));
    view.set_stars(true);
    CHECK(view.data_error().find(gv::STARS_FILE) != std::string::npos);
    view.set_terrain(true);
    CHECK_FALSE(view.geoid_error().empty());
    CHECK_FALSE(view.is_busy());
    CHECK(host->fetches.empty());
}

TEST_CASE("view: the geoid's grid from the same address, or its own") {
    const auto host = std::make_shared<WebHost>();
    gv::GlobeView view(host);
    view.set_data_url(DATA);
    SUBCASE("the same") {
        view.set_terrain(true);
        REQUIRE(host->fetches.size() == 1);
        CHECK(host->fetches[0].url == DATA + mapglobe::globe_geoid::GEOID_FILE);
        CHECK(view.geoid_loading());
        host->answer(0, data_file(mapglobe::globe_geoid::GEOID_FILE));
        host->run();
        CHECK(view.geoid_error().empty());
        CHECK(view.scene().heights.layer() != nullptr);
        CHECK_FALSE(view.geoid_loading());
        CHECK(view.is_busy()); // no frame has asked for the heights yet
    }
    SUBCASE("its own") {
        view.set_geoid_url("https://other.example/g.png");
        view.set_terrain(true);
        REQUIRE(host->fetches.size() == 1);
        CHECK(host->fetches[0].url == "https://other.example/g.png");
        host->fail(0, "");
        CHECK(view.geoid_error().find("other.example") != std::string::npos);
    }
}

TEST_CASE("view: answers after the view has gone are dropped") {
    const auto host = std::make_shared<WebHost>();
    {
        gv::GlobeView view(host);
        view.set_data_url(DATA);
        view.set_coastlines(true);
        view.set_terrain(true);
    }
    REQUIRE(host->fetches.size() == 2);
    host->redraws = 0;
    host->answer(0, data_file(gv::COASTLINE_FILE));
    host->fail(1, "late");
    host->run();
    CHECK(host->redraws == 0);
}
