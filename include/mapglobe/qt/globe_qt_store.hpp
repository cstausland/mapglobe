// The tile store on Qt (docs/tile-store.md, section 5): connections for the reading threads,
// and a writer thread for each cache file. The rules (what is kept, and for how long) are
// the core's (globe_tile_store); this runs them.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <QString>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mapglobe::qt {

/// What a tiles folder's tiles are read from (docs/tile-store.md, sections 1 and 2).
enum class TileFiles {
    all,      ///< the desktop: the packages, the cache (downloads go there) and the folders
    folders,  ///< Qt resources: the folders only, no store files
    packages, ///< the browser: offline packages only (opened into memory); no folders, and
              ///< downloads are not kept
};

/// The kind for a tiles folder on this platform: the browser keeps packages only, and Qt
/// resources (":/...") hold folders.
TileFiles tile_files_of(const QString& tiles_dir);

/// Unix seconds now (the store's clock).
std::int64_t unix_now();

/// Whether a path is on a network drive, where SQLite's file locks are not reliable: a UNC
/// path or a drive Windows reports as remote on Windows, and an NFS or SMB mount elsewhere.
/// A path that does not exist yet is judged by the nearest folder above it that does.
bool on_network_drive(const QString& path);

/// What a store file holds, for a window that shows it.
struct StoreFileInfo {
    std::string path;
    bool exists = false;
    std::string kind;            // "cache" or "package"; "" when it cannot be read
    std::int64_t tiles = 0;
    std::int64_t tile_bytes = 0; // the sum of the tiles' lengths
    std::int64_t file_bytes = 0; // the file on disk, with its WAL
    std::int64_t missing = 0;    // recorded 404s and 410s
    std::string note;            // why it is not read or not written, or ""
};

/// One cache file's writer, on its own thread (docs/tile-store.md, section 5).
///
/// It writes what it is given in batches: a transaction when BATCH_ITEMS items are queued,
/// or BATCH_SECONDS after the first. It makes the file when the first tile comes; marks
/// (missing tiles, last uses) for a file that does not exist yet are dropped. When it opens
/// the file it updates the stored entry, deletes the expired tiles (again once a day) and
/// trims the file to its size limit (with a running count of the tiles' bytes). It writes
/// nothing to a package, to a file with another grid, or on a network drive: it warns once
/// and keeps a note of why. Without threads (Qt for WebAssembly) it writes on the caller's
/// thread when a batch is full, and on flush() and stop().
class StoreWriter {
public:
    using Clock = std::function<std::int64_t()>; // Unix seconds

    /// tile_set: the tile set the file is for (its entry, cache_days and cache_mb).
    StoreWriter(std::string path, globe_tiles::TileSet tile_set, Clock clock = unix_now);
    ~StoreWriter();
    StoreWriter(const StoreWriter&) = delete;
    StoreWriter& operator=(const StoreWriter&) = delete;

    const std::string& path() const { return path_; }
    void add_tile(tile_store::TileWrite tile);
    void add_missing(const tile_store::TileKey& key);
    void add_use(const tile_store::TileKey& key);
    /// Write what is queued now, and wait until it is written.
    void flush();
    /// Write what is queued, close the file (the last connection checkpoints its WAL) and
    /// end the thread. Later items are dropped.
    void stop();
    /// Why nothing is written to the file, or "".
    std::string note() const;
    /// The file is being made: it is there, but not complete yet.
    bool creating() const { return creating_; }

private:
    std::string path_;
    globe_tiles::TileSet tile_set_;
    Clock clock_;

    mutable std::mutex mutex_;
    std::condition_variable wake_; // the thread waits for items; flush() for the thread
    tile_store::Batch queued_;
    std::chrono::steady_clock::time_point first_; // when the first queued item came
    std::uint64_t flush_asked_ = 0;
    std::uint64_t flush_done_ = 0;
    bool stopping_ = false;
    bool stopped_ = false;
    bool finished_ = false; // the thread has ended
    std::string note_;
    std::atomic<bool> creating_{false};
    std::thread thread_;

    // the writing thread's own
    std::optional<tile_store::TileStore> store_;
    bool disabled_ = false;
    bool write_failed_ = false;
    std::int64_t bytes_ = 0;  // the tiles' bytes (more than that after replacing tiles)
    std::int64_t purged_ = 0; // when expired tiles were last deleted

    void queued(std::unique_lock<std::mutex>& lock);
    void run();
    void write(const tile_store::Batch& batch);
    bool open(bool create, std::int64_t now);
    bool open_existing();
    void keep_rules(std::int64_t now);
    void disable(const std::string& why);
};

/// A host's store files: connections for the reading threads (each used by one thread at a
/// time, and kept for the next read), and a writer per cache file. Thread-safe.
class StoreFiles {
public:
    explicit StoreFiles(StoreWriter::Clock clock = unix_now);
    ~StoreFiles();
    StoreFiles(const StoreFiles&) = delete;
    StoreFiles& operator=(const StoreFiles&) = delete;

    struct Answer {
        tile_store::Found found = tile_store::Found::absent;
        std::vector<std::uint8_t> data; // Found::tile
        /// A tile of a gridded coverage made elsewhere (GDAL): how its values become heights
        std::optional<tile_store::CoverageValues> coverage;
    };
    /// Read a tile from tile.store (on any thread). A file that does not exist, cannot be
    /// read, or has another grid than the tile set's answers absent. A cache tile whose
    /// last use is old gets a new one, through the file's writer.
    Answer read(const globe_device::StoreTile& tile);
    /// A downloaded tile for tile.store (nothing is kept when tile.store is "").
    void downloaded(const globe_device::StoreTile& tile, tile_store::TileWrite write);
    /// The server answered 404 or 410 for the tile: recorded in tile.store.
    void not_found(const globe_device::StoreTile& tile);
    /// Write what the writers have queued, and wait.
    void flush();
    /// Close the reading connections, and stop the writers (they write what is queued).
    /// Reads and writes after it open new ones.
    void close();
    /// What a store file holds (opened for the moment, read-only), with its notes.
    StoreFileInfo info(const std::string& path);

private:
    struct Reader;

    StoreWriter::Clock clock_;
    std::mutex mutex_;
    std::map<std::string, std::vector<std::unique_ptr<Reader>>> idle_;
    std::map<std::string, std::shared_ptr<StoreWriter>> writers_;
    std::map<std::string, std::string> notes_; // path -> the readers' warning

    std::shared_ptr<StoreWriter> writer(const globe_device::StoreTile& tile);
    void warn(const std::string& path, const std::string& why);
};

} // namespace mapglobe::qt
