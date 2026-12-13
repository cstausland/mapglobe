// GlobeFileHost: a Host without Qt and without a window, for the
// height layer in programs that have no globe: a command-line run, a script, the tests.
// It reads store files and tells the time. It downloads nothing (no network without Qt
// yet; libcurl when a command-line program needs it).
//
// It has no thread of its own: what it is asked to do waits until the program calls
// pump(), which runs it on the calling thread. Heights::prepare_and_wait pumps it.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_tile_store.hpp>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace mapglobe::globe_file_host {

class FileHost : public globe_device::Host {
public:
    FileHost();
    ~FileHost() override;
    FileHost(const FileHost&) = delete;
    FileHost& operator=(const FileHost&) = delete;

    double now() override;       // monotonic seconds
    double wall_time() override; // Unix seconds
    /// Any thread may post; the task runs at the next pump().
    void post(std::function<void()> task) override;
    /// Run the tasks waiting, and those they post, until none is left; true when any ran.
    /// One thread at a time: another thread's pump() waits for it.
    bool pump() override;
    /// Store files are opened read-only, once, and kept open; a file that does not exist
    /// answers absent (and is looked for again next time).
    void read_tile_bytes(const globe_device::StoreTile& tile,
                         globe_device::BytesCallback done) override;
    void read_file_bytes(const std::string& path, globe_device::BytesCallback done) override;

private:
    std::mutex mutex_;
    std::recursive_mutex pumping_; // a task may wait for a prepare, and so pump
    std::deque<std::function<void()>> tasks_;
    std::map<std::string, std::unique_ptr<tile_store::TileStore>> stores_; // pump()'s thread only
};

} // namespace mapglobe::globe_file_host
