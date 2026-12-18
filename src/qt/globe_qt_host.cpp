#include <mapglobe/qt/globe_qt_host.hpp>

#include <mapglobe/core/globe_tile_store.hpp>

#include <QBrush>
#include <QByteArrayView>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QRunnable>
#include <QSaveFile>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace mapglobe::qt {

namespace gd = globe_device;
namespace st = tile_store;

namespace {

QColor rgba_colour(const gd::Rgba& c) {
    return QColor::fromRgbF(static_cast<float>(c[0]), static_cast<float>(c[1]),
                            static_cast<float>(c[2]), static_cast<float>(c[3]));
}

QByteArray to_bytes(const Rgba8Image& image) {
    return QByteArray(reinterpret_cast<const char*>(image.rgba.data()),
                      static_cast<qsizetype>(image.rgba.size()));
}

/// Retry-After in seconds (only the delay form is understood), or 0.
double retry_after_seconds(QNetworkReply* reply) {
    bool ok = false;
    const double value =
        QString::fromLatin1(reply->rawHeader("Retry-After")).trimmed().toDouble(&ok);
    return ok ? std::max(0.0, value) : 0.0;
}

/// On a pool thread: hand a decoded image to the core (a null one: it failed), scaled so
/// that its longer side is max_size pixels when max_size > 0.
void emit_image(QtHost* host, gd::RequestId request_id, QImage image, bool missing,
                double max_size) {
    if (image.isNull()) {
        Q_EMIT host->image_done(request_id, 0, 0, QByteArray(), missing, 0.0);
        return;
    }
    if (max_size > 0.0) {
        // As a 2D map scales icons
        const double scale = max_size / std::max({image.width(), image.height(), 1});
        image = image.scaled(std::max(static_cast<int>(std::nearbyint(image.width() * scale)), 1),
                             std::max(static_cast<int>(std::nearbyint(image.height() * scale)), 1),
                             Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    const Rgba8Image rgba = image_to_rgba(image);
    Q_EMIT host->image_done(request_id, rgba.width, rgba.height, to_bytes(rgba), false, 0.0);
}

/// Runs on a pool thread: decode one image from a file (path) or from bytes.
class ImageJob : public QRunnable {
public:
    ImageJob(QString path, QByteArray data, gd::RequestId request_id, QtHost* host, double max_size)
        : path_(std::move(path)), data_(std::move(data)), request_id_(request_id), host_(host),
          max_size_(max_size) {}

    void run() override {
        if (!path_.isEmpty()) {
            emit_image(host_, request_id_, QImage(path_), !QFile::exists(path_), max_size_);
        } else {
            emit_image(host_, request_id_, QImage::fromData(data_), false, max_size_);
        }
    }

private:
    QString path_;
    QByteArray data_;
    gd::RequestId request_id_;
    QtHost* host_;
    double max_size_;
};

/// Runs on a pool thread: read a tile from a store file and decode it.
class StoreJob : public QRunnable {
public:
    StoreJob(gd::StoreTile tile, gd::RequestId request_id, QtHost* host)
        : tile_(std::move(tile)), request_id_(request_id), host_(host) {}

    void run() override {
        const StoreFiles::Answer answer = host_->stores().read(tile_);
        switch (answer.found) {
        case st::Found::tile:
            // A tile that does not decode fails without being missing: the core looks for
            // it in the next source all the same.
            emit_image(host_, request_id_,
                       QImage::fromData(QByteArrayView(
                           reinterpret_cast<const char*>(answer.data.data()),
                           static_cast<qsizetype>(answer.data.size()))),
                       false, 0.0);
            return;
        case st::Found::missing:
            Q_EMIT host_->tile_recorded_missing(request_id_);
            return;
        case st::Found::absent:
        case st::Found::expired:
            Q_EMIT host_->image_done(request_id_, 0, 0, QByteArray(), true, 0.0);
            return;
        }
    }

private:
    gd::StoreTile tile_;
    gd::RequestId request_id_;
    QtHost* host_;
};

/// A downloaded tile into its store file, with its time and the server's ETag and Expires.
/// Bytes that are not an image (an error page) are not kept.
void keep_download(StoreFiles& stores, const gd::StoreTile& tile, QNetworkReply* reply,
                   const QByteArray& data) {
    if (tile.store.empty()) {
        return;
    }
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(data.constData()),
                                              static_cast<std::size_t>(data.size()));
    if (st::image_type(bytes).empty()) {
        return;
    }
    const std::int64_t now = unix_now();
    st::TileWrite write;
    write.key = {tile.z, tile.x, tile.y};
    write.data.assign(bytes.begin(), bytes.end());
    write.downloaded = now;
    const QByteArray etag = reply->rawHeader("ETag");
    if (!etag.isEmpty()) {
        write.etag = etag.toStdString();
    }
    write.expires = st::expires_from(reply->rawHeader("Cache-Control").toStdString(),
                                     reply->rawHeader("Expires").toStdString(), now);
    stores.downloaded(tile, std::move(write));
}

} // namespace

Rgba8Image image_to_rgba(const QImage& source) {
    const QImage image = source.convertToFormat(QImage::Format_RGBA8888);
    Rgba8Image out;
    out.width = image.width();
    out.height = image.height();
    const std::size_t row = static_cast<std::size_t>(out.width) * 4;
    out.rgba.resize(row * static_cast<std::size_t>(out.height));
    for (int y = 0; y < out.height; ++y) {
        std::memcpy(out.rgba.data() + row * static_cast<std::size_t>(y), image.constScanLine(y),
                    row);
    }
    return out;
}

std::optional<std::vector<std::array<double, 2>>> symbol_polygon(const std::string& name,
                                                                 double r) {
    using Points = std::vector<std::array<double, 2>>;
    if (name == "square") {
        return Points{{-r, -r}, {r, -r}, {r, r}, {-r, r}};
    }
    if (name == "triangle") {
        return Points{{0.0, -r}, {r, r * 0.8}, {-r, r * 0.8}};
    }
    if (name == "diamond") {
        return Points{{0.0, -r}, {r, 0.0}, {0.0, r}, {-r, 0.0}};
    }
    if (name == "cross" || name == "x") {
        const double a = std::max(r * 0.4, 1.0) * 0.5; // bars a fifth of the size wide
        Points points = {{-a, -r}, {a, -r}, {a, -a}, {r, -a}, {r, a},   {a, a},
                         {a, r},   {-a, r}, {-a, a}, {-r, a}, {-r, -a}, {-a, -a}};
        if (name == "x") {
            const double c = std::cos(45.0 * std::numbers::pi / 180.0);
            for (auto& [x, y] : points) {
                const double px = x;
                const double py = y;
                x = px * c - py * c;
                y = px * c + py * c;
            }
        }
        return points;
    }
    if (name == "star") {
        Points points;
        for (int k = 0; k < 10; ++k) {
            const double radius = k % 2 == 0 ? r : r * 0.45;
            const double angle = (-90.0 + 36.0 * k) * std::numbers::pi / 180.0;
            points.push_back({radius * std::cos(angle), radius * std::sin(angle)});
        }
        return points;
    }
    return std::nullopt;
}

QImage paint_symbol(const std::string& name, double size, const gd::Rgba& fill,
                    const gd::Rgba& outline, double outline_width) {
    const double margin = outline_width * 0.5 + 1.0;
    const int side = std::max(1, static_cast<int>(std::ceil(size + 2.0 * margin)));
    QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(side * 0.5, side * 0.5);
    if (outline_width > 0.0 && outline[3] > 0.0) {
        painter.setPen(QPen(rgba_colour(outline), outline_width));
    } else {
        painter.setPen(Qt::NoPen);
    }
    painter.setBrush(QBrush(rgba_colour(fill)));
    const auto polygon = symbol_polygon(name, size * 0.5);
    if (!polygon) {
        painter.drawEllipse(QPointF(0.0, 0.0), size * 0.5, size * 0.5);
    } else {
        QPolygonF shape;
        for (const auto& [x, y] : *polygon) {
            shape << QPointF(x, y);
        }
        painter.drawPolygon(shape);
    }
    painter.end();
    return image;
}

QImage paint_label(const std::string& text, double font_size, const gd::Rgba& colour,
                   const gd::Rgba& background, double padding) {
    QFont font;
    font.setPixelSize(std::max(1, static_cast<int>(std::nearbyint(font_size))));
    const QFontMetricsF metrics(font);
    const QStringList lines = QString::fromStdString(text).split(QLatin1Char('\n'));
    double width = 0.0;
    for (const QString& line : lines) {
        width = std::max(width, metrics.horizontalAdvance(line));
    }
    const double height = metrics.height() * lines.size();
    QImage image(std::max(1, static_cast<int>(std::ceil(width + 2.0 * padding))),
                 std::max(1, static_cast<int>(std::ceil(height + 2.0 * padding))),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    if (background[3] > 0.0) {
        painter.fillRect(QRectF(0.0, 0.0, image.width(), image.height()), rgba_colour(background));
    }
    painter.setFont(font);
    painter.setPen(rgba_colour(colour));
    for (qsizetype k = 0; k < lines.size(); ++k) {
        painter.drawText(QPointF(padding, padding + metrics.ascent() +
                                              static_cast<double>(k) * metrics.height()),
                         lines[k]);
    }
    painter.end();
    return image;
}

void save_tile(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path); // written to a temporary file, then renamed
    if (file.open(QIODevice::WriteOnly)) {
        file.write(data);
        file.commit();
    }
}

// ----------------------------------------------------------------- QtHost

QtHost::QtHost(std::function<void()> redraw)
    : redraw_(std::move(redraw)), network_(new QNetworkAccessManager(this)) {
    pool_.setMaxThreadCount(4);
    work_pool_.setMaxThreadCount(4);
    clock_.start();
    connect(network_, &QNetworkAccessManager::finished, this, &QtHost::on_reply);
    // Queued even without threads (WebAssembly): the core hears of images between frames.
    connect(this, &QtHost::image_done, this, &QtHost::on_image_done, Qt::QueuedConnection);
    connect(
        this, &QtHost::tile_recorded_missing, this,
        [this](qint64 request_id) {
            if (listener_) {
                listener_->tile_missing(request_id);
            }
        },
        Qt::QueuedConnection);
}

QtHost::~QtHost() {
    shutdown();
}

void QtHost::request_redraw() {
    if (redraw_) {
        redraw_();
    }
}

void QtHost::request_redraw_after(double seconds) {
    // A timer for each call: one shared timer could put off an earlier retry. 100 ms on
    // top, so that the frame comes after retry_at. Gone with the host; none after shutdown.
    const double ms = std::min(std::ceil(std::max(0.0, seconds) * 1000.0), 3600.0 * 1000.0);
    QTimer::singleShot(static_cast<int>(ms) + 100, this, [this] {
        if (!stopped_) {
            request_redraw();
        }
    });
}

double QtHost::now() {
    return static_cast<double>(clock_.nsecsElapsed()) * 1e-9;
}

double QtHost::wall_time() {
    return static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
}

void QtHost::run_job(QRunnable* job) {
#if QT_CONFIG(thread)
    pool_.start(job);
#else
    // No threads (Qt for WebAssembly, single-threaded): on this thread, between frames.
    QMetaObject::invokeMethod(
        this,
        [job]() {
            job->run();
            delete job;
        },
        Qt::QueuedConnection);
#endif
}

void QtHost::decode(const QString& path, const QByteArray& data, gd::RequestId request_id,
                    double max_size) {
    run_job(new ImageJob(path, data, request_id, this, max_size));
}

void QtHost::read_image(const std::string& path, gd::RequestId request_id, double max_size) {
    decode(QString::fromStdString(path), QByteArray(), request_id, max_size);
}

bool QtHost::decode_image(std::vector<std::uint8_t> bytes, gd::RequestId request_id,
                          double max_size) {
    decode(QString(),
           QByteArray(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<qsizetype>(bytes.size())),
           request_id, max_size);
    return true;
}

void QtHost::read_tile(const gd::StoreTile& tile, gd::RequestId request_id) {
    run_job(new StoreJob(tile, request_id, this));
}

QNetworkReply* QtHost::get(const std::string& url, const std::string& user_agent) {
    QNetworkRequest request(QUrl(QString::fromStdString(url)));
#ifdef Q_OS_WASM
    // The browser sends its own User-Agent, and refuses (with an error) a page's
    Q_UNUSED(user_agent);
#else
    request.setHeader(QNetworkRequest::UserAgentHeader, QString::fromStdString(user_agent));
    // HTTP/1.1: to a server with IPv4 and IPv6 addresses, Qt connects over both, IPv4
    // 300 ms after IPv6, and keeps the first that answers. Over HTTP/2 it tries them one at
    // a time, 30 s each, so a server whose IPv6 address does not answer gives no tile before
    // the timeout below. The one shared connection HTTP/2 offers matters little for tiles.
    // (The browser downloads with connections of its own.)
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
#endif
    request.setTransferTimeout(20000);
    return network_->get(request);
}

void QtHost::fetch_image(const std::string& url, const std::string& user_agent,
                         const std::string& save_path, gd::RequestId request_id) {
    replies_[get(url, user_agent)] = {request_id, QString::fromStdString(save_path), std::nullopt};
}

void QtHost::fetch_tile(const std::string& url, const std::string& user_agent,
                        const gd::StoreTile& tile, gd::RequestId request_id) {
    replies_[get(url, user_agent)] = {request_id, QString(), tile};
}

void QtHost::on_reply(QNetworkReply* reply) {
    const auto it = replies_.find(reply);
    reply->deleteLater();
    if (it == replies_.end()) {
        return;
    }
    Download download = std::move(it->second);
    replies_.erase(it);
    if (download.bytes_done) {
        bytes_reply(reply, download);
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool recorded = status == 404 || status == 410;
        const bool missing = recorded || (status == 400 && bad_request_missing_);
        if (recorded && download.tile) {
            stores_.not_found(*download.tile); // not asked for for MISSING_DAYS
        }
        if (listener_) {
            listener_->image_failed(download.request_id, missing, retry_after_seconds(reply));
        }
        return;
    }
    const QByteArray data = reply->readAll();
    if (!download.save_path.isEmpty()) {
        save_tile(download.save_path, data);
    }
    if (download.tile) {
        keep_download(stores_, *download.tile, reply, data);
    }
    decode(QString(), data, download.request_id, 0.0);
}

void QtHost::draw_symbol(gd::RequestId request_id, const std::string& name, double size,
                         const gd::Rgba& fill, const gd::Rgba& outline, double outline_width) {
    deliver(request_id, paint_symbol(name, size, fill, outline, outline_width));
}

void QtHost::draw_label(gd::RequestId request_id, const std::string& text, double font_size,
                        const gd::Rgba& colour, const gd::Rgba& background, double padding) {
    deliver(request_id, paint_label(text, font_size, colour, background, padding));
}

void QtHost::deliver(gd::RequestId request_id, const QImage& image) {
    const Rgba8Image rgba = image_to_rgba(image);
    QMetaObject::invokeMethod(
        this,
        [this, request_id, rgba]() {
            if (listener_) {
                listener_->image_ready(request_id, rgba.width, rgba.height, rgba.rgba);
            }
        },
        Qt::QueuedConnection);
}

void QtHost::cancel_requests() {
    pool_.clear();
    // abort() can finish the reply at once, and on_reply takes it out of replies_.
    std::vector<QNetworkReply*> replies;
    for (const auto& [reply, entry] : replies_) {
        replies.push_back(reply);
    }
    for (QNetworkReply* reply : replies) {
        reply->abort();
    }
}

void QtHost::on_image_done(qint64 request_id, int width, int height, const QByteArray& rgba,
                           bool missing, double retry_after) {
    if (!listener_) {
        return;
    }
    if (width <= 0) {
        listener_->image_failed(request_id, missing, retry_after);
    } else {
        listener_->image_ready(
            request_id, width, height,
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(rgba.constData()),
                                          static_cast<std::size_t>(rgba.size())));
    }
}

void QtHost::shutdown() {
    stopped_ = true;
    cancel_requests();
    pool_.waitForDone(2000);
    work_pool_.waitForDone(2000);
    stores_.close();
}

// ----------------------------------------------------------------- the height layer's

void QtHost::post(std::function<void()> task) {
    // Queued to this object's thread, from any thread; dropped if the host goes first
    QMetaObject::invokeMethod(this, std::move(task), Qt::QueuedConnection);
}

void QtHost::run_work(std::function<void()> job) {
#if QT_CONFIG(thread)
    work_pool_.start(std::move(job));
#else
    post(std::move(job)); // between frames
#endif
}

void QtHost::work(std::function<void()> job, std::function<void()> done) {
    run_work([this, job = std::move(job), done = std::move(done)]() mutable {
        job();
        post(std::move(done));
    });
}

bool QtHost::can_download() const {
    return !stopped_;
}

void QtHost::answer(gd::BytesCallback done, gd::BytesAnswer answer) {
    post([done = std::move(done), answer = std::move(answer)]() mutable {
        done(std::move(answer));
    });
}

void QtHost::read_tile_bytes(const gd::StoreTile& tile, gd::BytesCallback done) {
    run_work([this, tile, done = std::move(done)]() mutable {
        StoreFiles::Answer read = stores_.read(tile);
        gd::BytesAnswer answer;
        switch (read.found) {
        case st::Found::tile:
            answer.result = gd::BytesAnswer::Result::bytes;
            answer.data = std::move(read.data);
            answer.coverage = read.coverage;
            break;
        case st::Found::missing:
            answer.result = gd::BytesAnswer::Result::no_data;
            break;
        case st::Found::absent:
        case st::Found::expired:
            break; // absent: look further
        }
        this->answer(std::move(done), std::move(answer));
    });
}

void QtHost::read_file_bytes(const std::string& path, gd::BytesCallback done) {
    run_work([this, path, done = std::move(done)]() mutable {
        gd::BytesAnswer answer;
        QFile file(QString::fromStdString(path));
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = file.readAll();
            answer.result = gd::BytesAnswer::Result::bytes;
            answer.data.assign(bytes.begin(), bytes.end());
        }
        this->answer(std::move(done), std::move(answer));
    });
}

void QtHost::fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                              const gd::StoreTile& tile, gd::BytesCallback done) {
    if (QThread::currentThread() != thread()) {
        // The network lives on the GUI thread
        post([this, url, user_agent, tile, done = std::move(done)]() mutable {
            fetch_tile_bytes(url, user_agent, tile, std::move(done));
        });
        return;
    }
    if (stopped_) {
        gd::BytesAnswer failed;
        failed.result = gd::BytesAnswer::Result::failed;
        failed.error = "the view has shut down";
        answer(std::move(done), std::move(failed));
        return;
    }
    Download download;
    download.tile = tile;
    download.bytes_done = std::move(done);
    replies_[get(url, user_agent)] = std::move(download);
}

void QtHost::bytes_reply(QNetworkReply* reply, Download& download) {
    gd::BytesAnswer answer;
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404 || status == 410) {
            stores_.not_found(*download.tile); // not asked for for MISSING_DAYS
            answer.result = gd::BytesAnswer::Result::no_data;
        } else if (status == 400 && bad_request_missing_) {
            answer.result = gd::BytesAnswer::Result::no_data; // in memory only
        } else {
            answer.result = gd::BytesAnswer::Result::failed;
            answer.error = reply->errorString().toStdString();
        }
    } else {
        const QByteArray data = reply->readAll();
        keep_download(stores_, *download.tile, reply, data);
        answer.result = gd::BytesAnswer::Result::bytes;
        answer.data.assign(data.begin(), data.end());
        answer.downloaded = true;
    }
    // Later than the call already (a reply): at once
    download.bytes_done(std::move(answer));
}

} // namespace mapglobe::qt
