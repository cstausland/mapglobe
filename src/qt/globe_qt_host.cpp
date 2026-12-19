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
#include <QPointer>
#include <QPolygonF>
#include <QSaveFile>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <span>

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

/// An image decoded (a null one: none), scaled so that its longer side is max_size pixels
/// when max_size > 0. On a pool thread.
Loaded decoded(QImage image, double max_size) {
    Loaded out;
    if (image.isNull()) {
        return out;
    }
    if (max_size > 0.0) {
        // As a 2D map scales icons
        const double scale = max_size / std::max({image.width(), image.height(), 1});
        image = image.scaled(std::max(static_cast<int>(std::nearbyint(image.width() * scale)), 1),
                             std::max(static_cast<int>(std::nearbyint(image.height() * scale)), 1),
                             Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    const Rgba8Image rgba = image_to_rgba(image);
    out.width = rgba.width;
    out.height = rgba.height;
    out.rgba = to_bytes(rgba);
    return out;
}

QImage image_of(std::span<const std::uint8_t> bytes) {
    return QImage::fromData(QByteArrayView(reinterpret_cast<const char*>(bytes.data()),
                                           static_cast<qsizetype>(bytes.size())));
}

/// A store's tile, for merging loads.
std::string tile_key(const gd::StoreTile& tile) {
    return tile.store + "|" + std::to_string(tile.z) + "/" + std::to_string(tile.x) + "/" +
           std::to_string(tile.y);
}

/// The program's loader, while a QtHost has it.
std::weak_ptr<QtLoader>& program_loader() {
    static std::weak_ptr<QtLoader> loader;
    return loader;
}

/// What a height source is, for sharing a layer: its entry, its key and its packages.
std::string source_key(const globe_heights::HeightSource& source) {
    std::string key =
        source.tile_set.name + "\n" + source.tile_set.entry + "\n" + source.tile_set.api_key;
    for (const std::string& package : source.tile_set.packages) {
        key += "\n" + package;
    }
    return key;
}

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

// ----------------------------------------------------------------- QtLoader

std::shared_ptr<QtLoader> QtLoader::shared() {
    std::shared_ptr<QtLoader> loader = program_loader().lock();
    if (!loader || loader->stopped()) {
        loader = std::make_shared<QtLoader>();
        program_loader() = loader;
    }
    return loader;
}

QtLoader::QtLoader()
    : network_(new QNetworkAccessManager(this)),
      model_assets_(std::make_shared<globe_models::ModelAssets>()) {
    pool_.setMaxThreadCount(4);
    work_pool_.setMaxThreadCount(4);
    clock_.start();
    connect(network_, &QNetworkAccessManager::finished, this, &QtLoader::on_reply);
}

QtLoader::~QtLoader() {
    stop();
}

double QtLoader::now() {
    return static_cast<double>(clock_.nsecsElapsed()) * 1e-9;
}

double QtLoader::wall_time() {
    return static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
}

void QtLoader::attach(const void* client) {
    clients_.push_back(client);
}

void QtLoader::detach(const void* client) {
    const auto it = std::find(clients_.begin(), clients_.end(), client);
    if (it == clients_.end()) {
        return;
    }
    clients_.erase(it);
    if (clients_.empty()) {
        stop();
    }
}

void QtLoader::stop() {
    if (stopped_) {
        return;
    }
    stopped_ = true;
    // abort() can finish a reply at once: on_reply answers its waiters (a height layer's
    // calls, failed) and takes it out of replies_
    std::vector<QNetworkReply*> replies;
    for (const auto& [reply, key] : replies_) {
        replies.push_back(reply);
    }
    for (QNetworkReply* reply : replies) {
        reply->abort();
    }
    // The images' jobs not begun are dropped; the height layer's are each answered
    pool_.clear();
    pool_.waitForDone(2000);
    work_pool_.waitForDone(2000);
    stores_.close();
}

bool QtLoader::join(const std::string& key, Waiter waiter) {
    auto [it, fresh] = pending_.try_emplace(key);
    if (fresh) {
        it->second.serial = next_serial_++;
    }
    it->second.waiters.push_back(std::move(waiter));
    return fresh;
}

void QtLoader::finish(const std::string& key, long long serial, const Loaded& loaded) {
    const auto it = pending_.find(key);
    if (it == pending_.end() || it->second.serial != serial) {
        return; // dropped (nobody waited any more), and perhaps asked for again since
    }
    const std::vector<Waiter> waiters = std::move(it->second.waiters);
    pending_.erase(it);
    for (const Waiter& waiter : waiters) {
        waiter.done(loaded);
    }
}

void QtLoader::run_job(const std::string& key, std::function<Loaded()> job, bool work_pool) {
    Pending& pending = pending_.at(key);
    const long long serial = pending.serial;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    pending.cancelled = cancelled;
    std::function<void()> task = [this, key, serial, cancelled, job = std::move(job)]() {
        if (cancelled->load()) {
            return;
        }
        Loaded loaded = job();
        QMetaObject::invokeMethod(
            this,
            [this, key, serial, loaded = std::move(loaded)]() { finish(key, serial, loaded); },
            Qt::QueuedConnection);
    };
#if QT_CONFIG(thread)
    (work_pool ? work_pool_ : pool_).start(std::move(task));
#else
    // No threads (Qt for WebAssembly, single-threaded): on this thread, between frames.
    Q_UNUSED(work_pool);
    QMetaObject::invokeMethod(this, std::move(task), Qt::QueuedConnection);
#endif
}

QNetworkReply* QtLoader::get(const std::string& url, const std::string& user_agent) {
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

void QtLoader::start_download(const std::string& key, const std::string& url,
                              const std::string& user_agent) {
    QNetworkReply* reply = get(url, user_agent);
    pending_.at(key).reply = reply;
    replies_[reply] = key;
    downloads_started_ += 1;
}

void QtLoader::on_reply(QNetworkReply* reply) {
    reply->deleteLater();
    const auto found = replies_.find(reply);
    if (found == replies_.end()) {
        return; // nobody waits for it any more
    }
    const std::string key = found->second;
    replies_.erase(found);
    const auto it = pending_.find(key);
    if (it == pending_.end() || it->second.reply != reply) {
        return;
    }
    Pending& pending = it->second;
    const long long serial = pending.serial;
    pending.reply = nullptr;
    Loaded loaded;
    if (reply->error() != QNetworkReply::NoError) {
        loaded.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        loaded.retry_after = retry_after_seconds(reply);
        loaded.error = reply->errorString().toStdString();
        if ((loaded.status == 404 || loaded.status == 410) && pending.tile) {
            stores_.not_found(*pending.tile); // not asked for for MISSING_DAYS
        }
        loaded.bytes.result = gd::BytesAnswer::Result::failed;
        loaded.bytes.error = loaded.error;
        finish(key, serial, loaded);
        return;
    }
    const QByteArray data = reply->readAll();
    if (!pending.save_path.isEmpty()) {
        save_tile(pending.save_path, data);
    }
    if (pending.tile) {
        keep_download(stores_, *pending.tile, reply, data);
    }
    if (!pending.decode) {
        loaded.bytes.result = gd::BytesAnswer::Result::bytes;
        loaded.bytes.data.assign(data.begin(), data.end());
        loaded.bytes.downloaded = true;
        finish(key, serial, loaded);
        return;
    }
    // Decoded once, on the pool, for all that wait
    run_job(key, [data]() { return decoded(QImage::fromData(data), 0.0); }, false);
}

void QtLoader::fetch_image(const void* client, const std::string& url,
                           const std::string& user_agent, const std::string& save_path, Done done) {
    if (stopped_) {
        return;
    }
    const std::string key = "image " + url + "\n" + save_path;
    if (join(key, {client, std::move(done), false})) {
        Pending& pending = pending_.at(key);
        pending.decode = true;
        pending.save_path = QString::fromStdString(save_path);
        start_download(key, url, user_agent);
    }
}

void QtLoader::fetch_tile(const void* client, const std::string& url, const std::string& user_agent,
                          const gd::StoreTile& tile, Done done) {
    if (stopped_) {
        return;
    }
    const std::string key = "tile " + url + "\n" + tile.store;
    if (join(key, {client, std::move(done), false})) {
        Pending& pending = pending_.at(key);
        pending.decode = true;
        pending.tile = tile;
        start_download(key, url, user_agent);
    }
}

void QtLoader::read_tile(const void* client, const gd::StoreTile& tile, Done done) {
    if (stopped_) {
        return;
    }
    const std::string key = "read " + tile_key(tile);
    if (join(key, {client, std::move(done), false})) {
        run_job(
            key,
            [this, tile]() {
                Loaded loaded;
                const StoreFiles::Answer answer = stores_.read(tile);
                switch (answer.found) {
                case st::Found::tile:
                    // A tile that does not decode fails without being missing: the core
                    // looks for it in the next source all the same.
                    loaded = decoded(image_of(answer.data), 0.0);
                    break;
                case st::Found::missing:
                    loaded.recorded_missing = true;
                    break;
                case st::Found::absent:
                case st::Found::expired:
                    loaded.file_missing = true;
                    break;
                }
                return loaded;
            },
            false);
    }
}

void QtLoader::read_image(const void* client, const std::string& path, double max_size, Done done) {
    if (stopped_) {
        return;
    }
    const std::string key = "file " + path + "\n" + std::to_string(max_size);
    if (join(key, {client, std::move(done), false})) {
        run_job(
            key,
            [path = QString::fromStdString(path), max_size]() {
                Loaded loaded = decoded(QImage(path), max_size);
                loaded.file_missing = loaded.width == 0 && !QFile::exists(path);
                return loaded;
            },
            false);
    }
}

void QtLoader::decode(const void* client, QByteArray bytes, double max_size, Done done) {
    if (stopped_) {
        return;
    }
    const std::string key = "decode " + std::to_string(next_serial_);
    join(key, {client, std::move(done), false});
    run_job(
        key,
        [bytes = std::move(bytes), max_size]() {
            return decoded(QImage::fromData(bytes), max_size);
        },
        false);
}

void QtLoader::fetch_bytes(const void* client, const std::string& url,
                           const std::string& user_agent, const gd::StoreTile& tile, Done done) {
    if (stopped_) {
        Loaded failed;
        failed.bytes.result = gd::BytesAnswer::Result::failed;
        failed.bytes.error = "the view has shut down";
        post([done = std::move(done), failed] { done(failed); });
        return;
    }
    const std::string key = "bytes " + url + "\n" + tile.store;
    if (join(key, {client, std::move(done), true})) {
        pending_.at(key).tile = tile;
        start_download(key, url, user_agent);
    }
}

void QtLoader::read_tile_bytes(const void* client, const gd::StoreTile& tile, Done done) {
    const std::string key = "read bytes " + tile_key(tile);
    if (join(key, {client, std::move(done), true})) {
        run_job(
            key,
            [this, tile]() {
                Loaded loaded;
                StoreFiles::Answer read = stores_.read(tile);
                switch (read.found) {
                case st::Found::tile:
                    loaded.bytes.result = gd::BytesAnswer::Result::bytes;
                    loaded.bytes.data = std::move(read.data);
                    loaded.bytes.coverage = read.coverage;
                    break;
                case st::Found::missing:
                    loaded.bytes.result = gd::BytesAnswer::Result::no_data;
                    break;
                case st::Found::absent:
                case st::Found::expired:
                    break; // absent: look further
                }
                return loaded;
            },
            true);
    }
}

void QtLoader::read_file_bytes(const void* client, const std::string& path, Done done) {
    const std::string key = "file bytes " + path;
    if (join(key, {client, std::move(done), true})) {
        run_job(
            key,
            [path]() {
                Loaded loaded;
                QFile file(QString::fromStdString(path));
                if (file.open(QIODevice::ReadOnly)) {
                    const QByteArray bytes = file.readAll();
                    loaded.bytes.result = gd::BytesAnswer::Result::bytes;
                    loaded.bytes.data.assign(bytes.begin(), bytes.end());
                }
                return loaded;
            },
            true);
    }
}

void QtLoader::cancel(const void* client, bool fail_bytes) {
    std::vector<Done> failed;
    std::vector<QNetworkReply*> aborted;
    for (auto it = pending_.begin(); it != pending_.end();) {
        Pending& pending = it->second;
        std::erase_if(pending.waiters, [&](Waiter& waiter) {
            if (waiter.client != client) {
                return false;
            }
            if (waiter.bytes && fail_bytes) {
                failed.push_back(std::move(waiter.done));
            }
            return true;
        });
        if (!pending.waiters.empty()) {
            ++it;
            continue;
        }
        // Nobody waits for it: it stops, and a new ask starts it again
        if (pending.cancelled) {
            *pending.cancelled = true;
        }
        if (pending.reply) {
            replies_.erase(pending.reply);
            aborted.push_back(pending.reply);
        }
        it = pending_.erase(it);
    }
    for (QNetworkReply* reply : aborted) {
        reply->abort(); // finished at once or later: on_reply finds it in no load
    }
    Loaded answer;
    answer.bytes.result = gd::BytesAnswer::Result::failed;
    answer.bytes.error = "the view has shut down";
    for (Done& done : failed) {
        post([done = std::move(done), answer] { done(answer); });
    }
}

std::shared_ptr<globe_heights::Heights>
QtLoader::height_layer(const std::vector<globe_heights::HeightSource>& sources,
                       const std::string& root, std::shared_ptr<const globe_geoid::Geoid> geoid) {
    std::string key = root;
    bool shared = true;
    for (const globe_heights::HeightSource& source : sources) {
        shared = shared && !source.tile_set.entry.empty();
        key += "\n\n" + source_key(source);
    }
    if (shared) {
        if (auto layer = height_layers_[key].lock()) {
            if (!layer->has_geoid() && geoid) {
                layer->set_geoid(std::move(geoid));
            }
            return layer;
        }
    }
    // It keeps the loader, whose Host it uses, while it lives
    std::shared_ptr<globe_heights::Heights> layer(
        new globe_heights::Heights(*this, sources, root, std::move(geoid)),
        [keep = weak_from_this().lock()](globe_heights::Heights* h) { delete h; });
    if (shared) {
        std::erase_if(height_layers_, [](const auto& entry) { return entry.second.expired(); });
        height_layers_[key] = layer;
    }
    return layer;
}

// Host (for height layers made over the loader: their calls are answered, never dropped)

void QtLoader::post(std::function<void()> task) {
    // Queued to this object's thread, from any thread; dropped if the loader goes first
    QMetaObject::invokeMethod(this, std::move(task), Qt::QueuedConnection);
}

void QtLoader::work(std::function<void()> job, std::function<void()> done) {
    std::function<void()> task = [this, job = std::move(job), done = std::move(done)]() mutable {
        job();
        post(std::move(done));
    };
#if QT_CONFIG(thread)
    work_pool_.start(std::move(task));
#else
    post(std::move(task)); // between frames
#endif
}

bool QtLoader::can_download() const {
    return !stopped_;
}

void QtLoader::read_tile_bytes(const gd::StoreTile& tile, gd::BytesCallback done) {
    read_tile_bytes(this, tile,
                    [done = std::move(done)](const Loaded& loaded) { done(loaded.bytes); });
}

void QtLoader::read_file_bytes(const std::string& path, gd::BytesCallback done) {
    read_file_bytes(this, path,
                    [done = std::move(done)](const Loaded& loaded) { done(loaded.bytes); });
}

void QtLoader::fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                                const gd::StoreTile& tile, gd::BytesCallback done) {
    if (QThread::currentThread() != thread()) {
        // The network lives on the GUI thread
        post([this, url, user_agent, tile, done = std::move(done)]() mutable {
            fetch_tile_bytes(url, user_agent, tile, std::move(done));
        });
        return;
    }
    fetch_bytes(this, url, user_agent, tile, [done = std::move(done)](const Loaded& loaded) {
        gd::BytesAnswer answer = loaded.bytes;
        if (answer.result == gd::BytesAnswer::Result::failed &&
            (loaded.status == 404 || loaded.status == 410)) {
            answer.result = gd::BytesAnswer::Result::no_data;
            answer.error.clear();
        }
        done(std::move(answer));
    });
}

// ----------------------------------------------------------------- QtHost

QtHost::QtHost(std::function<void()> redraw)
    : redraw_(std::move(redraw)), loader_(QtLoader::shared()) {
    clock_.start();
    loader_->attach(this);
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

void QtHost::image_answer(gd::RequestId request_id, const Loaded& loaded) {
    if (!listener_) {
        return;
    }
    if (loaded.width > 0) {
        listener_->image_ready(request_id, loaded.width, loaded.height,
                               std::span<const std::uint8_t>(
                                   reinterpret_cast<const std::uint8_t*>(loaded.rgba.constData()),
                                   static_cast<std::size_t>(loaded.rgba.size())));
    } else if (loaded.recorded_missing) {
        listener_->tile_missing(request_id);
    } else {
        const bool missing = loaded.file_missing || loaded.status == 404 || loaded.status == 410 ||
                             (loaded.status == 400 && bad_request_missing_);
        listener_->image_failed(request_id, missing, loaded.retry_after);
    }
}

void QtHost::read_image(const std::string& path, gd::RequestId request_id, double max_size) {
    loader_->read_image(this, path, max_size, [this, request_id](const Loaded& loaded) {
        image_answer(request_id, loaded);
    });
}

bool QtHost::decode_image(std::vector<std::uint8_t> bytes, gd::RequestId request_id,
                          double max_size) {
    loader_->decode(this,
                    QByteArray(reinterpret_cast<const char*>(bytes.data()),
                               static_cast<qsizetype>(bytes.size())),
                    max_size,
                    [this, request_id](const Loaded& loaded) { image_answer(request_id, loaded); });
    return true;
}

void QtHost::fetch_image(const std::string& url, const std::string& user_agent,
                         const std::string& save_path, gd::RequestId request_id) {
    loader_->fetch_image(
        this, url, user_agent, save_path,
        [this, request_id](const Loaded& loaded) { image_answer(request_id, loaded); });
}

void QtHost::read_tile(const gd::StoreTile& tile, gd::RequestId request_id) {
    loader_->read_tile(
        this, tile, [this, request_id](const Loaded& loaded) { image_answer(request_id, loaded); });
}

void QtHost::fetch_tile(const std::string& url, const std::string& user_agent,
                        const gd::StoreTile& tile, gd::RequestId request_id) {
    loader_->fetch_tile(this, url, user_agent, tile, [this, request_id](const Loaded& loaded) {
        image_answer(request_id, loaded);
    });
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
    loader_->cancel(this, false);
}

void QtHost::shutdown() {
    if (stopped_) {
        return;
    }
    stopped_ = true;
    loader_->cancel(this, true);
    loader_->detach(this);
}

// ----------------------------------------------------------------- the height layer's

void QtHost::post(std::function<void()> task) {
    // Queued to this object's thread, from any thread; dropped if the host goes first
    QMetaObject::invokeMethod(this, std::move(task), Qt::QueuedConnection);
}

void QtHost::work(std::function<void()> job, std::function<void()> done) {
    // On the loader's pool, then done here (dropped if the host goes first)
    QPointer<QtHost> self(this);
    loader_->work(std::move(job), [self, done = std::move(done)]() mutable {
        if (self) {
            done();
        }
    });
}

bool QtHost::can_download() const {
    return !stopped_ && loader_->can_download();
}

void QtHost::answer(gd::BytesCallback done, gd::BytesAnswer answer) {
    post([done = std::move(done), answer = std::move(answer)]() mutable {
        done(std::move(answer));
    });
}

void QtHost::read_tile_bytes(const gd::StoreTile& tile, gd::BytesCallback done) {
    if (stopped_) {
        gd::BytesAnswer failed;
        failed.result = gd::BytesAnswer::Result::failed;
        failed.error = "the view has shut down";
        answer(std::move(done), std::move(failed));
        return;
    }
    loader_->read_tile_bytes(
        this, tile, [done = std::move(done)](const Loaded& loaded) { done(loaded.bytes); });
}

void QtHost::read_file_bytes(const std::string& path, gd::BytesCallback done) {
    if (stopped_) {
        gd::BytesAnswer failed;
        failed.result = gd::BytesAnswer::Result::failed;
        failed.error = "the view has shut down";
        answer(std::move(done), std::move(failed));
        return;
    }
    loader_->read_file_bytes(
        this, path, [done = std::move(done)](const Loaded& loaded) { done(loaded.bytes); });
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
    loader_->fetch_bytes(this, url, user_agent, tile,
                         [this, done = std::move(done)](const Loaded& loaded) {
                             gd::BytesAnswer answer = loaded.bytes;
                             if (answer.result == gd::BytesAnswer::Result::failed) {
                                 if (loaded.status == 404 || loaded.status == 410 ||
                                     (loaded.status == 400 && bad_request_missing_)) {
                                     answer.result = gd::BytesAnswer::Result::no_data;
                                     answer.error.clear();
                                 }
                             }
                             // Later than the call already (a reply): at once
                             done(std::move(answer));
                         });
}

} // namespace mapglobe::qt
