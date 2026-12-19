// The tile store on Qt (docs/tile-store.md, section 5): the writer threads, the reading
// connections, network drives, the Qt Host's store reads and downloads (from a small HTTP
// server in the test, so nothing goes out), and GlobeView giving the layers their stores.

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
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace gd = mapglobe::globe_device;
namespace gt = mapglobe::globe_tiles;
namespace st = mapglobe::tile_store;
namespace mq = mapglobe::qt;
using mapglobe_test::TileServer;
using mapglobe_test::wait_until;

using Bytes = std::vector<std::uint8_t>;
using st::DAY;

constexpr std::int64_t NOW = 1780000000; // 2026-05-28T20:26:40Z

/// An OSM-like tile set's entry; `extra`: more fields ("\"cache_days\": 1").
std::string osm(const std::string& extra = "", int tile_size = 256) {
    std::string entry =
        R"({"title": "OSM-like", "projection": "EPSG:3857",
  "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 156543.03392804097,
  "matrix_size_z0": [1, 1], "tile_size": )" +
        std::to_string(tile_size) + R"(, "min_zoom": 0, "max_zoom": 19, "format": "png",
  "url_template": "https://tiles.example.org/{z}/{x}/{y}.png")";
    if (!extra.empty()) {
        entry += ", " + extra;
    }
    return entry + "}";
}

std::uint8_t byte(int v) {
    return static_cast<std::uint8_t>(v & 0xFF);
}

/// A PNG's signature and header, then `extra` filler bytes: enough for the store, which
/// never decodes.
Bytes png(std::size_t extra = 0, int fill = 0) {
    Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R',
               0,    0,   1,   0,   0,    0,    1,    0,    8, 6, 0, 0,  0,   0,   0,   0, 0};
    b.insert(b.end(), extra, byte(fill));
    return b;
}

/// A real PNG of 4 x 4 pixels.
QByteArray png_image() {
    QImage image(4, 4, QImage::Format_RGBA8888);
    image.fill(QColor(10, 200, 30));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

gd::StoreTile store_tile(const QString& path, const std::string& entry, int z, int x, int y) {
    const gt::TileSet ts = gt::parse_tile_set("osm", entry);
    gd::StoreTile tile;
    tile.store = path.toStdString();
    tile.name = "osm";
    tile.entry = entry;
    tile.z = z;
    tile.x = x;
    tile.y = y;
    tile.cache_days = ts.cache_days;
    tile.cache_mb = ts.cache_mb;
    return tile;
}

st::TileWrite download(const gd::StoreTile& tile, Bytes data, std::int64_t now) {
    st::TileWrite write;
    write.key = {tile.z, tile.x, tile.y};
    write.data = std::move(data);
    write.downloaded = now;
    return write;
}

st::TileStore open_store(const QString& path) {
    return st::TileStore::open(path.toStdString(), true);
}

} // namespace

TEST_CASE("StoreFiles: the writer makes the cache at its first tile, and reads find it") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    std::atomic<std::int64_t> now{NOW};
    mq::StoreFiles files([&] { return now.load(); });

    CHECK(files.read(store_tile(path, entry, 2, 0, 0)).found == st::Found::absent);
    files.not_found(store_tile(path, entry, 3, 1, 1));
    files.flush();
    CHECK_FALSE(QFileInfo::exists(path)); // marks alone make no file

    for (int x = 0; x < 3; ++x) {
        const gd::StoreTile tile = store_tile(path, entry, 2, x, 0);
        files.downloaded(tile, download(tile, png(10, x), NOW));
    }
    files.flush();
    REQUIRE(QFileInfo::exists(path));
    {
        st::TileStore store = open_store(path);
        CHECK(store.kind() == st::Kind::cache);
        CHECK(store.table() == "osm");
        CHECK(store.tile_count() == 3);
        files.not_found(store_tile(path, entry, 3, 1, 1));
        files.flush();
        CHECK(store.missing_count() == 1);
    }
    const mq::StoreFiles::Answer answer = files.read(store_tile(path, entry, 2, 1, 0));
    CHECK(answer.found == st::Found::tile);
    CHECK(answer.data == png(10, 1));
    CHECK(files.read(store_tile(path, entry, 3, 1, 1)).found == st::Found::missing);
    CHECK(files.read(store_tile(path, entry, 4, 0, 0)).found == st::Found::absent);

    const mq::StoreFileInfo info = files.info(path.toStdString());
    CHECK(info.exists);
    CHECK(info.kind == "cache");
    CHECK(info.tiles == 3);
    CHECK(info.tile_bytes == 3 * static_cast<std::int64_t>(png(10).size()));
    CHECK(info.missing == 1);
    CHECK(info.file_bytes > 0);
    CHECK(info.note.empty());
}

TEST_CASE("StoreWriter: a batch is written BATCH_SECONDS after its first item") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    mq::StoreFiles files;
    const gd::StoreTile tile = store_tile(path, entry, 1, 0, 0);
    files.downloaded(tile, download(tile, png(), NOW));
    const bool written = wait_until(
        [&] {
            return QFileInfo::exists(path) &&
                   files.read(tile).found == st::Found::tile; // no flush
        },
        static_cast<int>(st::BATCH_SECONDS * 1000.0) + 3000);
    CHECK(written);
}

TEST_CASE("StoreFiles: expiry, last use, the purge when a writer opens a file, and trimming") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    std::atomic<std::int64_t> now{NOW};

    SUBCASE("cache_days") {
        const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
        const std::string entry = osm(R"("cache_days": 1)");
        const gd::StoreTile old_tile = store_tile(path, entry, 2, 0, 0);
        {
            mq::StoreFiles files([&] { return now.load(); });
            files.downloaded(old_tile, download(old_tile, png(), NOW));
            files.flush();
            now = NOW + DAY / 2;
            CHECK(files.read(old_tile).found == st::Found::tile);
            now = NOW + 2 * DAY;
            CHECK(files.read(old_tile).found == st::Found::expired);
        }
        // A new writer opens the file: the expired tile is deleted with its first batch
        mq::StoreFiles files([&] { return now.load(); });
        const gd::StoreTile new_tile = store_tile(path, entry, 2, 1, 0);
        files.downloaded(new_tile, download(new_tile, png(), now));
        files.flush();
        st::TileStore store = open_store(path);
        CHECK(store.tile_count() == 1);
        CHECK(store.read({2, 1, 0}, std::nullopt, now).found == st::Found::tile);
    }

    SUBCASE("last use") {
        const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
        const std::string entry = osm();
        mq::StoreFiles files([&] { return now.load(); });
        const gd::StoreTile tile = store_tile(path, entry, 2, 0, 0);
        files.downloaded(tile, download(tile, png(), NOW));
        files.flush();
        now = NOW + DAY / 2; // not old: unchanged
        CHECK(files.read(tile).found == st::Found::tile);
        files.flush();
        {
            st::TileStore store = open_store(path);
            CHECK(store.read({2, 0, 0}, std::nullopt, now).info.used == NOW);
        }
        now = NOW + 2 * DAY;
        CHECK(files.read(tile).found == st::Found::tile);
        files.flush();
        st::TileStore store = open_store(path);
        CHECK(store.read({2, 0, 0}, std::nullopt, now).info.used == NOW + 2 * DAY);
    }

    SUBCASE("cache_mb") {
        const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
        const std::string entry = osm(R"("cache_mb": 0.5)");
        mq::StoreFiles files([&] { return now.load(); });
        for (int x = 0; x < 10; ++x) {
            const gd::StoreTile tile = store_tile(path, entry, 4, x, 0);
            files.downloaded(tile, download(tile, png(100000, x), NOW));
        }
        files.flush();
        st::TileStore store = open_store(path);
        // 0.9 * 0.5 MB = 471 859 bytes: four tiles of 100 033 bytes
        CHECK(store.tile_count() == 4);
        CHECK(store.tile_bytes() <= static_cast<std::int64_t>(st::TRIM_TO * 0.5 * st::MEGABYTE));
    }
}

TEST_CASE("StoreFiles: nothing is written to a package, nor to a file with another grid") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const std::string entry = osm();

    SUBCASE("a package") {
        const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
        {
            st::TileStore package = st::TileStore::create(
                path.toStdString(), gt::parse_tile_set("osm", entry), st::Kind::package, NOW);
            st::Batch batch;
            batch.tiles.push_back(st::TileWrite{{1, 0, 0}, png(5), std::nullopt, {}, {}});
            package.write(batch, NOW);
            package.finish();
        }
        mq::StoreFiles files;
        const gd::StoreTile tile = store_tile(path, entry, 1, 1, 0);
        files.downloaded(tile, download(tile, png(), NOW));
        files.flush();
        CHECK(open_store(path).tile_count() == 1);
        const mq::StoreFileInfo info = files.info(path.toStdString());
        CHECK(info.kind == "package");
        CHECK(info.note.find("package") != std::string::npos);
        // ... but it is read
        CHECK(files.read(store_tile(path, entry, 1, 0, 0)).found == st::Found::tile);
    }

    SUBCASE("another grid") {
        const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
        {
            mq::StoreFiles files;
            const gd::StoreTile tile = store_tile(path, entry, 1, 0, 0);
            files.downloaded(tile, download(tile, png(), NOW));
        } // closed: written
        const std::string other = osm("", 512);
        mq::StoreFiles files;
        CHECK(files.read(store_tile(path, other, 1, 0, 0)).found == st::Found::absent);
        CHECK(files.info(path.toStdString()).note.find("grid") != std::string::npos);
        const gd::StoreTile tile = store_tile(path, other, 1, 1, 0);
        files.downloaded(tile, download(tile, png(), NOW));
        files.flush();
        CHECK(open_store(path).tile_count() == 1);
    }
}

TEST_CASE("StoreFiles: close() writes what is queued, and the WAL goes with the last connection") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    mq::StoreFiles files;
    const gd::StoreTile first = store_tile(path, entry, 1, 0, 0);
    files.downloaded(first, download(first, png(), NOW));
    files.flush();
    CHECK(files.read(first).found == st::Found::tile); // a reading connection stays open
    const gd::StoreTile second = store_tile(path, entry, 1, 1, 0);
    files.downloaded(second, download(second, png(), NOW)); // queued
    files.close();
    const QFileInfo wal(path + QStringLiteral("-wal"));
    CHECK((!wal.exists() || wal.size() == 0));
    CHECK(open_store(path).tile_count() == 2);
    // Still usable: new connections and writers
    const gd::StoreTile tile = store_tile(path, entry, 1, 1, 1);
    files.downloaded(tile, download(tile, png(), NOW));
    files.flush();
    CHECK(open_store(path).tile_count() == 3);
    files.close();
    // Only reads: the WAL files the reading connections made go at the close too
    mq::StoreFiles reading;
    CHECK(reading.read(tile).found == st::Found::tile);
    CHECK(QFileInfo::exists(path + QStringLiteral("-shm")));
    reading.close();
    CHECK_FALSE(QFileInfo::exists(path + QStringLiteral("-wal")));
    CHECK_FALSE(QFileInfo::exists(path + QStringLiteral("-shm")));
}

TEST_CASE("StoreFiles: reads on several threads while the writer writes") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    mq::StoreFiles files;
    for (int x = 0; x < 64; ++x) {
        const gd::StoreTile tile = store_tile(path, entry, 7, x, 0);
        files.downloaded(tile, download(tile, png(200, x), NOW));
    }
    files.flush();
    std::atomic<int> wrong{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&, t] {
            for (int k = 0; k < 300; ++k) {
                const int x = (k * 7 + t) % 128;
                const mq::StoreFiles::Answer answer = files.read(store_tile(path, entry, 7, x, 0));
                const bool right = answer.found == st::Found::tile
                                       ? answer.data == png(200, x)
                                       : x >= 64 && answer.found == st::Found::absent;
                if (!right) {
                    ++wrong;
                }
            }
        });
    }
    for (int x = 64; x < 128; ++x) {
        const gd::StoreTile tile = store_tile(path, entry, 7, x, 0);
        files.downloaded(tile, download(tile, png(200, x), NOW));
    }
    for (std::thread& reader : readers) {
        reader.join();
    }
    files.flush();
    CHECK(wrong == 0);
    CHECK(open_store(path).tile_count() == 128);
}

TEST_CASE("StoreFiles: reads while the writer makes the file find it absent, then the tiles") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    mq::StoreFiles files;
    std::atomic<bool> done{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&] {
            while (!done) {
                const st::Found found = files.read(store_tile(path, entry, 5, 0, 0)).found;
                if (found != st::Found::absent && found != st::Found::tile) {
                    ++wrong;
                }
            }
        });
    }
    const gd::StoreTile tile = store_tile(path, entry, 5, 0, 0);
    files.downloaded(tile, download(tile, png(), NOW));
    files.flush();
    done = true;
    for (std::thread& reader : readers) {
        reader.join();
    }
    CHECK(wrong == 0);
    CHECK(files.read(tile).found == st::Found::tile);
    CHECK(files.info(path.toStdString()).note.empty()); // no failure while it was made
}

TEST_CASE("StoreFiles: two programs make one cache at once, and both write into it") {
    // As the 2D map and the Globe view do when both download a tile set's first tiles.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const std::string entry = osm();
    for (int round = 0; round < 20; ++round) {
        const QString path = dir.filePath(QStringLiteral("osm%1.gpkg").arg(round));
        mq::StoreFiles first;
        mq::StoreFiles second;
        const gd::StoreTile a = store_tile(path, entry, 3, 1, 2);
        const gd::StoreTile b = store_tile(path, entry, 3, 2, 2);
        std::thread other([&] {
            second.downloaded(b, download(b, png(), NOW));
            second.flush();
        });
        first.downloaded(a, download(a, png(), NOW));
        first.flush();
        other.join();
        CHECK(first.info(path.toStdString()).note.empty());
        CHECK(second.info(path.toStdString()).note.empty());
        first.close();
        second.close();
        st::TileStore store = open_store(path);
        CHECK(store.tile_count() == 2);
    }
}

TEST_CASE("on_network_drive") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    CHECK_FALSE(mq::on_network_drive(dir.path()));
    CHECK_FALSE(mq::on_network_drive(dir.filePath(QStringLiteral("not/yet/there.gpkg"))));
    CHECK_FALSE(mq::on_network_drive(QString()));
#ifdef Q_OS_WIN
    CHECK(mq::on_network_drive(QStringLiteral("\\\\server\\share\\tiles\\osm.gpkg")));
    CHECK(mq::on_network_drive(QStringLiteral("//server/share/tiles/osm.gpkg")));
    CHECK(mq::on_network_drive(QStringLiteral("\\\\?\\UNC\\server\\share\\osm.gpkg")));
#endif
}

namespace {

/// What the host answered, by request.
struct Answers : gd::HostListener {
    std::map<gd::RequestId, std::string> got;
    void image_ready(gd::RequestId id, int width, int height,
                     std::span<const std::uint8_t> /*rgba*/) override {
        got[id] = "ready " + std::to_string(width) + "x" + std::to_string(height);
    }
    void image_failed(gd::RequestId id, bool missing, double /*retry_after*/) override {
        got[id] = missing ? "failed, missing" : "failed";
    }
    void tile_missing(gd::RequestId id) override { got[id] = "recorded missing"; }
};

} // namespace

TEST_CASE("QtHost: downloads into the store, with ETag and Expires; 404s recorded; reads") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    TileServer server;
    server.responses["/1/0/0.png"] = {
        200, "ETag: \"abc\"\r\nCache-Control: public, max-age=3600\r\nContent-Type: image/png\r\n",
        png_image()};
    server.responses["/1/0/1.png"] = {200, "Content-Type: text/html\r\n", "<html>busy</html>"};
    Answers answers;
    mq::QtHost host([] {});
    host.set_listener(&answers);
    const auto tile = [&](int z, int x, int y) { return store_tile(path, entry, z, x, y); };

    host.fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile(1, 0, 0), 1);
    host.fetch_tile(server.url("/1/1/1.png"), "MapGlobe test", tile(1, 1, 1), 2);
    host.fetch_tile(server.url("/1/0/1.png"), "MapGlobe test", tile(1, 0, 1), 3);
    REQUIRE(wait_until([&] { return answers.got.size() >= 3; }));
    CHECK(answers.got[1] == "ready 4x4");
    CHECK(answers.got[2] == "failed, missing");
    CHECK(answers.got[3] == "failed"); // an error page: not kept, and not an image
    host.stores().flush();
    {
        st::TileStore store = open_store(path);
        CHECK(store.tile_count() == 1);
        CHECK(store.missing_count() == 1);
        const st::ReadResult read = store.read({1, 0, 0}, std::nullopt, mq::unix_now());
        REQUIRE(read.found == st::Found::tile);
        CHECK(read.info.etag == std::optional<std::string>("\"abc\""));
        REQUIRE(read.info.downloaded);
        REQUIRE(read.info.expires);
        CHECK(*read.info.expires == *read.info.downloaded + 3600);
    }

    host.read_tile(tile(1, 0, 0), 4);
    host.read_tile(tile(1, 1, 1), 5);
    host.read_tile(tile(2, 0, 0), 6);
    gd::StoreTile no_store = tile(1, 0, 0);
    no_store.store.clear();
    host.fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", no_store, 7); // kept nowhere
    REQUIRE(wait_until([&] { return answers.got.size() >= 7; }));
    CHECK(answers.got[4] == "ready 4x4");
    CHECK(answers.got[5] == "recorded missing");
    CHECK(answers.got[6] == "failed, missing");
    CHECK(answers.got[7] == "ready 4x4");
    CHECK(server.requests == 4);
    host.shutdown();
    CHECK(open_store(path).tile_count() == 1);
}

TEST_CASE("QtHost: downloads over HTTP/1.1, where Qt tries IPv4 too when IPv6 does not answer") {
    // Over HTTP/2, Qt tries a server's addresses one at a time, 30 s each: a server whose
    // IPv6 address does not answer gives no tile before the 20 s timeout. Over HTTP/1.1 it
    // tries IPv4 300 ms after IPv6. A local server cannot show it; the requests can.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    TileServer server;
    server.responses["/1/0/0.png"] = {200, "Content-Type: image/png\r\n", png_image()};
    Answers answers;
    mq::QtHost host([] {});
    host.set_listener(&answers);
    auto* network = host.loader().findChild<QNetworkAccessManager*>();
    REQUIRE(network != nullptr);
    std::vector<QNetworkRequest> asked;
    QObject::connect(network, &QNetworkAccessManager::finished,
                     [&asked](QNetworkReply* reply) { asked.push_back(reply->request()); });

    gd::StoreTile no_store = store_tile(dir.filePath(QStringLiteral("osm.gpkg")), osm(), 1, 0, 0);
    no_store.store.clear();
    host.fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", no_store, 1);
    host.fetch_image(server.url("/1/0/0.png"), "MapGlobe test",
                     dir.filePath(QStringLiteral("0.png")).toStdString(), 2);
    REQUIRE(wait_until([&] { return asked.size() >= 2 && answers.got.size() >= 2; }));
    CHECK(answers.got[1] == "ready 4x4");
    CHECK(answers.got[2] == "ready 4x4");
    for (const QNetworkRequest& request : asked) {
        // Qt allows HTTP/2 unless told not to
        CHECK_FALSE(request.attribute(QNetworkRequest::Http2AllowedAttribute, true).toBool());
        CHECK(request.header(QNetworkRequest::UserAgentHeader).toString() == "MapGlobe test");
        CHECK(request.transferTimeout() == 20000);
    }
    host.shutdown();
}

TEST_CASE("QtHost: a 400 can count as missing, kept in memory only") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("osm.gpkg"));
    const std::string entry = osm();
    TileServer server;
    server.responses["/1/0/0.png"] = {400, {}, {}};
    server.responses["/1/1/1.png"] = {200, "Content-Type: image/png\r\n", png_image()};
    Answers answers;
    mq::QtHost host([] {});
    host.set_listener(&answers);
    const auto tile = [&](int z, int x, int y) { return store_tile(path, entry, z, x, y); };

    host.fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile(1, 0, 0), 1);
    REQUIRE(wait_until([&] { return answers.got.size() >= 1; }));
    CHECK(answers.got[1] == "failed"); // the globe tries it again
    host.set_bad_request_missing(true);
    host.fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile(1, 0, 0), 2);
    host.fetch_tile(server.url("/1/1/1.png"), "MapGlobe test", tile(1, 1, 1), 3);
    REQUIRE(wait_until([&] { return answers.got.size() >= 3; }));
    CHECK(answers.got[2] == "failed, missing");
    CHECK(answers.got[3] == "ready 4x4");
    host.stores().flush();
    CHECK(open_store(path).missing_count() == 0); // not recorded
    host.shutdown();
}

TEST_CASE("GlobeView: the layers' stores from basemaps.json, and store files of their own") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const std::string entry = osm(R"("packages": ["areas/osm_area.gpkg"], "cache_days": 30)");
    QDir(dir.path()).mkpath(QStringLiteral("areas"));
    {
        QFile json(dir.filePath(QStringLiteral("basemaps.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(R"({"osm": )" + entry + "}"));
    }
    const auto make_package = [&](const QString& name, const std::string& set_name) {
        st::TileStore package =
            st::TileStore::create(dir.filePath(name).toStdString(),
                                  gt::parse_tile_set(set_name, osm()), st::Kind::package, NOW);
        st::Batch batch;
        batch.tiles.push_back(st::TileWrite{{0, 0, 0}, png(), std::nullopt, {}, {}});
        package.write(batch, NOW);
        package.finish();
    };
    make_package(QStringLiteral("areas/osm_area.gpkg"), "osm_area");
    make_package(QStringLiteral("extra.gpkg"), "extra_table");

    mq::GlobeView view(dir.path(), QStringLiteral("osm"));
    CHECK(view.layer_names() == std::vector<std::string>{"natural_earth", "osm"});
    const std::vector<std::string> sets = view.available_tile_sets();
    CHECK(std::find(sets.begin(), sets.end(), "extra") != sets.end());

    const std::vector<mq::StoreFileInfo> osm_stores = view.layer_stores("osm");
    REQUIRE(osm_stores.size() == 2);
    CHECK(QFileInfo(QString::fromStdString(osm_stores[0].path)) ==
          QFileInfo(dir.filePath(QStringLiteral("areas/osm_area.gpkg"))));
    CHECK(osm_stores[0].kind == "package");
    CHECK(osm_stores[0].tiles == 1);
    CHECK(QString::fromStdString(osm_stores[1].path) == dir.path() + QStringLiteral("/osm.gpkg"));
    CHECK_FALSE(osm_stores[1].exists); // made by the first download
    CHECK(view.layer_stores("natural_earth").empty()); // bundled: no store

    view.set_layers({"natural_earth", "extra"});
    const std::vector<mq::StoreFileInfo> extra_stores = view.layer_stores("extra");
    REQUIRE(extra_stores.size() == 1);
    CHECK(extra_stores[0].kind == "package");
    view.shutdown();
}

TEST_CASE("GlobeView: the browser's tile files are packages only, without folders") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QDir(dir.path()).mkpath(QStringLiteral("areas"));
    {
        QFile json(dir.filePath(QStringLiteral("basemaps.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(R"({"osm": )" +
                                             osm(R"("packages": ["areas/osm_area.gpkg"])") + "}"));
    }
    const auto make_store = [&](const QString& name, const std::string& set_name, st::Kind kind) {
        st::TileStore store = st::TileStore::create(
            dir.filePath(name).toStdString(), gt::parse_tile_set(set_name, osm()), kind, NOW);
        st::Batch batch;
        batch.tiles.push_back(st::TileWrite{{0, 0, 0}, png(), std::nullopt, {}, {}});
        store.write(batch, NOW);
        store.finish();
    };
    make_store(QStringLiteral("areas/osm_area.gpkg"), "osm_area", st::Kind::package);
    make_store(QStringLiteral("downloaded.gpkg"), "downloaded", st::Kind::cache); // with a URL

    mq::GlobeView view;
    CHECK(view.load_basemaps(dir.path(), {}, mq::TileFiles::packages) ==
          std::vector<std::string>{"osm", "downloaded"});
    view.set_layers({"natural_earth", "osm", "downloaded"});
    const auto layer = [&](const std::string& name) -> const gt::ImageryLayer* {
        for (const auto& l : view.scene().surface.layers) {
            if (l->layer_id == name) {
                return l.get();
            }
        }
        return nullptr;
    };
    const gt::ImageryLayer* osm_layer = layer("osm");
    REQUIRE(osm_layer != nullptr);
    REQUIRE(osm_layer->packages.size() == 1);
    CHECK(QFileInfo(QString::fromStdString(osm_layer->packages[0])) ==
          QFileInfo(dir.filePath(QStringLiteral("areas/osm_area.gpkg"))));
    CHECK(osm_layer->cache.empty()); // downloads are not kept
    CHECK(osm_layer->root.empty());  // and no folder is read or written
    const gt::ImageryLayer* downloaded = layer("downloaded");
    REQUIRE(downloaded != nullptr);
    CHECK(downloaded->packages.size() == 1); // a cache file is read as a package
    CHECK(downloaded->cache.empty());
    CHECK(downloaded->root.empty());

    // osm's cache from the desktop, opened later: read as its last package once the
    // basemaps are loaded again; the layer shown is made anew with it
    make_store(QStringLiteral("osm.gpkg"), "osm", st::Kind::cache);
    view.load_basemaps(dir.path(), {}, mq::TileFiles::packages);
    CHECK(layer("osm") == osm_layer);
    view.set_layers(view.layer_names());
    osm_layer = layer("osm");
    REQUIRE(osm_layer->packages.size() == 2);
    CHECK(QFileInfo(QString::fromStdString(osm_layer->packages[1])) ==
          QFileInfo(dir.filePath(QStringLiteral("osm.gpkg"))));
    CHECK(layer("downloaded") == downloaded); // the same files: kept, with its tiles
    CHECK(mq::tile_files_of(QStringLiteral(":/app")) == mq::TileFiles::folders);
    CHECK(mq::tile_files_of(dir.path()) == mq::TileFiles::all);
    view.shutdown();
}

TEST_CASE("GlobeView: an application's own entries, with an API key") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    std::string keyed = osm();
    const std::string url = "https://tiles.example.org/{z}/{x}/{y}.png";
    keyed.replace(keyed.find(url), url.size(), "https://k.example.org/{z}/{x}/{y}?k={apikey}");
    std::vector<gt::TileSet> entries = {gt::parse_tile_set("osm", osm()),
                                        gt::parse_tile_set("user_keyed", keyed)};
    entries[1].api_key = "SECRET";
    mq::GlobeView view(dir.path(), QStringLiteral("osm"));
    CHECK(view.load_basemap_entries(dir.path(), entries) ==
          std::vector<std::string>{"osm", "user_keyed"});
    CHECK(view.tile_set_title("user_keyed") == "OSM-like");
    view.set_layers({"natural_earth", "user_keyed"});
    CHECK(view.layer_names() == std::vector<std::string>{"natural_earth", "user_keyed"});
    // The list again without user_keyed: it is no longer offered; Natural Earth stays
    CHECK(view.load_basemap_entries(dir.path(), {entries[0]}) ==
          std::vector<std::string>{"osm"});
    const std::vector<std::string> sets = view.available_tile_sets();
    CHECK(std::find(sets.begin(), sets.end(), "user_keyed") == sets.end());
    CHECK(std::find(sets.begin(), sets.end(), "natural_earth") != sets.end());
    view.set_layers(view.layer_names());
    CHECK(view.layer_names() == std::vector<std::string>{"natural_earth"});
    view.shutdown();
    // The cache keeps the entry with {apikey}, not the key
    const QString cache = dir.filePath(QStringLiteral("user_keyed.gpkg"));
    if (QFileInfo::exists(cache)) {
        const st::TileStore store = st::TileStore::open(cache.toStdString(), true);
        CHECK(store.entry().find("SECRET") == std::string::npos);
        CHECK(store.entry().find("{apikey}") != std::string::npos);
    }
}

TEST_CASE("GlobeView: polar tile sets are drawn as layers, but not offered for the whole globe") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    {
        QFile json(dir.filePath(QStringLiteral("basemaps.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(R"({"osm": )" + osm() + R"(, "arctic": {
            "projection": "EPSG:3413", "top_left": [-4194304, 4194304],
            "resolution_z0": 8192, "matrix_size_z0": [2, 2], "tile_size": 512,
            "min_zoom": 0, "max_zoom": 4, "folder": "arctic", "extension": "jpg"}})"));
    }
    mq::GlobeView view(dir.path(), QStringLiteral("osm"));
    CHECK(view.load_basemaps(dir.path()) == std::vector<std::string>{"osm"});
    const std::vector<std::string> sets = view.available_tile_sets();
    CHECK(std::find(sets.begin(), sets.end(), "arctic") == sets.end());
    CHECK(view.polar_tile_sets() == std::vector<std::string>{"arctic"});
    view.set_layers({"natural_earth", "osm", "arctic"});
    CHECK(view.layer_names() == std::vector<std::string>{"natural_earth", "osm", "arctic"});
    view.shutdown();
}

TEST_CASE("QtHost: a frame after a delay, one for each call, and none after shutdown") {
    int redraws = 0;
    mq::QtHost host([&redraws] { ++redraws; });
    QElapsedTimer timer;
    timer.start();
    host.request_redraw_after(0.05); // two downloads to try again: a frame for each
    host.request_redraw_after(0.05);
    CHECK(redraws == 0);
    CHECK(wait_until([&redraws] { return redraws == 2; }, 5000));
    CHECK(timer.elapsed() >= 140); // the 50 ms, and 100 ms so the frame comes after
    host.request_redraw_after(0.0);
    host.shutdown();
    wait_until([] { return false; }, 300);
    CHECK(redraws == 2);
}
