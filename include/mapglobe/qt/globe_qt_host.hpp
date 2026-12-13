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

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/qt/globe_qt_store.hpp>

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class QNetworkAccessManager;
class QNetworkReply;
class QRunnable;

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

/// Owner: GlobeView. `redraw` asks the widget for a frame.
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

    /// Stop the downloads, wait for the decoding and the store reads, and close the store
    /// files: their writers write what is queued (before the scene goes away). The height
    /// layer's downloads under way fail, and its calls after it are answered failed.
    void shutdown();
    /// The store files this host reads and writes.
    StoreFiles& stores() { return stores_; }

Q_SIGNALS:
    /// From a pool thread: a decoded image (width 0: it failed).
    void image_done(qint64 request_id, int width, int height, QByteArray rgba, bool missing,
                    double retry_after);
    /// From a pool thread: a store file records that the server does not have the tile.
    void tile_recorded_missing(qint64 request_id);

private:
    std::function<void()> redraw_;
    globe_device::HostListener* listener_ = nullptr;
    bool bad_request_missing_ = false;
    bool stopped_ = false; // shut down: no more frames
    StoreFiles stores_; // before the pools: their jobs are done when they go away
    QThreadPool pool_;
    // The height layer's reads and decoding: not cleared by cancel_requests(), since each
    // of its calls must be answered
    QThreadPool work_pool_;
    QNetworkAccessManager* network_;
    struct Download {
        globe_device::RequestId request_id = 0;
        QString save_path;                           // fetch_image's cache file
        std::optional<globe_device::StoreTile> tile; // fetch_tile's, fetch_tile_bytes'
        globe_device::BytesCallback bytes_done;      // fetch_tile_bytes': its answer
    };
    std::map<QNetworkReply*, Download> replies_;
    QElapsedTimer clock_;

    void on_reply(QNetworkReply* reply);
    void on_image_done(qint64 request_id, int width, int height, const QByteArray& rgba,
                       bool missing, double retry_after);
    /// Hand a drawn image to the core after the current frame (the seam is asynchronous).
    void deliver(globe_device::RequestId request_id, const QImage& image);
    void decode(const QString& path, const QByteArray& data, globe_device::RequestId request_id,
                double max_size);
    /// On the pool, or between frames without threads.
    void run_job(QRunnable* job);
    /// On the height layer's pool, or between frames without threads.
    void run_work(std::function<void()> job);
    /// Answer a call of the height layer on the GUI thread.
    void answer(globe_device::BytesCallback done, globe_device::BytesAnswer answer);
    /// A download of fetch_tile_bytes has finished.
    void bytes_reply(QNetworkReply* reply, Download& download);
    QNetworkReply* get(const std::string& url, const std::string& user_agent);
};

/// Write a downloaded tile to its cache file, through a temporary file. A cache that
/// cannot be written is not an error.
void save_tile(const QString& path, const QByteArray& data);

} // namespace mapglobe::qt
