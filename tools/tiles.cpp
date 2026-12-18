// mapglobe_tiles: the tile store's tools (docs/tile-store.md, section 6). A console program.
//
//   mapglobe_tiles convert <tiles folder> <tile set> [--to file.gpkg]
//       A tile set's z/y/x folder into a store file: its cache (<folder>.gpkg next to the
//       folder) when it has a URL, else a package. The folder is kept.
//   mapglobe_tiles import <file.mbtiles> <file.gpkg>
//       An MBTiles file into a package: a tile set of its own, named after the new file.
//   mapglobe_tiles info <file.gpkg> [--table name]
//       What a store file holds.
//   mapglobe_tiles download <tiles folder> <tile set> --zoom 0-12 --to file.gpkg
//           (--bbox west,south,east,north | --bounds min_x,min_y,max_x,max_y)
//           [--user-agent text] [--max-tiles 100000]
//       An area into a new package, only for a tile set whose entry allows it
//       ("offline_allowed": true). --bbox is in degrees, for Web Mercator and EPSG:4326
//       tile sets; --bounds is in the tile set's own coordinates, for any grid.
//
// Exit status: 0 done, 1 failed (or some tiles failed to download), 2 wrong arguments.

#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace gt = mapglobe::globe_tiles;
namespace st = mapglobe::tile_store;

constexpr int CONNECTIONS = 2;      // downloads at a time: a polite client
constexpr int ATTEMPTS = 5;         // tries of a tile that fails (not 404 or 410)
constexpr double FIRST_WAIT = 1.0;  // seconds before the second try, doubled each time
constexpr double EARTH_RADIUS = 6378137.0; // Web Mercator's sphere

/// A wrong argument or a refused request: printed, with exit status 2.
struct Usage : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::int64_t now_seconds() {
    return QDateTime::currentSecsSinceEpoch();
}

std::string text(const QString& s) {
    return s.toStdString();
}

double megabytes(std::int64_t bytes) {
    return static_cast<double>(bytes) / static_cast<double>(st::MEGABYTE);
}

/// A tile set of <tiles folder>/basemaps.json.
gt::TileSet load_tile_set(const QString& tiles_dir, const QString& name) {
    QFile file(tiles_dir + QStringLiteral("/basemaps.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        throw Usage("no basemaps.json in " + text(tiles_dir));
    }
    const std::vector<gt::TileSet> sets = gt::parse_tile_sets(file.readAll().toStdString());
    const gt::TileSet* ts = gt::find_tile_set(sets, text(name));
    if (!ts) {
        std::string names;
        for (const gt::TileSet& s : sets) {
            names += (names.empty() ? "" : ", ") + s.name;
        }
        throw Usage("no tile set " + text(name) + " in " + text(tiles_dir) +
                    "/basemaps.json (it has " + names + ")");
    }
    return *ts;
}

void print_report(const std::string& path, const char* kind, const st::ConvertReport& report) {
    std::printf("%s: %lld tiles, a %s\n", path.c_str(), static_cast<long long>(report.tiles), kind);
    if (report.skipped.empty()) {
        return;
    }
    std::printf("%zu files left out:\n", report.skipped.size());
    const std::size_t shown = std::min<std::size_t>(report.skipped.size(), 20);
    for (std::size_t i = 0; i < shown; ++i) {
        std::printf("  %s\n", report.skipped[i].c_str());
    }
    if (report.skipped.size() > shown) {
        std::printf("  ... and %zu more\n", report.skipped.size() - shown);
    }
}

// ----------------------------------------------------------------- convert, import, info

int convert(const QString& tiles_dir, const QString& name, const QString& to) {
    const gt::TileSet ts = load_tile_set(tiles_dir, name);
    const std::string root = text(tiles_dir);
    const std::string folder = root + "/" + ts.folder;
    if (ts.folder.empty() || !QFileInfo(QString::fromStdString(folder)).isDir()) {
        throw Usage("tile set " + ts.name + " has no folder in " + root);
    }
    const std::string path = to.isEmpty() ? ts.cache_path(root) : text(to);
    const st::ConvertReport report = st::convert_folder(folder, ts, path, now_seconds());
    print_report(path, ts.url_template.empty() ? "package" : "cache", report);
    return 0;
}

int import_file(const QString& mbtiles, const QString& to) {
    const std::string name = text(QFileInfo(to).completeBaseName());
    const st::ConvertReport report = st::import_mbtiles(text(mbtiles), name, text(to), now_seconds());
    print_report(text(to), "package", report);
    return 0;
}

int info(const QString& path, const QString& table) {
    st::TileStore store = st::TileStore::open(text(path), true, text(table));
    const gt::TileSet ts = store.tile_set();
    std::printf("file:        %s\n", text(path).c_str());
    std::printf("kind:        %s%s\n", st::kind_text(store.kind()),
                store.mapglobe_file() ? "" : " (made elsewhere: read as a package)");
    const std::string title = ts.title.empty() ? "" : " (" + ts.title + ")";
    std::printf("tile set:    %s%s\n", store.table().c_str(), title.c_str());
    std::printf("grid:        %s, zoom %d to %d, tiles of %d px\n", ts.projection.c_str(),
                ts.min_zoom, ts.max_zoom, ts.tile_size);
    if (!ts.url_template.empty()) {
        std::printf("url:         %s\n", ts.url_template.c_str());
    }
    if (ts.cache_days) {
        std::printf("cache_days:  %g\n", *ts.cache_days);
    }
    if (ts.cache_mb) {
        std::printf("cache_mb:    %g\n", *ts.cache_mb);
    }
    if (ts.offline_allowed) {
        std::printf("offline_allowed: true\n");
    }
    std::int64_t file_bytes = QFileInfo(path).size();
    const QFileInfo wal(path + QStringLiteral("-wal"));
    if (wal.exists()) {
        file_bytes += wal.size();
    }
    std::printf("tiles:       %lld, %.1f MB (the file: %.1f MB)\n",
                static_cast<long long>(store.tile_count()), megabytes(store.tile_bytes()),
                megabytes(file_bytes));
    for (const auto& [zoom, count] : store.zoom_counts()) {
        std::printf("  zoom %2d:   %lld\n", zoom, static_cast<long long>(count));
    }
    if (store.mapglobe_file()) {
        std::printf("missing:     %lld (404s and 410s the server answered)\n",
                    static_cast<long long>(store.missing_count()));
    }
    return 0;
}

// ----------------------------------------------------------------- download

/// "a-b" or "a" -> (a, b).
std::array<int, 2> parse_zooms(const QString& value) {
    const QStringList parts = value.split(QLatin1Char('-'));
    bool ok_a = false;
    bool ok_b = false;
    const int a = parts.value(0).toInt(&ok_a);
    const int b = parts.size() > 1 ? parts.value(1).toInt(&ok_b) : a;
    if (!ok_a || (parts.size() > 1 && !ok_b) || parts.size() > 2 || b < a) {
        throw Usage("--zoom takes a level or a range, as 0-12");
    }
    return {a, b};
}

std::array<double, 4> parse_four(const QString& value, const char* option) {
    const QStringList parts = value.split(QLatin1Char(','));
    std::array<double, 4> out{};
    bool ok = parts.size() == 4;
    for (int i = 0; ok && i < 4; ++i) {
        out[static_cast<std::size_t>(i)] = parts[i].trimmed().toDouble(&ok);
    }
    if (!ok || out[0] >= out[2] || out[1] >= out[3]) {
        throw Usage(std::string(option) + " takes four numbers: west/min x, south/min y, "
                                          "east/max x, north/max y");
    }
    return out;
}

/// An area in degrees -> the tile set's coordinates (Web Mercator and EPSG:4326).
std::array<double, 4> projected(const gt::TileSet& ts, const std::array<double, 4>& bbox) {
    const int code = st::epsg_code(ts.projection);
    if (code == 4326) {
        return bbox;
    }
    if (code == 3857) {
        const double to_x = EARTH_RADIUS * std::numbers::pi / 180.0;
        return {bbox[0] * to_x, EARTH_RADIUS * gt::mercator_y(bbox[1]), bbox[2] * to_x,
                EARTH_RADIUS * gt::mercator_y(bbox[3])};
    }
    throw Usage("--bbox is for Web Mercator and EPSG:4326 tile sets; give --bounds in " +
                ts.projection + "'s coordinates");
}

/// The tiles of the tile set's grid that cover an area, zoom by zoom.
std::vector<st::TileKey> tiles_in(const gt::TileSet& ts, const std::array<double, 4>& area,
                                  int min_zoom, int max_zoom) {
    std::vector<st::TileKey> keys;
    for (int z = min_zoom; z <= max_zoom; ++z) {
        const double span = ts.tile_size * ts.resolution_z0 / std::ldexp(1.0, z);
        const long long columns = static_cast<long long>(ts.matrix_size_z0[0]) << z;
        const long long rows = static_cast<long long>(ts.matrix_size_z0[1]) << z;
        const auto clamp = [](double v, long long n) {
            return static_cast<int>(std::clamp<double>(v, 0.0, static_cast<double>(n - 1)));
        };
        const int x0 = clamp(std::floor((area[0] - ts.top_left[0]) / span), columns);
        const int x1 = clamp(std::ceil((area[2] - ts.top_left[0]) / span) - 1.0, columns);
        const int y0 = clamp(std::floor((ts.top_left[1] - area[3]) / span), rows);
        const int y1 = clamp(std::ceil((ts.top_left[1] - area[1]) / span) - 1.0, rows);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                keys.push_back({z, x, y});
            }
        }
    }
    return keys;
}

int download(const QString& tiles_dir, const QString& name, const QCommandLineParser& args,
             const QCommandLineOption& zoom, const QCommandLineOption& bbox,
             const QCommandLineOption& bounds, const QString& to, const QString& user_agent,
             long long max_tiles) {
    const gt::TileSet ts = load_tile_set(tiles_dir, name);
    if (!ts.offline_allowed) {
        throw Usage("tile set " + ts.name + " does not allow downloading areas ahead: its "
                    "entry has no \"offline_allowed\": true (its terms decide)");
    }
    if (ts.url_template.empty()) {
        throw Usage("tile set " + ts.name + " has no URL");
    }
    if (to.isEmpty()) {
        throw Usage("download needs --to, the package to make");
    }
    if (!args.isSet(zoom)) {
        throw Usage("download needs --zoom");
    }
    const auto [min_zoom, max_zoom] = parse_zooms(args.value(zoom));
    if (min_zoom < ts.min_zoom || max_zoom > ts.max_zoom) {
        throw Usage("tile set " + ts.name + " has zoom " + std::to_string(ts.min_zoom) + " to " +
                    std::to_string(ts.max_zoom));
    }
    std::array<double, 4> area{};
    if (args.isSet(bounds) == args.isSet(bbox)) {
        throw Usage("download needs --bbox or --bounds (one of them)");
    }
    if (args.isSet(bounds)) {
        area = parse_four(args.value(bounds), "--bounds");
    } else {
        area = projected(ts, parse_four(args.value(bbox), "--bbox"));
    }
    const std::vector<st::TileKey> keys = tiles_in(ts, area, min_zoom, max_zoom);
    if (static_cast<long long>(keys.size()) > max_tiles) {
        throw Usage("the area has " + std::to_string(keys.size()) + " tiles, more than --max-tiles " +
                    std::to_string(max_tiles));
    }
    st::TileStore store = st::TileStore::create(text(to), ts, st::Kind::package, now_seconds());
    std::printf("%s: %zu tiles of %s, zoom %d to %d\n", text(to).c_str(), keys.size(),
                ts.name.c_str(), min_zoom, max_zoom);

    QNetworkAccessManager network;
    QEventLoop loop;
    std::deque<std::pair<st::TileKey, int>> queue; // a tile and the tries made
    for (const st::TileKey& key : keys) {
        queue.emplace_back(key, 0);
    }
    int in_flight = 0;
    int waiting = 0; // to be tried again
    long long stored = 0;
    long long missing = 0;
    long long failed = 0;
    st::Batch batch;
    const auto write = [&](bool all) {
        if (batch.size() >= static_cast<std::size_t>(st::BATCH_ITEMS) || (all && !batch.empty())) {
            store.write(batch, now_seconds());
            batch = st::Batch{};
        }
    };
    const auto finished = [&] { return in_flight == 0 && waiting == 0 && queue.empty(); };
    std::function<void()> pump;
    pump = [&] {
        while (in_flight < CONNECTIONS && !queue.empty()) {
            const st::TileKey key = queue.front().first;
            const int tries = queue.front().second;
            queue.pop_front();
            QNetworkRequest request(QUrl(QString::fromStdString(ts.tile_url(key.z, key.x, key.y))));
            request.setHeader(QNetworkRequest::UserAgentHeader, user_agent);
            // HTTP/1.1, where Qt tries IPv4 too when IPv6 does not answer (as QtHost::get)
            request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
            request.setTransferTimeout(20000);
            QNetworkReply* reply = network.get(request);
            in_flight += 1;
            QObject::connect(reply, &QNetworkReply::finished, &loop, [&, reply, key, tries] {
                reply->deleteLater();
                in_flight -= 1;
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray data = reply->readAll();
                const std::span<const std::uint8_t> bytes(
                    reinterpret_cast<const std::uint8_t*>(data.constData()),
                    static_cast<std::size_t>(data.size()));
                if (reply->error() == QNetworkReply::NoError && !st::image_type(bytes).empty()) {
                    const std::int64_t now = now_seconds();
                    st::TileWrite tile;
                    tile.key = key;
                    tile.data.assign(bytes.begin(), bytes.end());
                    tile.downloaded = now;
                    if (const QByteArray etag = reply->rawHeader("ETag"); !etag.isEmpty()) {
                        tile.etag = etag.toStdString();
                    }
                    tile.expires = st::expires_from(reply->rawHeader("Cache-Control").toStdString(),
                                                    reply->rawHeader("Expires").toStdString(), now);
                    batch.tiles.push_back(std::move(tile));
                    stored += 1;
                } else if (status == 404 || status == 410) {
                    batch.missing.push_back(key);
                    missing += 1;
                } else if (tries + 1 < ATTEMPTS) {
                    bool ok = false;
                    const double asked =
                        QString::fromLatin1(reply->rawHeader("Retry-After")).toDouble(&ok);
                    const double wait = std::max(ok ? asked : 0.0, FIRST_WAIT * std::ldexp(1.0, tries));
                    waiting += 1;
                    QTimer::singleShot(static_cast<int>(wait * 1000.0), &loop, [&, key, tries] {
                        waiting -= 1;
                        queue.emplace_back(key, tries + 1);
                        pump();
                    });
                } else {
                    failed += 1;
                    std::fprintf(stderr, "\n%d/%d/%d: %s\n", key.z, key.x, key.y,
                                 reply->error() == QNetworkReply::NoError
                                     ? "not an image"
                                     : text(reply->errorString()).c_str());
                }
                write(false);
                std::printf("\r%lld of %zu", stored + missing + failed, keys.size());
                std::fflush(stdout);
                pump();
                if (finished()) {
                    loop.quit();
                }
            });
        }
    };
    pump();
    if (!finished()) {
        loop.exec();
    }
    write(true);
    store.finish();
    std::printf("\n%s: %lld tiles stored, %lld missing at the server (404 or 410), %lld failed\n",
                text(to).c_str(), stored, missing, failed);
    return failed > 0 ? 1 : 0;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("mapglobe_tiles"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "The tile store's tools (docs/tile-store.md).\n\n"
        "  convert <tiles folder> <tile set> [--to file.gpkg]\n"
        "      a tile set's folder into its cache, or a package when it has no URL\n"
        "  import <file.mbtiles> <file.gpkg>\n"
        "      an MBTiles file into a package, named after the new file\n"
        "  info <file.gpkg> [--table name]\n"
        "      what a store file holds\n"
        "  download <tiles folder> <tile set> --zoom 0-12 --to file.gpkg\n"
        "           (--bbox w,s,e,n | --bounds min_x,min_y,max_x,max_y)\n"
        "      an area into a new package, where the entry has \"offline_allowed\": true"));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("command"),
                                 QStringLiteral("convert, import, info or download"));
    const QCommandLineOption to(QStringLiteral("to"), QStringLiteral("the store file to make"),
                                QStringLiteral("file"));
    const QCommandLineOption table(QStringLiteral("table"),
                                   QStringLiteral("the tile table, in a file with more than one"),
                                   QStringLiteral("name"));
    const QCommandLineOption zoom(QStringLiteral("zoom"), QStringLiteral("zoom levels, as 0-12"),
                                  QStringLiteral("levels"));
    const QCommandLineOption bbox(QStringLiteral("bbox"),
                                  QStringLiteral("the area in degrees: west,south,east,north"),
                                  QStringLiteral("area"));
    const QCommandLineOption bounds(
        QStringLiteral("bounds"),
        QStringLiteral("the area in the tile set's coordinates: min_x,min_y,max_x,max_y"),
        QStringLiteral("area"));
    const QCommandLineOption user_agent(QStringLiteral("user-agent"),
                                        QStringLiteral("the User-Agent of the downloads"),
                                        QStringLiteral("text"), QStringLiteral("MapGlobe/0.1"));
    const QCommandLineOption max_tiles(QStringLiteral("max-tiles"),
                                       QStringLiteral("refuse areas of more tiles (100000)"),
                                       QStringLiteral("count"), QStringLiteral("100000"));
    for (const QCommandLineOption& option : {to, table, zoom, bbox, bounds, user_agent, max_tiles}) {
        parser.addOption(option);
    }
    parser.process(app);
    const QStringList args = parser.positionalArguments();
    const QString command = args.value(0);
    try {
        const auto need = [&](qsizetype count) {
            if (args.size() != count + 1) {
                throw Usage(text(command) + " takes " + std::to_string(count) +
                            " arguments (--help)");
            }
        };
        if (command == QLatin1String("convert")) {
            need(2);
            return convert(args[1], args[2], parser.value(to));
        }
        if (command == QLatin1String("import")) {
            need(2);
            return import_file(args[1], args[2]);
        }
        if (command == QLatin1String("info")) {
            need(1);
            return info(args[1], parser.value(table));
        }
        if (command == QLatin1String("download")) {
            need(2);
            bool ok = false;
            const long long limit = parser.value(max_tiles).toLongLong(&ok);
            if (!ok || limit <= 0) {
                throw Usage("--max-tiles takes a count");
            }
            return download(args[1], args[2], parser, zoom, bbox, bounds, parser.value(to),
                            parser.value(user_agent), limit);
        }
        throw Usage(command.isEmpty() ? "a command is needed: convert, import, info or download"
                                      : "no command " + text(command) +
                                            ": convert, import, info or download");
    } catch (const Usage& e) {
        std::fprintf(stderr, "mapglobe_tiles: %s\n", e.what());
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mapglobe_tiles: %s\n", e.what());
        return 1;
    }
}
