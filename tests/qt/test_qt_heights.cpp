// The Qt Host's part of the height layer: the bytes it
// reads and downloads (from a small HTTP server in the test, so nothing goes out), its
// tasks and its work, the layer on it, and GlobeView's heights.json and terrain.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/qt/globe_qt_host.hpp>
#include <mapglobe/qt/globe_qt_store.hpp>
#include <mapglobe/qt/globe_view.hpp>

#include "test_server.hpp"

#include <doctest/doctest.h>

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace gd = mapglobe::globe_device;
namespace gh = mapglobe::globe_heights;
namespace gs = mapglobe::globe_scene;
namespace gt = mapglobe::globe_tiles;
namespace st = mapglobe::tile_store;
namespace mq = mapglobe::qt;
using mapglobe_test::TileServer;
using mapglobe_test::wait_until;
using Bytes = std::vector<std::uint8_t>;
using Result = gd::BytesAnswer::Result;

/// A Terrarium tile of 4 x 4 pixels, all `height` metres (whole metres: blue is 0).
QByteArray terrarium(int height) {
    QImage image(4, 4, QImage::Format_RGB888);
    const int v = height + 32768;
    image.fill(QColor(v / 256, v % 256, 0));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

Bytes bytes_of(const QByteArray& data) {
    return Bytes(data.begin(), data.end());
}

/// A height source in Web Mercator with 4-pixel Terrarium tiles at zoom 0 only.
std::string entry(const std::string& url) {
    return R"({"title": "Test heights", "projection": "EPSG:3857",
      "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 10018754.171394622,
      "matrix_size_z0": [1, 1], "tile_size": 4, "min_zoom": 0, "max_zoom": 0, "format": "png",
      "encoding": "terrarium", "url_template": ")" +
           url + R"("})";
}

gd::StoreTile store_tile(const QString& path, const gt::TileSet& ts, int z, int x, int y) {
    gd::StoreTile tile;
    tile.store = path.toStdString();
    tile.name = ts.name;
    tile.entry = gt::tile_set_entry(ts);
    tile.z = z;
    tile.x = x;
    tile.y = y;
    tile.cache_days = ts.cache_days;
    tile.cache_mb = ts.cache_mb;
    return tile;
}

bool on_gui_thread() {
    return QThread::currentThread() == QCoreApplication::instance()->thread();
}

/// A call's answer, and where and when it came.
struct Got {
    std::optional<gd::BytesAnswer> answer;
    bool on_gui = false;
    bool after_call = false;
};

gd::BytesCallback catcher(Got& got, const std::atomic<bool>& returned) {
    return [&got, &returned](gd::BytesAnswer answer) {
        got.on_gui = on_gui_thread();
        got.after_call = returned;
        got.answer = std::move(answer);
    };
}

double sample(const gh::Heights& heights, gh::Handle handle, double lon, double lat) {
    const std::array<double, 1> x = {lon};
    const std::array<double, 1> y = {lat};
    std::array<double, 1> out = {0.0};
    heights.sample(handle, x, y, out);
    return out[0];
}

} // namespace

TEST_CASE("QtHost: the height layer's bytes from store files, files, resources and downloads") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    TileServer server;
    const QByteArray png = terrarium(100);
    server.responses["/t/0/0/0.png"] = {200, "Content-Type: image/png\r\n", png};
    server.responses["/t/1/0/0.png"] = {500, {}, {}};
    const gh::HeightSource source =
        gh::parse_height_source("test", entry(server.url("/t/{z}/{x}/{y}.png")));
    const gt::TileSet& ts = source.tile_set;
    const std::int64_t now = mq::unix_now();
    // A package with tile 0/0/0, and a cache that records that the server has no 1/1/1
    const QString package = dir.filePath(QStringLiteral("package.gpkg"));
    const QString recorded = dir.filePath(QStringLiteral("recorded.gpkg"));
    {
        st::TileStore store = st::TileStore::create(package.toStdString(), ts, st::Kind::package, now);
        st::Batch batch;
        batch.tiles.push_back(st::TileWrite{{0, 0, 0}, bytes_of(png), std::nullopt, {}, {}});
        store.write(batch, now);
        store.finish();
        st::TileStore cache = st::TileStore::create(recorded.toStdString(), ts, st::Kind::cache, now);
        st::Batch missing;
        missing.missing.push_back({1, 1, 1});
        cache.write(missing, now);
        cache.finish();
    }
    {
        QFile file(dir.filePath(QStringLiteral("tile.png")));
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(png);
    }
    mq::QtHost host([] {});
    CHECK(host.can_download());
    std::atomic<bool> returned = false;
    Got tile, absent, missing, no_file, file, resource, nothing;
    host.read_tile_bytes(store_tile(package, ts, 0, 0, 0), catcher(tile, returned));
    host.read_tile_bytes(store_tile(package, ts, 1, 0, 0), catcher(absent, returned));
    host.read_tile_bytes(store_tile(recorded, ts, 1, 1, 1), catcher(missing, returned));
    host.read_tile_bytes(store_tile(dir.filePath(QStringLiteral("none.gpkg")), ts, 0, 0, 0),
                         catcher(no_file, returned));
    host.read_file_bytes(dir.filePath(QStringLiteral("tile.png")).toStdString(),
                         catcher(file, returned));
    host.read_file_bytes(":/mapglobe/data/heights.json", catcher(resource, returned));
    host.read_file_bytes(dir.filePath(QStringLiteral("none.png")).toStdString(),
                         catcher(nothing, returned));
    returned = true;
    std::vector<Got*> all = {&tile, &absent, &missing, &no_file, &file, &resource, &nothing};
    const auto answered = [](const std::vector<Got*>& gots) {
        for (const Got* g : gots) {
            if (!g->answer) {
                return false;
            }
        }
        return true;
    };
    REQUIRE(wait_until([&] { return answered(all); }));
    for (const Got* g : all) {
        CHECK(g->on_gui);     // on the GUI thread
        CHECK(g->after_call); // never inside the call
    }
    CHECK(tile.answer->result == Result::bytes);
    CHECK(tile.answer->data == bytes_of(png));
    CHECK_FALSE(tile.answer->downloaded);
    CHECK(absent.answer->result == Result::absent);
    CHECK(missing.answer->result == Result::no_data);
    CHECK(no_file.answer->result == Result::absent);
    CHECK(file.answer->result == Result::bytes);
    CHECK(file.answer->data == bytes_of(png));
    REQUIRE(resource.answer->result == Result::bytes);
    CHECK(resource.answer->data.front() == '{');
    CHECK(nothing.answer->result == Result::absent);

    // Downloads, kept in the cache (made by the first), a 404 recorded there
    const QString cache = dir.filePath(QStringLiteral("test.gpkg"));
    Got downloaded, not_found, failed;
    host.fetch_tile_bytes(server.url("/t/0/0/0.png"), "MapGlobe test",
                          store_tile(cache, ts, 0, 0, 0), catcher(downloaded, returned));
    host.fetch_tile_bytes(server.url("/t/1/1/1.png"), "MapGlobe test",
                          store_tile(cache, ts, 1, 1, 1), catcher(not_found, returned));
    host.fetch_tile_bytes(server.url("/t/1/0/0.png"), "MapGlobe test",
                          store_tile(cache, ts, 1, 0, 0), catcher(failed, returned));
    REQUIRE(wait_until([&] { return answered({&downloaded, &not_found, &failed}); }));
    CHECK(downloaded.answer->result == Result::bytes);
    CHECK(downloaded.answer->data == bytes_of(png));
    CHECK(downloaded.answer->downloaded);
    CHECK(not_found.answer->result == Result::no_data);
    CHECK(failed.answer->result == Result::failed);
    CHECK_FALSE(failed.answer->error.empty());
    host.stores().flush();
    {
        st::TileStore store = st::TileStore::open(cache.toStdString(), true);
        CHECK(store.tile_count() == 1);
        CHECK(store.missing_count() == 1);
    }

    // From other threads: answers, posted tasks and the work's done on the GUI thread, the
    // work's job off it
    Got threaded_read, threaded_fetch;
    std::atomic<bool> job_off_gui = false;
    bool done_on_gui = false;
    bool posted_on_gui = false;
    std::thread caller([&] {
        host.read_file_bytes(dir.filePath(QStringLiteral("tile.png")).toStdString(),
                             catcher(threaded_read, returned));
        host.fetch_tile_bytes(server.url("/t/0/0/0.png"), "MapGlobe test",
                              store_tile(QString(), ts, 0, 0, 0), catcher(threaded_fetch, returned));
        host.post([&] { posted_on_gui = on_gui_thread(); });
    });
    caller.join();
    host.work([&] { job_off_gui = !on_gui_thread(); }, [&] { done_on_gui = on_gui_thread(); });
    REQUIRE(wait_until([&] {
        return answered({&threaded_read, &threaded_fetch}) && done_on_gui && posted_on_gui;
    }));
    CHECK(threaded_read.on_gui);
    CHECK(threaded_fetch.on_gui);
    CHECK(threaded_fetch.answer->result == Result::bytes);
    CHECK(job_off_gui);

    // After shutdown: no downloads, and a call is still answered
    const int requests = server.requests;
    host.shutdown();
    CHECK_FALSE(host.can_download());
    Got late;
    host.fetch_tile_bytes(server.url("/t/0/0/0.png"), "MapGlobe test",
                          store_tile(cache, ts, 0, 0, 0), catcher(late, returned));
    REQUIRE(wait_until([&] { return late.answer.has_value(); }));
    CHECK(late.answer->result == Result::failed);
    CHECK(server.requests == requests);
}

TEST_CASE("Heights on the Qt Host: downloaded once into its cache, then read offline from it") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    TileServer server;
    server.responses["/t/0/0/0.png"] = {200, "Content-Type: image/png\r\n", terrarium(100)};
    const gh::HeightSource source =
        gh::parse_height_source("test", entry(server.url("/t/{z}/{x}/{y}.png")));
    mq::QtHost host([] {});
    const std::string root = dir.path().toStdString();
    gh::Request r;
    r.area = std::array{-10.0, -10.0, 10.0, 10.0};
    r.level = 0;
    r.reference = gh::Reference::msl;
    r.sea = gh::Sea::floor;
    {
        gh::Heights layer(host, {source}, root, nullptr);
        std::optional<gh::Report> report;
        bool on_gui = false;
        // Two prepares at once share the download
        const gh::Handle h = layer.prepare(r, [&](gh::Handle, const gh::Report& got) {
            report = got;
            on_gui = on_gui_thread();
        });
        const gh::Handle twin = layer.prepare(r);
        REQUIRE(wait_until([&] { return report.has_value() && layer.report(twin).finished; }));
        CHECK(on_gui);
        REQUIRE(report->ok);
        CHECK(report->sources[0].downloaded);
        CHECK(sample(layer, h, 0.0, 0.0) == 100.0);
        CHECK(sample(layer, twin, 5.0, -5.0) == 100.0);
        CHECK(server.requests == 1);
    }
    host.stores().flush();
    {
        // Offline, from the cache (test.gpkg in the root); prepare_and_wait on a worker
        // thread, while this one runs the Host's tasks
        gh::Heights layer(host, {source}, root, nullptr);
        r.network = gh::Network::offline;
        std::atomic<bool> finished = false;
        gh::Handle h = 0;
        std::thread worker([&] {
            h = layer.prepare_and_wait(r);
            finished = true;
        });
        const bool waited = wait_until([&] { return finished.load(); });
        worker.join();
        REQUIRE(waited);
        const gh::Report report = layer.report(h);
        REQUIRE(report.ok);
        CHECK_FALSE(report.sources[0].downloaded);
        CHECK(report.sources[0].stores == std::vector<std::string>{root + "/test.gpkg"});
        CHECK(sample(layer, h, 0.0, 0.0) == 100.0);
        CHECK(server.requests == 1);
    }
    host.shutdown();
}

TEST_CASE("GlobeView: heights.json, bundled or a tiles folder's, and terrain on and off") {
    {
        mq::GlobeView view;
        CHECK(view.height_sources() == std::vector<std::string>{"aws_terrarium"});
        CHECK(view.heights_root().empty()); // no store files: downloads are not kept
        CHECK_FALSE(view.terrain());
        CHECK(view.scene().heights.layer() == nullptr);
        view.shutdown();
    }
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    TileServer server;
    server.responses["/t/0/0/0.png"] = {200, "Content-Type: image/png\r\n", terrarium(100)};
    const std::string heights_dir = QDir(dir.path()).filePath(QStringLiteral("heights")).toStdString();
    {
        // A folder without heights.json: the bundled sources, their store files in heights/
        mq::GlobeView view(dir.path());
        CHECK(view.height_sources() == std::vector<std::string>{"aws_terrarium"});
        CHECK(view.heights_root() == heights_dir);
        view.shutdown();
    }
    {
        QFile json(dir.filePath(QStringLiteral("heights.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(R"({"test": )" +
                                             entry(server.url("/t/{z}/{x}/{y}.png")) + "}"));
    }
    mq::GlobeView view(dir.path());
    CHECK(view.height_sources() == std::vector<std::string>{"test"});
    const gh::HeightSource source = view.heights().sources().at(0);
    CHECK_THROWS_AS(view.set_height_sources({source, source}, ""), std::invalid_argument);
    CHECK(view.height_sources() == std::vector<std::string>{"test"});

    // Terrain on: the scene's frames prepare the heights of the tiles they draw
    view.set_terrain(true);
    CHECK(view.terrain());
    gs::GlobeScene& scene = view.scene();
    REQUIRE(scene.heights.layer() != nullptr);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    scene.render(device);
    CHECK(scene.heights.loading() > 0);
    CHECK(view.is_busy());
    REQUIRE(wait_until([&] {
        scene.render(device);
        return scene.heights.loading() == 0 && scene.heights.ready_count() > 0;
    }));
    CHECK(server.requests == 1); // one tile, for all the surface's tiles
    const double lon = scene.camera.lon;
    const double lat = scene.camera.lat;
    const std::array<double, 1> lons = {lon};
    const std::array<double, 1> lats = {lat};
    std::array<double, 1> geoid = {0.0};
    view.heights().geoid_height(lons, lats, geoid);
    CHECK(std::abs(scene.heights.ground_height(lon, lat) - (100.0 + geoid[0])) < 1e-9);
    // The tiles drawn are meshed at those heights: 100 m above the geoid
    const auto drawn_tiles = [&] {
        long long last = 0;
        for (const gt::SurfaceTile* tile : scene.surface.meshed) {
            last = std::max(last, tile->last_frame);
        }
        std::vector<const gt::SurfaceTile*> out;
        for (const gt::SurfaceTile* tile : scene.surface.meshed) {
            if (tile->last_frame == last) {
                out.push_back(tile);
            }
        }
        return out;
    };
    REQUIRE(wait_until([&] {
        scene.render(device);
        return scene.surface.last_mesh_builds == 0;
    }));
    REQUIRE(!drawn_tiles().empty());
    for (const gt::SurfaceTile* tile : drawn_tiles()) {
        CHECK(tile->heights.z >= 0); // its own heights, or an ancestor's
        CHECK(tile->heights.z <= tile->z);
        CHECK(tile->lowest >= 100.0 + mapglobe::globe_terrain::GEOID_LOWEST);
        CHECK(tile->highest <= 100.0 + mapglobe::globe_terrain::GEOID_HIGHEST);
        CHECK(tile->lowest < tile->highest);
    }
    CHECK(view.status_text().find("terrain ") != std::string::npos);
    // Store files in heights/: the download is kept there
    view.host().stores().flush();
    CHECK(QFile::exists(QString::fromStdString(heights_dir + "/test.gpkg")));

    // Off: the ellipsoid again
    view.set_terrain(false);
    CHECK(scene.heights.layer() == nullptr);
    CHECK(scene.heights.ground_height(lon, lat) == 0.0);
    REQUIRE(wait_until([&] {
        scene.render(device);
        return scene.surface.last_mesh_builds == 0;
    }));
    for (const gt::SurfaceTile* tile : drawn_tiles()) {
        CHECK(tile->heights.z == -1);
        CHECK(tile->lowest == 0.0);
        CHECK(tile->highest == 0.0);
    }
    CHECK(view.status_text().find("terrain ") == std::string::npos);
    view.shutdown();
}

TEST_CASE("GlobeView: the geoid's grid fetched before the terrain shows, as in the browser") {
    QFile grid(QStringLiteral(":/mapglobe/data/") +
               QLatin1StringView(mapglobe::globe_geoid::GEOID_FILE));
    REQUIRE(grid.open(QIODevice::ReadOnly));
    TileServer server;
    server.responses["/geoid.png"] = {200, "Content-Type: image/png\r\n", grid.readAll()};
    server.responses["/t/0/0/0.png"] = {200, "Content-Type: image/png\r\n", terrarium(100)};
    const gh::HeightSource source =
        gh::parse_height_source("test", entry(server.url("/t/{z}/{x}/{y}.png")));
    mq::GlobeView view;
    view.set_height_sources({source}, "");
    gs::GlobeScene& scene = view.scene();

    // A grid that is not there: the terrain waits, and says why
    const std::string missing = server.url("/missing.png");
    view.set_geoid_url(missing);
    CHECK_FALSE(view.heights().has_geoid());
    view.set_terrain(true);
    CHECK(view.terrain());
    CHECK(view.geoid_loading());
    CHECK(view.is_busy());
    CHECK(scene.heights.layer() == nullptr);
    CHECK(view.status_text().find("terrain: fetching the geoid") != std::string::npos);
    REQUIRE(wait_until([&] { return !view.geoid_loading(); }));
    CHECK(view.geoid_error().find("could not be fetched from " + missing) != std::string::npos);
    CHECK(scene.heights.layer() == nullptr);
    CHECK(view.status_text().find("terrain off: " + view.geoid_error()) != std::string::npos);

    // On again, from where it is: fetched and decoded, then the layer has it and the terrain
    // shows
    view.set_terrain(false);
    view.set_geoid_url(server.url("/geoid.png"));
    view.set_terrain(true);
    CHECK(view.geoid_loading());
    CHECK(scene.heights.layer() == nullptr);
    REQUIRE(wait_until([&] { return !view.geoid_loading(); }));
    CHECK(view.geoid_error().empty());
    CHECK(view.heights().has_geoid());
    REQUIRE(scene.heights.layer() != nullptr);
    CHECK(scene.heights.layer().get() == &view.heights());
    // The bundled grid's heights
    const std::array<double, 2> lons = {10.75, -70.0};
    const std::array<double, 2> lats = {59.91, -20.0};
    std::array<double, 2> fetched = {0.0, 0.0};
    view.heights().geoid_height(lons, lats, fetched);
    for (std::size_t i = 0; i < lons.size(); ++i) {
        CHECK(fetched[i] == mq::bundled_geoid()->height(lons[i], lats[i]));
    }
    // And the terrain as with it: the ground 100 m above the geoid
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    REQUIRE(wait_until([&] {
        scene.render(device);
        return scene.heights.loading() == 0 && scene.heights.ready_count() > 0;
    }));
    const double lon = scene.camera.lon;
    const double lat = scene.camera.lat;
    CHECK(std::abs(scene.heights.ground_height(lon, lat) -
                   (100.0 + mq::bundled_geoid()->height(lon, lat))) < 1e-9);

    // Other sources: their layer has the grid at once, without fetching it again
    const int requests = server.requests;
    view.set_height_sources({source}, "");
    CHECK(view.heights().has_geoid());
    CHECK_FALSE(view.geoid_loading());
    CHECK(scene.heights.layer().get() == &view.heights());
    CHECK(server.requests == requests);
    view.shutdown();
}
