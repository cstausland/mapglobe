#include <mapglobe/qt/globe_view.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <rhi/qrhi.h>
#ifdef __EMSCRIPTEN__
#include <emscripten/val.h>
#endif

namespace mapglobe::qt {

namespace gt = globe_tiles;
namespace st = tile_store;

GlobeView::GlobeView(std::shared_ptr<QtHost> host, int, int)
    : globe_view::GlobeView(host), host_(host.get()) {
    host_->set_listener(&scene());
    // The models' files parsed are shared with the program's other views
    scene().models.assets = host_->loader().model_assets();
}

GlobeView::GlobeView(const QString& tiles_dir, const QString& tile_set_name)
    : GlobeView(std::make_shared<QtHost>([this]() { listener().update_requested(); }), 0, 0) {
    load_basemaps(DATA_DIR);
    std::vector<std::string> names = {"natural_earth"};
    if (!tiles_dir.isEmpty()) {
        const std::string wanted = tile_set_name.toStdString();
        for (const std::string& name : load_basemaps(tiles_dir)) {
            if ((wanted.empty() || name == wanted) && names.size() == 1) {
                names.push_back(name);
            }
        }
        if (names.size() == 1) {
            set_notice("No tile set the globe can show in " + tiles_dir.toStdString());
        }
    }
    set_layers(names);
    try {
        load_heights(tiles_dir);
    } catch (const std::exception& e) {
        if (notice().empty()) {
            set_notice(std::string("The height sources are the bundled ones: ") + e.what());
        }
        load_heights({});
    }
}

GlobeView::~GlobeView() {
    // Late answers must not reach the scene while it goes away.
    host_->set_listener(nullptr);
    host_->shutdown();
}

// ----------------------------------------------------------------- frames

void GlobeView::initialize(QRhi* rhi, QRhiRenderTarget* render_target, int sample_count,
                           int logical_width, int logical_height) {
    if (rhi != current_rhi_) {
        if (device_.is_attached()) {
            device_.release();
            scene().gpu_lost();
        }
        current_rhi_ = rhi;
        if (!device_.attach(rhi, render_target->renderPassDescriptor(), sample_count)) {
            qWarning("MapGlobe: %s", device_.error.c_str());
        }
    }
    const QSize pixels = render_target->pixelSize();
    const double ratio = static_cast<double>(pixels.width()) / std::max(logical_width, 1);
    scene().resize(logical_width, logical_height, ratio);
}

void GlobeView::render(QRhiCommandBuffer* cb, QRhiRenderTarget* render_target) {
    QElapsedTimer timer;
    timer.start();
    const globe_device::Frame frame = scene().render(device_);
    device_.render(cb, render_target, frame);
    frame_drawn(static_cast<double>(timer.nsecsElapsed()) * 1e-6);
}

void GlobeView::release_resources() {
    device_.release();
    scene().gpu_lost();
    current_rhi_ = nullptr;
}

void GlobeView::shutdown() {
    host_->shutdown();
}

const globe_device::DeviceCapabilities& GlobeView::capabilities() const {
    return device_.capabilities();
}

// ----------------------------------------------------------------- tile sets and layers

std::vector<std::string> GlobeView::load_basemaps(const QString& tiles_dir,
                                                  const QString& basemaps_file,
                                                  std::optional<TileFiles> files) {
    QFile file(basemaps_file.isEmpty() ? tiles_dir + QStringLiteral("/basemaps.json")
                                       : basemaps_file);
    if (!file.open(QIODevice::ReadOnly)) {
        return load_entries(tiles_dir, nullptr, basemaps_file, files, false);
    }
    const std::vector<gt::TileSet> entries = gt::parse_tile_sets(file.readAll().toStdString());
    return load_entries(tiles_dir, &entries, basemaps_file, files, false);
}

std::vector<std::string> GlobeView::load_basemap_entries(
    const QString& tiles_dir, const std::vector<gt::TileSet>& entries,
    std::optional<TileFiles> files) {
    return load_entries(tiles_dir, &entries, QString(), files, true);
}

std::vector<std::string> GlobeView::load_entries(const QString& tiles_dir,
                                                 const std::vector<gt::TileSet>* entries,
                                                 const QString& basemaps_file,
                                                 std::optional<TileFiles> files,
                                                 bool replace) {
    const std::string root = tiles_dir.toStdString();
    const TileFiles kind = files ? *files : tile_files_of(tiles_dir);
    const bool stores = kind != TileFiles::folders;
    // Without folders (the browser) the layers read no tile files and keep no downloads.
    const std::string folder_root = kind == TileFiles::packages ? std::string() : root;
    std::vector<TileSource> sources;
    const bool has_json = entries != nullptr;
    if (has_json) {
        for (const gt::TileSet& ts : *entries) {
            TileSource source{ts, folder_root, {}, {}};
            if (stores) {
                for (const std::string& package : ts.packages) {
                    source.packages.push_back(root + "/" + package);
                }
            }
            if (kind == TileFiles::all) {
                // Without a URL nothing is downloaded: a cache only when one was made
                // (mapglobe_tiles convert), so that a folder's tiles are not looked for in
                // a file that is not there.
                const std::string cache = ts.cache_path(root);
                if (!ts.url_template.empty() || QFileInfo::exists(QString::fromStdString(cache))) {
                    source.cache = cache;
                }
            } else if (kind == TileFiles::packages) {
                // A cache from the desktop, opened in the browser, is read as the tile set's
                // last package: nothing is downloaded into it.
                const std::string cache = ts.cache_path(root);
                if (QFileInfo::exists(QString::fromStdString(cache))) {
                    source.packages.push_back(cache);
                }
            }
            sources.push_back(std::move(source));
        }
    }
    if (stores) {
        // A store file that no entry names is a tile set of its own, named after the file
        // (section 2): a cache it downloads into, or a package.
        const QDir dir(tiles_dir);
        for (const QString& name :
             dir.entryList({QStringLiteral("*.gpkg")}, QDir::Files, QDir::Name)) {
            const QFileInfo info(dir.filePath(name));
            const bool named = std::any_of(sources.begin(), sources.end(), [&](const auto& s) {
                return QFileInfo(QString::fromStdString(s.cache)) == info ||
                       std::any_of(s.packages.begin(), s.packages.end(), [&](const auto& p) {
                           return QFileInfo(QString::fromStdString(p)) == info;
                       });
            });
            const std::string set_name = info.completeBaseName().toStdString();
            const std::string path = root + "/" + name.toStdString();
            if (named) {
                continue;
            }
            if (std::any_of(sources.begin(), sources.end(),
                            [&](const auto& s) { return s.tile_set.name == set_name; })) {
                qWarning("MapGlobe: %s: not read, as basemaps.json has a tile set of that name",
                         path.c_str());
                continue;
            }
            try {
                const st::TileStore store = st::TileStore::open(path, true);
                TileSource source{store.tile_set(), folder_root, {}, {}};
                source.tile_set.name = set_name;
                if (kind == TileFiles::all && store.kind() == st::Kind::cache &&
                    !source.tile_set.url_template.empty()) {
                    source.cache = path;
                } else {
                    source.packages.push_back(path);
                }
                sources.push_back(std::move(source));
            } catch (const std::exception& e) {
                qWarning("MapGlobe: %s", e.what());
            }
        }
    }
    if (!has_json && sources.empty()) {
        set_notice(basemaps_file.isEmpty() ? "No basemaps.json in " + root
                                           : "No " + basemaps_file.toStdString());
        return {};
    }
    return add_tile_sources(std::move(sources), replace);
}

std::vector<StoreFileInfo> GlobeView::layer_stores(const std::string& name) {
    std::vector<StoreFileInfo> out;
    const std::shared_ptr<gt::ImageryLayer> shown = layer(name);
    if (!shown) {
        return out;
    }
    for (const std::string& package : shown->packages) {
        out.push_back(host_->stores().info(package));
    }
    if (!shown->cache.empty()) {
        out.push_back(host_->stores().info(shown->cache));
    }
    return out;
}

// ----------------------------------------------------------------- terrain

std::vector<std::string> GlobeView::load_heights(const QString& tiles_dir,
                                                 const QString& heights_file) {
    QString path = heights_file;
    if (path.isEmpty() && !tiles_dir.isEmpty()) {
        const QString own = QDir(tiles_dir).filePath(QStringLiteral("heights.json"));
        if (QFileInfo::exists(own)) {
            path = own;
        }
    }
    if (path.isEmpty()) {
        path = DATA_DIR + QStringLiteral("/heights.json");
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw std::runtime_error("cannot read " + path.toStdString());
    }
    std::vector<globe_heights::HeightSource> sources =
        globe_heights::parse_height_sources(file.readAll().toStdString());
    // Their store files beside heights.json, in heights/; the
    // bundled data and the browser have none yet
    std::string root;
    if (!tiles_dir.isEmpty() && tile_files_of(tiles_dir) == TileFiles::all) {
        root = QDir(tiles_dir).filePath(QStringLiteral("heights")).toStdString();
    }
    set_height_sources(std::move(sources), root);
    return height_sources();
}

std::shared_ptr<globe_heights::Heights>
GlobeView::make_height_layer(const std::vector<globe_heights::HeightSource>& sources,
                             const std::string& root,
                             std::shared_ptr<const globe_geoid::Geoid> geoid) {
    // Shared with the program's other views of the same sources
    return host_->loader().height_layer(sources, root, std::move(geoid));
}

std::shared_ptr<const globe_geoid::Geoid> GlobeView::platform_geoid() {
    return bundled_geoid(); // nullptr in the browser: fetched when terrain is turned on
}

#ifdef __EMSCRIPTEN__
std::string GlobeView::default_geoid_url() const {
    // Beside the page
    const QUrl page(
        QString::fromStdString(emscripten::val::global("location")["href"].as<std::string>()));
    return page.resolved(QUrl(QString::fromLatin1(globe_geoid::GEOID_FILE)))
        .toString()
        .toStdString();
}
#endif

// ----------------------------------------------------------------- the bundled data

globe_stars::Catalogue bundled_star_catalogue() {
    QFile file(DATA_DIR + QStringLiteral("/bsc5_stars.csv"));
    if (!file.open(QIODevice::ReadOnly)) {
        throw std::runtime_error("the bundled star catalogue is missing");
    }
    const QByteArray bytes = file.readAll();
    return globe_stars::read_catalogue(
        std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
}

std::shared_ptr<const globe_geoid::Geoid> bundled_geoid() {
#ifdef __EMSCRIPTEN__
    return nullptr;
#else
    static const std::shared_ptr<const globe_geoid::Geoid> geoid = [] {
        QFile file(DATA_DIR + QStringLiteral("/") + QLatin1StringView(globe_geoid::GEOID_FILE));
        if (!file.open(QIODevice::ReadOnly)) {
            throw std::runtime_error("the bundled geoid grid is missing");
        }
        const QByteArray bytes = file.readAll();
        return std::make_shared<const globe_geoid::Geoid>(globe_geoid::Geoid::decode(
            std::span(reinterpret_cast<const std::uint8_t*>(bytes.constData()),
                      static_cast<std::size_t>(bytes.size()))));
    }();
    return geoid;
#endif
}

void GlobeView::load_data(const std::string& file, DataDone done) {
    QFile resource(DATA_DIR + QStringLiteral("/") + QString::fromStdString(file));
    if (!resource.open(QIODevice::ReadOnly)) {
        done({}, "the bundled file is missing");
        return;
    }
    const QByteArray bytes = resource.readAll();
    done(std::span(reinterpret_cast<const std::uint8_t*>(bytes.constData()),
                   static_cast<std::size_t>(bytes.size())),
         "");
}

// ----------------------------------------------------------------- overlays

void GlobeView::set_overlay(const std::string& name, const QImage& image, const std::string& corner,
                            double margin) {
    const Rgba8Image rgba = image_to_rgba(image);
    set_overlay_rgba(name, rgba.width, rgba.height, rgba.rgba, corner, margin);
}

std::optional<globe_view::LabelImage> GlobeView::attribution_image(const std::string& text,
                                                                   double ratio) {
    Rgba8Image image = image_to_rgba(
        paint_label(text, 11.0 * ratio, {0.1, 0.1, 0.1, 1.0}, {1.0, 1.0, 1.0, 0.7}, 3.0 * ratio));
    return globe_view::LabelImage{image.width, image.height, std::move(image.rgba)};
}

} // namespace mapglobe::qt
