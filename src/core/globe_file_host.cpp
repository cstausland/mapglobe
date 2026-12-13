#include <mapglobe/core/globe_file_host.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace mapglobe::globe_file_host {

namespace fs = std::filesystem;
namespace gd = globe_device;
namespace st = tile_store;

namespace {

fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

} // namespace

FileHost::FileHost() = default;
FileHost::~FileHost() = default;

double FileHost::now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

double FileHost::wall_time() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

void FileHost::post(std::function<void()> task) {
    std::lock_guard lock(mutex_);
    tasks_.push_back(std::move(task));
}

bool FileHost::pump() {
    std::lock_guard pumping(pumping_);
    bool ran = false;
    while (true) {
        std::function<void()> task;
        {
            std::lock_guard lock(mutex_);
            if (tasks_.empty()) {
                return ran;
            }
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }
        task();
        ran = true;
    }
}

void FileHost::read_tile_bytes(const gd::StoreTile& tile, gd::BytesCallback done) {
    post([this, tile, done = std::move(done)] {
        gd::BytesAnswer answer;
        try {
            auto found = stores_.find(tile.store);
            if (found == stores_.end()) {
                std::error_code ec;
                if (tile.store.empty() || !fs::is_regular_file(utf8_path(tile.store), ec)) {
                    done(std::move(answer)); // absent
                    return;
                }
                found = stores_
                            .emplace(tile.store, std::make_unique<st::TileStore>(
                                                     st::TileStore::open(tile.store, true)))
                            .first;
            }
            const auto now = static_cast<std::int64_t>(wall_time());
            st::ReadResult read = found->second->read({tile.z, tile.x, tile.y}, tile.cache_days, now);
            if (read.found == st::Found::tile) {
                answer.result = gd::BytesAnswer::Result::bytes;
                answer.data = std::move(read.data);
                answer.coverage = read.coverage;
            } else if (read.found == st::Found::missing) {
                answer.result = gd::BytesAnswer::Result::no_data;
            } // absent, or expired: look further
        } catch (const std::exception& e) {
            answer = {};
            answer.result = gd::BytesAnswer::Result::failed;
            answer.error = e.what();
        }
        done(std::move(answer));
    });
}

void FileHost::read_file_bytes(const std::string& path, gd::BytesCallback done) {
    post([path, done = std::move(done)] {
        gd::BytesAnswer answer;
        std::ifstream in(utf8_path(path), std::ios::binary);
        if (in) {
            answer.result = gd::BytesAnswer::Result::bytes;
            answer.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        done(std::move(answer));
    });
}

} // namespace mapglobe::globe_file_host
