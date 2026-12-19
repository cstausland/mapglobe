// GlobeQtHost: the Host seam on Qt.
//
// It reads local files (and Qt resources) and downloads tiles (QNetworkAccessManager),
// saves downloads to the cache file the core names, reads and writes the tile store's files
// (docs/tile-store.md: reads on the pool, a writer thread per cache), decodes images on a
// thread pool, draws symbols and labels with QPainter, and hands the core
// plain RGBA bytes on the GUI thread, never in the middle of a frame. Retries and back-off
// are the core's job; the host only reports what happened (missing, or a Retry-After).
//
// For the height layer it reads and downloads tiles' bytes without
// decoding them, runs the layer's decoding on a pool of its own, and runs its tasks on the
// GUI thread: the layer's answers and callbacks come there.
//
// The work is the QtLoader's, which every QtHost of a program shares (several globes, a 2D
// map beside them): a tile that several views ask for at once is downloaded, read and
// decoded once, the store files have one writer each, and views of the same height sources
// share one height layer, and the models' files parsed.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/qt/globe_qt_store.hpp>

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class QNetworkAccessManager;
class QNetworkReply;

namespace mapglobe::qt {

struct Rgba8Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba; // top row first
};
/// QImage -> width, height and RGBA bytes, top row first.
Rgba8Image image_to_rgba(const QImage& image);

/// The outline of a symbol of radius r (half its size) around (0, 0), y down; nothing for
/// a circle. The shapes a 2D map draws its symbols with.
std::optional<std::vector<std::array<double, 2>>> symbol_polygon(const std::string& name, double r);
/// A symbol in an image just large enough (2D look: a filled shape with an outline).
QImage paint_symbol(const std::string& name, double size, const globe_device::Rgba& fill,
                    const globe_device::Rgba& outline, double outline_width);
/// Text in a box (the 2D LabelItem look): lines split at newlines, left aligned.
QImage paint_label(const std::string& text, double font_size, const globe_device::Rgba& colour,
                   const globe_device::Rgba& background, double padding);

/// What a load gives each that waits for it (QtLoader): an image decoded, bytes, or why
/// there is none.
struct Loaded {
    // An image (width > 0), decoded once for all that wait
    int width = 0;
    int height = 0;
    QByteArray rgba;
    // Bytes (the height layer's loads, and a model's files)
    globe_device::BytesAnswer bytes;
    // Why there is no image
    bool file_missing = false;     ///< a file that is not there; a store's tile absent or expired
    bool recorded_missing = false; ///< the store records that the server has no such tile
    int status = 0;                ///< a download's HTTP status when it failed (0: no answer)
    double retry_after = 0.0;      ///< a download's Retry-After, in seconds
    std::string error;             ///< a download's error, as Qt words it
};

/// The work every QtHost of a program shares (see the top of this file). The first QtHost
/// makes it and the last one lets it go; when every one of them has shut down, it stops:
/// its downloads end, its threads finish and its store files are closed. GUI thread only:
/// every answer comes there, after the call, never in the middle of a frame.
///
/// It is a Host for height layers (the bytes calls, post and work), so that a layer shared
/// by several views lives as long as it is used.
class QtLoader : public QObject,
                 public globe_device::Host,
                 public std::enable_shared_from_this<QtLoader> {
    Q_OBJECT

public:
    using Done = std::function<void(const Loaded&)>;

    /// The loader the program's QtHosts share, or a new one when there is none (or it has
    /// stopped).
    static std::shared_ptr<QtLoader> shared();
    QtLoader();
    ~QtLoader() override;
    QtLoader(const QtLoader&) = delete;
    QtLoader& operator=(const QtLoader&) = delete;

    /// The store files it reads and writes.
    StoreFiles& stores() { return stores_; }
    /// Downloads started so far: one for each URL, however many ask for it at once.
    long long downloads_started() const { return downloads_started_; }
    bool stopped() const { return stopped_; }

    // The Host's own image requests are a scene's, which a QtHost answers; the loader (the
    // Host of height layers) leaves them as the Host does.
    using globe_device::Host::fetch_image;
    using globe_device::Host::fetch_tile;
    using globe_device::Host::read_image;
    using globe_device::Host::read_tile;

    // Loads for a client (a QtHost): the answer comes to `done` on the GUI thread, once,
    // unless cancel(client) comes first. Loads with the same key while one is under way
    // wait for it.
    void fetch_image(const void* client, const std::string& url, const std::string& user_agent,
                     const std::string& save_path, Done done);
    void fetch_tile(const void* client, const std::string& url, const std::string& user_agent,
                    const globe_device::StoreTile& tile, Done done);
    void read_tile(const void* client, const globe_device::StoreTile& tile, Done done);
    /// A file decoded (max_size > 0: scaled so that its longer side is that many pixels).
    void read_image(const void* client, const std::string& path, double max_size, Done done);
    /// Bytes decoded (not merged: bytes have no name).
    void decode(const void* client, QByteArray bytes, double max_size, Done done);
    void fetch_bytes(const void* client, const std::string& url, const std::string& user_agent,
                     const globe_device::StoreTile& tile, Done done);
    void read_tile_bytes(const void* client, const globe_device::StoreTile& tile, Done done);
    void read_file_bytes(const void* client, const std::string& path, Done done);
    /// Drop the client's loads: their answers do not come. One that nobody waits for any
    /// more stops (a download is aborted). fail_bytes: a bytes load is answered as failed
    /// ("the view has shut down"), since each of a height layer's calls must be answered.
    void cancel(const void* client, bool fail_bytes);
    /// A QtHost begins, or ends (after shutdown, or when it goes): when the last that began
    /// has ended, the loader stops.
    void attach(const void* client);
    void detach(const void* client);

    /// The height layer of these sources and store root that the program's views share (made
    /// with `geoid` by the first to ask). It keeps the loader while it lives. Sources that
    /// were not read from an entry (TileSet::entry) are not shared.
    std::shared_ptr<globe_heights::Heights>
    height_layer(const std::vector<globe_heights::HeightSource>& sources, const std::string& root,
                 std::shared_ptr<const globe_geoid::Geoid> geoid);
    /// The models' files parsed, for the scenes of the program's views.
    const std::shared_ptr<globe_models::ModelAssets>& model_assets() const { return model_assets_; }

    // Host (for height layers made over the loader)
    double now() override;
    double wall_time() override;
    void post(std::function<void()> task) override;
    void work(std::function<void()> job, std::function<void()> done) override;
    bool can_download() const override;
    void read_tile_bytes(const globe_device::StoreTile& tile,
                         globe_device::BytesCallback done) override;
    void read_file_bytes(const std::string& path, globe_device::BytesCallback done) override;
    void fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                          const globe_device::StoreTile& tile,
                          globe_device::BytesCallback done) override;

private:
    struct Waiter {
        const void* client = nullptr;
        Done done;
        bool bytes = false;
    };
    struct Pending {
        long long serial = 0;
        std::vector<Waiter> waiters;
        QNetworkReply* reply = nullptr;
        std::optional<globe_device::StoreTile> tile;  // a download kept in this store file
        QString save_path;                            // fetch_image's cache file
        bool decode = false;                          // a download decoded (else its bytes)
        std::shared_ptr<std::atomic<bool>> cancelled; // a job on the pool
    };
    bool stopped_ = false;
    StoreFiles stores_; // before the pools: their jobs are done when they go away
    QThreadPool pool_;
    // The height layer's reads and decoding
    QThreadPool work_pool_;
    QNetworkAccessManager* network_;
    QElapsedTimer clock_;
    long long next_serial_ = 1;
    long long downloads_started_ = 0;
    std::map<std::string, Pending> pending_;
    std::map<QNetworkReply*, std::string> replies_;
    std::vector<const void*> clients_;
    std::map<std::string, std::weak_ptr<globe_heights::Heights>> height_layers_;
    std::shared_ptr<globe_models::ModelAssets> model_assets_;

    /// Wait on the load with this key, or start it (start: with the new entry, which is
    /// pending_[key]). Returns false when it was under way.
    bool join(const std::string& key, Waiter waiter);
    /// Answer those that wait on the load (when it is still the one with this serial).
    void finish(const std::string& key, long long serial, const Loaded& loaded);
    /// Run on the pool (or between frames without threads), then finish on the GUI thread.
    void run_job(const std::string& key, std::function<Loaded()> job, bool work_pool);
    void start_download(const std::string& key, const std::string& url,
                        const std::string& user_agent);
    void on_reply(QNetworkReply* reply);
    QNetworkReply* get(const std::string& url, const std::string& user_agent);
    /// Stop: abort the downloads, wait for the threads, close the store files.
    void stop();
};

/// The Host of one view (GlobeView makes one) or of a 2D map: its requests, its clock and
/// its frames, with the work done by the program's QtLoader. `redraw` asks the widget for
/// a frame.
class QtHost : public QObject, public globe_device::Host {
    Q_OBJECT

public:
    explicit QtHost(std::function<void()> redraw);
    ~QtHost() override;

    void set_listener(globe_device::HostListener* listener) { listener_ = listener; }
    /// A 400 answer counts as missing, as a 404 does, but is not recorded in the store:
    /// ArcGIS answers 400 for a tile outside its matrix (docs/tile-store.md, section 4).
    /// Off, the globe tries such a tile again.
    void set_bad_request_missing(bool on) { bad_request_missing_ = on; }

    // Host
    void request_redraw() override;
    void request_redraw_after(double seconds) override;
    double now() override;
    double wall_time() override;
    void read_image(const std::string& path, globe_device::RequestId request_id,
                    double max_size) override;
    /// As read_image, on the pool (a model's images).
    bool decode_image(std::vector<std::uint8_t> bytes, globe_device::RequestId request_id,
                      double max_size) override;
    void fetch_image(const std::string& url, const std::string& user_agent,
                     const std::string& save_path, globe_device::RequestId request_id) override;
    void read_tile(const globe_device::StoreTile& tile, globe_device::RequestId request_id) override;
    void fetch_tile(const std::string& url, const std::string& user_agent,
                    const globe_device::StoreTile& tile, globe_device::RequestId request_id) override;
    void draw_symbol(globe_device::RequestId request_id, const std::string& name, double size,
                     const globe_device::Rgba& fill, const globe_device::Rgba& outline,
                     double outline_width) override;
    void draw_label(globe_device::RequestId request_id, const std::string& text, double font_size,
                    const globe_device::Rgba& colour, const globe_device::Rgba& background,
                    double padding) override;
    /// Its answers still to come do not come.
    void cancel_requests() override;

    // The height layer's. Any thread may call them; the answers come on
    // the GUI thread, never inside the call.
    /// Run the task on the GUI thread, after what is queued there.
    void post(std::function<void()> task) override;
    /// The job on the height layer's pool (between frames without threads), then done on
    /// the GUI thread.
    void work(std::function<void()> job, std::function<void()> done) override;
    /// Until shutdown().
    bool can_download() const override;
    void read_tile_bytes(const globe_device::StoreTile& tile,
                         globe_device::BytesCallback done) override;
    /// A file's bytes, or a Qt resource's (":/...").
    void read_file_bytes(const std::string& path, globe_device::BytesCallback done) override;
    /// Kept in the store file as fetch_tile keeps a tile; a 404 or 410 is recorded there and
    /// answers no_data (a 400 too, without recording it, under set_bad_request_missing).
    void fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                          const globe_device::StoreTile& tile,
                          globe_device::BytesCallback done) override;

    /// Its answers end: its requests are dropped, and the height layer's calls under way are
    /// answered failed, as are those after it. When it is the last of the program's hosts
    /// still running, the loader stops: the downloads end, the decoding and the store reads
    /// are waited for, and the store files are closed (their writers write what is queued).
    void shutdown();
    /// The store files (the loader's).
    StoreFiles& stores() { return loader_->stores(); }
    /// The work it shares with the program's other hosts.
    QtLoader& loader() { return *loader_; }
    const std::shared_ptr<QtLoader>& shared_loader() const { return loader_; }

private:
    std::function<void()> redraw_;
    globe_device::HostListener* listener_ = nullptr;
    bool bad_request_missing_ = false;
    bool stopped_ = false; // shut down: no more frames
    std::shared_ptr<QtLoader> loader_;
    QElapsedTimer clock_;

    /// An image load's answer to the core.
    void image_answer(globe_device::RequestId request_id, const Loaded& loaded);
    /// Hand a drawn image to the core after the current frame (the seam is asynchronous).
    void deliver(globe_device::RequestId request_id, const QImage& image);
    /// Answer a call of the height layer on the GUI thread, after this one.
    void answer(globe_device::BytesCallback done, globe_device::BytesAnswer answer);
};

/// Write a downloaded tile to its cache file, through a temporary file. A cache that
/// cannot be written is not an error.
void save_tile(const QString& path, const QByteArray& data);

} // namespace mapglobe::qt
