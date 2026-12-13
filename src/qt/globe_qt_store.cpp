#include <mapglobe/qt/globe_qt_store.hpp>

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <exception>
#include <iterator>
#include <set>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mapglobe::qt {

namespace gd = globe_device;
namespace gt = globe_tiles;
namespace st = tile_store;

namespace {

#if QT_CONFIG(thread)
constexpr bool THREADS = true;
#else
constexpr bool THREADS = false; // Qt for WebAssembly, single-threaded
#endif

QString qpath(const std::string& path) {
    return QString::fromStdString(path); // the store's paths are UTF-8
}

st::TileKey key_of(const gd::StoreTile& tile) {
    return {tile.z, tile.x, tile.y};
}

constexpr const char* NETWORK_NOTE = "on a network drive, where SQLite's file locks are not reliable: "
                                     "a cache is neither read nor written there, and downloaded "
                                     "tiles are kept in memory only";

std::int64_t limit_bytes(double cache_mb) {
    return std::llround(cache_mb * static_cast<double>(st::MEGABYTE));
}

} // namespace

TileFiles tile_files_of(const QString& tiles_dir) {
    if (tiles_dir.startsWith(QLatin1Char(':'))) {
        return TileFiles::folders; // in the program itself, in the browser too
    }
#ifdef Q_OS_WASM
    return TileFiles::packages; // docs/tile-store.md, section 1
#else
    return TileFiles::all;
#endif
}

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool on_network_drive(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
#ifdef Q_OS_WIN
    QString native = QDir::toNativeSeparators(absolute);
    if (native.startsWith(QLatin1String("\\\\?\\")) || native.startsWith(QLatin1String("\\\\.\\"))) {
        native = native.mid(4); // a long or device path: \\?\C:\... or \\?\UNC\server\...
        if (native.startsWith(QLatin1String("UNC\\"), Qt::CaseInsensitive)) {
            return true;
        }
    } else if (native.startsWith(QLatin1String("\\\\"))) {
        return true; // \\server\share
    }
    if (native.size() >= 2 && native[1] == QLatin1Char(':')) {
        const std::wstring root = native.left(2).toStdWString() + L"\\";
        return GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
    }
    return false;
#else
    QString existing = absolute;
    while (!QFileInfo::exists(existing)) {
        const QString parent = QFileInfo(existing).absolutePath();
        if (parent == existing) {
            return false;
        }
        existing = parent;
    }
    const QByteArray type = QStorageInfo(existing).fileSystemType().toLower();
    static const char* const NETWORK[] = {"nfs",   "nfs4",   "cifs",  "smb",  "smbfs",
                                          "smb2",  "smb3",   "afpfs", "ncpfs", "webdav",
                                          "davfs", "fuse.sshfs"};
    return std::any_of(std::begin(NETWORK), std::end(NETWORK),
                       [&](const char* name) { return type == name; });
#endif
}

// ----------------------------------------------------------------- StoreWriter

StoreWriter::StoreWriter(std::string path, gt::TileSet tile_set, Clock clock)
    : path_(std::move(path)), tile_set_(std::move(tile_set)), clock_(std::move(clock)) {
    if constexpr (THREADS) {
        thread_ = std::thread(&StoreWriter::run, this);
    }
}

StoreWriter::~StoreWriter() {
    stop();
}

void StoreWriter::queued(std::unique_lock<std::mutex>& lock) {
    const std::size_t size = queued_.size();
    if (size == 1) {
        first_ = std::chrono::steady_clock::now();
    }
    if constexpr (THREADS) {
        if (size == 1 || size >= static_cast<std::size_t>(st::BATCH_ITEMS)) {
            wake_.notify_all();
        }
    } else if (size >= static_cast<std::size_t>(st::BATCH_ITEMS)) {
        st::Batch batch = std::exchange(queued_, {});
        lock.unlock();
        write(batch);
    }
}

void StoreWriter::add_tile(st::TileWrite tile) {
    std::unique_lock lock(mutex_);
    if (stopping_) {
        return;
    }
    queued_.tiles.push_back(std::move(tile));
    queued(lock);
}

void StoreWriter::add_missing(const st::TileKey& key) {
    std::unique_lock lock(mutex_);
    if (stopping_) {
        return;
    }
    queued_.missing.push_back(key);
    queued(lock);
}

void StoreWriter::add_use(const st::TileKey& key) {
    std::unique_lock lock(mutex_);
    if (stopping_) {
        return;
    }
    queued_.used.push_back(key);
    queued(lock);
}

void StoreWriter::flush() {
    std::unique_lock lock(mutex_);
    if (!thread_.joinable()) {
        st::Batch batch = std::exchange(queued_, {});
        lock.unlock();
        write(batch);
        return;
    }
    const std::uint64_t ticket = ++flush_asked_;
    wake_.notify_all();
    wake_.wait(lock, [&] { return flush_done_ >= ticket || finished_; });
}

void StoreWriter::stop() {
    {
        std::unique_lock lock(mutex_);
        if (stopped_) {
            return;
        }
        stopping_ = true;
        stopped_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    } else {
        st::Batch batch = std::exchange(queued_, {});
        write(batch);
        store_.reset();
    }
}

std::string StoreWriter::note() const {
    std::lock_guard lock(mutex_);
    return note_;
}

void StoreWriter::run() {
    const auto batch_time = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(st::BATCH_SECONDS));
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [&] {
            return stopping_ || flush_asked_ > flush_done_ || !queued_.empty();
        });
        if (!stopping_ && flush_asked_ == flush_done_) {
            // gather: until the batch is full or its time is up
            wake_.wait_until(lock, first_ + batch_time, [&] {
                return stopping_ || flush_asked_ > flush_done_ ||
                       queued_.size() >= static_cast<std::size_t>(st::BATCH_ITEMS);
            });
        }
        const st::Batch batch = std::exchange(queued_, {});
        const std::uint64_t asked = flush_asked_;
        const bool stop = stopping_;
        lock.unlock();
        write(batch);
        lock.lock();
        flush_done_ = asked;
        wake_.notify_all();
        if (stop && queued_.empty()) {
            break;
        }
    }
    finished_ = true;
    wake_.notify_all();
    lock.unlock();
    store_.reset();
}

void StoreWriter::disable(const std::string& why) {
    disabled_ = true;
    store_.reset();
    {
        std::lock_guard lock(mutex_);
        note_ = why;
    }
    qWarning("MapGlobe: %s: %s", path_.c_str(), why.c_str());
}

bool StoreWriter::open(bool create, std::int64_t now) {
    if (on_network_drive(qpath(path_))) {
        disable(NETWORK_NOTE);
        return false;
    }
    try {
        const QFileInfo file(qpath(path_));
        if (file.isFile() && file.size() > 0) {
            return open_existing();
        }
        if (!create) {
            return false; // marks without a file: dropped
        }
        creating_ = true; // before the file is there: readers pass it by until it is made
        try {
            QDir().mkpath(file.absolutePath()); // a folder of its own (heights/) may be new
            store_.emplace(st::TileStore::create(path_, tile_set_, st::Kind::cache, now));
        } catch (const st::StoreExists&) {
            creating_ = false;
            return open_existing(); // made a moment ago, by another writer
        } catch (...) {
            creating_ = false;
            throw;
        }
        creating_ = false;
        purged_ = now;
        bytes_ = 0;
        return true;
    } catch (const std::exception& e) {
        disable(e.what());
        return false;
    }
}

bool StoreWriter::open_existing() {
    store_.emplace(st::TileStore::open(path_, false));
    if (store_->read_only()) {
        disable(store_->kind() == st::Kind::package
                    ? "an offline package: nothing is written to it"
                    : "made by a newer MapGlobe: nothing is written to it");
        return false;
    }
    if (!store_->update_entry(tile_set_)) {
        disable("its grid is not " + tile_set_.name + "'s: nothing is written to it");
        return false;
    }
    purged_ = 0; // expired tiles are deleted after the first batch
    bytes_ = store_->tile_bytes();
    return true;
}

void StoreWriter::keep_rules(std::int64_t now) {
    if (tile_set_.cache_days && now - purged_ >= st::DAY) {
        if (store_->purge(*tile_set_.cache_days, now) > 0) {
            bytes_ = store_->tile_bytes();
        }
        purged_ = now;
    }
    if (tile_set_.cache_mb && bytes_ > limit_bytes(*tile_set_.cache_mb)) {
        store_->trim(limit_bytes(*tile_set_.cache_mb));
        bytes_ = store_->tile_bytes();
    }
}

void StoreWriter::write(const st::Batch& batch) {
    if (disabled_ || batch.empty()) {
        return;
    }
    const std::int64_t now = clock_();
    if (!store_ && !open(!batch.tiles.empty(), now)) {
        return;
    }
    try {
        store_->write(batch, now);
        for (const st::TileWrite& tile : batch.tiles) {
            bytes_ += static_cast<std::int64_t>(tile.data.size());
        }
        keep_rules(now);
    } catch (const std::exception& e) {
        // A full disk, or another program holding the file longer than BUSY_TIMEOUT_MS:
        // the batch is lost, and the next one is tried.
        if (!write_failed_) {
            qWarning("MapGlobe: %s: %s", path_.c_str(), e.what());
        }
        write_failed_ = true;
    }
}

// ----------------------------------------------------------------- StoreFiles

namespace {

/// A file whose connections only read keeps the -wal and -shm files they made: a
/// read-write connection that is the last one to close checkpoints and removes them.
void tidy_wal(const std::string& path) {
    if (!QFileInfo::exists(qpath(path + "-wal")) || on_network_drive(qpath(path))) {
        return;
    }
    try {
        const st::TileStore store = st::TileStore::open(path, false);
    } catch (const std::exception&) {
        // another program has it open, or it is read-only: they stay until then
    }
}

} // namespace

struct StoreFiles::Reader {
    std::optional<st::TileStore> store;
    bool usable = false; // the grid is the tile set's
};

StoreFiles::StoreFiles(StoreWriter::Clock clock) : clock_(std::move(clock)) {}

StoreFiles::~StoreFiles() {
    close();
}

void StoreFiles::warn(const std::string& path, const std::string& why) {
    {
        std::lock_guard lock(mutex_);
        if (notes_[path] == why) {
            return;
        }
        notes_[path] = why;
    }
    qWarning("MapGlobe: %s: %s", path.c_str(), why.c_str());
}

std::shared_ptr<StoreWriter> StoreFiles::writer(const gd::StoreTile& tile) {
    std::lock_guard lock(mutex_);
    auto& slot = writers_[tile.store];
    if (!slot) {
        slot = std::make_shared<StoreWriter>(tile.store, gt::parse_tile_set(tile.name, tile.entry),
                                             clock_);
    }
    return slot;
}

StoreFiles::Answer StoreFiles::read(const gd::StoreTile& tile) {
    Answer answer;
    if (tile.store.empty()) {
        return answer;
    }
    std::unique_ptr<Reader> reader;
    {
        std::lock_guard lock(mutex_);
        auto& idle = idle_[tile.store];
        if (!idle.empty()) {
            reader = std::move(idle.back());
            idle.pop_back();
        }
    }
    if (!reader) {
        const QFileInfo file(qpath(tile.store));
        if (!file.isFile() || file.size() == 0) {
            // Looked for again next time: a writer may make it. An empty file is being
            // made (by another program, too): its tables come with the commit.
            return answer;
        }
        {
            std::lock_guard lock(mutex_);
            const auto writer = writers_.find(tile.store);
            if (writer != writers_.end() && writer->second->creating()) {
                return answer; // its tables are not there yet
            }
        }
        reader = std::make_unique<Reader>();
        try {
            reader->store.emplace(st::TileStore::open(tile.store, true));
            reader->usable =
                st::same_grid(reader->store->tile_set(), gt::parse_tile_set(tile.name, tile.entry));
        } catch (const std::exception& e) {
            warn(tile.store, e.what());
            return answer; // tried again next time (another program may have it locked)
        }
        if (!reader->usable) {
            warn(tile.store, "its grid is not " + tile.name + "'s: it is not read");
        } else if (reader->store->kind() == st::Kind::cache && on_network_drive(qpath(tile.store))) {
            // Packages there are read; a cache is not, as nothing may write it there
            reader->usable = false;
            warn(tile.store, NETWORK_NOTE);
        } else {
            std::lock_guard lock(mutex_);
            notes_.erase(tile.store); // read now: an earlier failure has passed
        }
    }
    if (reader->usable) {
        try {
            const std::int64_t now = clock_();
            st::ReadResult result = reader->store->read(key_of(tile), tile.cache_days, now);
            answer.found = result.found;
            answer.data = std::move(result.data);
            answer.coverage = result.coverage;
            if (result.found == st::Found::tile && reader->store->kind() == st::Kind::cache &&
                reader->store->mapglobe_file() && st::use_is_old(result.info.used, now)) {
                writer(tile)->add_use(key_of(tile));
            }
        } catch (const std::exception& e) {
            warn(tile.store, e.what());
            answer = Answer{};
            return answer; // the connection is dropped
        }
    }
    std::lock_guard lock(mutex_);
    idle_[tile.store].push_back(std::move(reader));
    return answer;
}

void StoreFiles::downloaded(const gd::StoreTile& tile, st::TileWrite write) {
    if (!tile.store.empty()) {
        writer(tile)->add_tile(std::move(write));
    }
}

void StoreFiles::not_found(const gd::StoreTile& tile) {
    if (!tile.store.empty()) {
        writer(tile)->add_missing(key_of(tile));
    }
}

void StoreFiles::flush() {
    std::vector<std::shared_ptr<StoreWriter>> writers;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [path, writer] : writers_) {
            writers.push_back(writer);
        }
    }
    for (const auto& writer : writers) {
        writer->flush();
    }
}

void StoreFiles::close() {
    std::map<std::string, std::vector<std::unique_ptr<Reader>>> idle;
    std::map<std::string, std::shared_ptr<StoreWriter>> writers;
    {
        std::lock_guard lock(mutex_);
        idle.swap(idle_);
        writers.swap(writers_);
    }
    std::set<std::string> paths;
    for (const auto& [path, readers] : idle) {
        paths.insert(path);
    }
    for (const auto& [path, writer] : writers) {
        paths.insert(path);
    }
    idle.clear(); // the readers first: the writers' connections are then the last ones
    for (auto& [path, writer] : writers) {
        writer->stop();
    }
    for (const std::string& path : paths) {
        tidy_wal(path); // files that were only read
    }
}

StoreFileInfo StoreFiles::info(const std::string& path) {
    StoreFileInfo out;
    out.path = path;
    const QString file = qpath(path);
    out.exists = QFileInfo::exists(file);
    {
        std::lock_guard lock(mutex_);
        const auto writer = writers_.find(path);
        if (writer != writers_.end()) {
            out.note = writer->second->note();
        }
        const auto note = notes_.find(path);
        if (out.note.empty() && note != notes_.end()) {
            out.note = note->second;
        }
    }
    if (!out.exists) {
        return out;
    }
    out.file_bytes = QFileInfo(file).size();
    const QFileInfo wal(file + QStringLiteral("-wal"));
    if (wal.exists()) {
        out.file_bytes += wal.size();
    }
    try {
        st::TileStore store = st::TileStore::open(path, true);
        out.kind = st::kind_text(store.kind());
        out.tiles = store.tile_count();
        out.tile_bytes = store.tile_bytes();
        out.missing = store.missing_count();
    } catch (const std::exception& e) {
        if (out.note.empty()) {
            out.note = e.what();
        }
    }
    return out;
}

} // namespace mapglobe::qt
