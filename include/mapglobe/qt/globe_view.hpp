// GlobeView: all of the globe but the widget. What needs no Qt, most of its calls, is the
// core's (mapglobe/core/globe_view.hpp), which it derives from; here are the RHI device, the
// Qt Host, the bundled data, and what reads folders.
//
// A widget shell (the C++ GlobeWidget, or the Python one over the bindings) only turns
// Qt events into calls on it, hands it each frame's QRhi objects, and turns its callbacks
// (GlobeViewListener) into signals. QRhi objects are valid only inside the frame hooks;
// GlobeView keeps none of them but the QRhi it is attached to.

#pragma once

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_view.hpp>
#include <mapglobe/qt/globe_qt_host.hpp>
#include <mapglobe/qt/globe_qt_store.hpp>
#include <mapglobe/qt/globe_rhi.hpp>

#include <QImage>
#include <QString>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

class QRhi;
class QRhiCommandBuffer;
class QRhiRenderTarget;

namespace mapglobe::qt {

/// The bundled data (Natural Earth base layer, coastlines, stars, the height sources), as
/// Qt resources.
inline const QString DATA_DIR = QStringLiteral(":/mapglobe/data");

/// The bundled star catalogue: the Yale Bright Star Catalogue, 5th revised edition
/// (Hoffleit and Warren 1991; CDS catalogue V/50), its own values.
/// Read from the resources at each call.
globe_stars::Catalogue bundled_star_catalogue();

/// The bundled geoid: EGM2008 on a 5' grid,
/// decoded from the resources the first time it is asked for (about 0.3 s) and kept. Any
/// thread may ask. The browser build does not carry the grid, so there this
/// returns nullptr: GlobeView fetches the file when terrain is first turned on
/// (set_geoid_url).
std::shared_ptr<const globe_geoid::Geoid> bundled_geoid();

using globe_view::format_distance;
using globe_view::format_lon_lat;
using globe_view::GlobeViewListener;
using globe_view::GraphicsInfo;

/// Owner: the widget shell.
class GlobeView : public globe_view::GlobeView {
public:
    /// The bundled Natural Earth base layer (zoom 0-2) is always available and shown at
    /// the bottom. tiles_dir: a folder with a basemaps.json; its tile set `tile_set_name`
    /// (or the first one the globe can show) is shown on top. The height sources are
    /// load_heights(tiles_dir)'s.
    explicit GlobeView(const QString& tiles_dir = {}, const QString& tile_set_name = {});
    ~GlobeView() override;
    GlobeView(const GlobeView&) = delete;
    GlobeView& operator=(const GlobeView&) = delete;

    RhiRenderDevice& device() { return device_; }
    QtHost& host() { return *host_; }

    // frames (from the widget's QRhiWidget)
    /// QRhiWidget::initialize: attach to a new QRhi, and take the size.
    void initialize(QRhi* rhi, QRhiRenderTarget* render_target, int sample_count, int logical_width,
                    int logical_height);
    /// QRhiWidget::render: build the frame and record it.
    void render(QRhiCommandBuffer* cb, QRhiRenderTarget* render_target);
    /// QRhiWidget::releaseResources: the QRhi goes away.
    void release_resources();
    /// Stop the downloads and the decoding (before the window closes).
    void shutdown();

    // tile sets and layers
    /// Make the tile sets in tiles_dir/basemaps.json available, and the store files in
    /// tiles_dir that no entry names (docs/tile-store.md, section 2). Returns the names of
    /// those the globe can show (Web Mercator and EPSG:4326). Each gets its store: the
    /// entry's packages and its cache (`<folder>.gpkg`). `files` (default: the platform's,
    /// tile_files_of) says which: the bundled data's (DATA_DIR) have folders only; in the
    /// browser a store file is a package (an entry's cache file, opened there, is read as
    /// its last package), there is no cache, and no folder is read, so the downloads are
    /// not kept. basemaps_file: the entries from this file instead (an
    /// application's own, such as a bundled one); their store files are still in
    /// tiles_dir.
    std::vector<std::string> load_basemaps(const QString& tiles_dir,
                                           const QString& basemaps_file = {},
                                           std::optional<TileFiles> files = std::nullopt);
    /// As load_basemaps(), with these entries instead of a file's: an application's own
    /// list, such as its bundled basemaps followed by the user's, with their API keys
    /// (TileSet::api_key). Their store files are in tiles_dir. The list replaces the one the
    /// last call gave: a tile set of that one that is not in this one (an application's
    /// basemap removed) is no longer offered. load_basemaps() only adds.
    std::vector<std::string> load_basemap_entries(
        const QString& tiles_dir, const std::vector<globe_tiles::TileSet>& entries,
        std::optional<TileFiles> files = std::nullopt);
    /// A shown layer's store files: its packages, then its cache; what each holds.
    std::vector<StoreFileInfo> layer_stores(const std::string& name);

    // terrain
    /// The height sources of tiles_dir/heights.json, or of heights_file; without either,
    /// the bundled heights.json (AWS's Terrarium tiles). Their store files (packages and
    /// caches) are in tiles_dir/heights; without a tiles_dir, or in Qt resources, there are
    /// none, and downloads are not kept. Returns their names, in their order. Throws
    /// std::runtime_error for a file that cannot be read, and as parse_height_sources.
    std::vector<std::string> load_heights(const QString& tiles_dir,
                                          const QString& heights_file = {});

    // overlays
    /// Show an image in a corner of the view (top-left, top-right, bottom-left,
    /// bottom-right), at its own size in device pixels. Setting a name again replaces it.
    void set_overlay(const std::string& name, const QImage& image,
                     const std::string& corner = "bottom-right", double margin = 8.0);

protected:
    const globe_device::DeviceCapabilities& capabilities() const override;
    /// From the resources, at once.
    void load_data(const std::string& file, DataDone done) override;
    std::shared_ptr<const globe_geoid::Geoid> platform_geoid() override;
#ifdef __EMSCRIPTEN__
    std::string default_geoid_url() const override;
#endif
    std::shared_ptr<globe_heights::Heights>
    make_height_layer(const std::vector<globe_heights::HeightSource>& sources,
                      const std::string& root,
                      std::shared_ptr<const globe_geoid::Geoid> geoid) override;
    std::optional<globe_view::LabelImage> attribution_image(const std::string& text,
                                                            double ratio) override;

private:
    /// Over this Host. Three parameters, so that no call of the public one can mean it.
    GlobeView(std::shared_ptr<QtHost> host, int, int);
    /// load_basemaps() with the entries read (null: there was no file; basemaps_file names
    /// it in the notice). replace: as load_basemap_entries().
    std::vector<std::string> load_entries(const QString& tiles_dir,
                                          const std::vector<globe_tiles::TileSet>* entries,
                                          const QString& basemaps_file,
                                          std::optional<TileFiles> files, bool replace);

    QtHost* host_; // the base's
    RhiRenderDevice device_;
    QRhi* current_rhi_ = nullptr;
};

} // namespace mapglobe::qt
