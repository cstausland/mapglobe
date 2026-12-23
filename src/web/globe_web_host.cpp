#include "web/globe_web_js.hpp"

#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/py.hpp>
#include <mapglobe/web/globe_web_host.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <emscripten/emscripten.h>
#include <emscripten/eventloop.h>
#include <utility>

namespace mapglobe::web {

namespace gd = globe_device;
namespace gv = globe_view;

namespace {

// How long waiting tasks (tiles decoded, heights) may hold up the page at a time
constexpr double TASKS_MS = 8.0;

/// The hosts there are, by the numbers the page knows them by: an answer may come after its
/// host has gone.
std::map<int, WebHost*>& hosts() {
    static std::map<int, WebHost*> all;
    return all;
}

WebHost* host_of(int id) {
    const auto it = hosts().find(id);
    return it != hosts().end() ? it->second : nullptr;
}

/// A host's number as a timer's data.
void* id_data(int id) {
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(id));
}
WebHost* host_of_data(void* data) {
    return host_of(static_cast<int>(reinterpret_cast<std::intptr_t>(data)));
}

/// "./" begins an address beside the page.
bool is_address(const std::string& path) {
    return path.starts_with("https://") || path.starts_with("http://") || path.starts_with("./");
}

std::string css_colour(const gd::Rgba& c) {
    std::string out = "rgba(";
    for (std::size_t i = 0; i < 3; ++i) {
        out += py::fixed(std::clamp(c[i], 0.0, 1.0) * 255.0, 0) + ",";
    }
    return out + py::fixed(std::clamp(c[3], 0.0, 1.0), 4) + ")";
}

/// Pixels the page made, taken over.
gv::LabelImage take_image(std::uint8_t* pixels, int width, int height) {
    gv::LabelImage image{width, height, {}};
    image.rgba.assign(pixels, pixels + static_cast<std::size_t>(width) *
                                           static_cast<std::size_t>(height) * 4);
    std::free(pixels);
    return image;
}

} // namespace

WebHost::WebHost(std::function<void()> redraw) : redraw_(std::move(redraw)) {
    static int last = 0;
    id_ = ++last;
    hosts()[id_] = this;
}

WebHost::~WebHost() {
    shutdown();
    hosts().erase(id_);
}

void WebHost::shutdown() {
    stopped_ = true;
    listener_ = nullptr;
    for (const auto& [ticket, request] : std::exchange(requests_, {})) {
        mapglobe_js_abort(id_, ticket);
    }
    if (task_timer_ != 0) {
        emscripten_clear_timeout(std::exchange(task_timer_, 0));
    }
    tasks_.clear();
}

void WebHost::set_file(const std::string& path, std::vector<std::uint8_t> bytes) {
    files_[path] = std::move(bytes);
}

// ----------------------------------------------------------------- frames, time, tasks

void WebHost::request_redraw() {
    if (!stopped_ && redraw_) {
        redraw_();
    }
}

void WebHost::request_redraw_after(double seconds) {
    if (stopped_) {
        return;
    }
    // A timer for each call: one shared timer could put off an earlier retry. 100 ms on
    // top, so that the frame comes after the time it was asked for.
    const double ms = std::min(std::max(0.0, seconds), 3600.0) * 1000.0 + 100.0;
    emscripten_set_timeout(
        [](void* id) {
            if (WebHost* host = host_of_data(id)) {
                host->request_redraw();
            }
        },
        ms, id_data(id_));
}

double WebHost::now() {
    return emscripten_get_now() / 1000.0;
}

double WebHost::wall_time() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void WebHost::post(std::function<void()> task) {
    if (!stopped_) {
        tasks_.push_back(std::move(task));
        schedule_tasks();
    }
}

void WebHost::schedule_tasks() {
    if (task_timer_ == 0 && !tasks_.empty()) {
        task_timer_ = emscripten_set_timeout(
            [](void* id) {
                if (WebHost* host = host_of_data(id)) {
                    host->task_timer_ = 0;
                    host->run_tasks();
                }
            },
            0.0, id_data(id_));
    }
}

void WebHost::run_tasks() {
    // The page draws and answers between two lots of tasks
    const int id = id_;
    const double end = emscripten_get_now() + TASKS_MS;
    for (std::size_t left = tasks_.size(); left > 0 && emscripten_get_now() < end; --left) {
        const std::function<void()> task = std::move(tasks_.front());
        tasks_.pop_front();
        task();
        if (host_of(id) != this || stopped_) {
            return; // the task ended it
        }
    }
    schedule_tasks();
}

// ----------------------------------------------------------------- requests and answers

int WebHost::add_request(Request request) {
    const int ticket = next_ticket_++;
    requests_[ticket] = std::move(request);
    return ticket;
}

void WebHost::image_came(int ticket, int width, int height, std::span<const std::uint8_t> rgba) {
    const auto it = requests_.find(ticket);
    if (it == requests_.end()) {
        return;
    }
    const gd::RequestId request_id = it->second.request_id;
    requests_.erase(it);
    if (listener_) {
        listener_->image_ready(request_id, width, height, rgba);
    }
}

void WebHost::bytes_came(int ticket, std::span<const std::uint8_t> bytes) {
    const auto it = requests_.find(ticket);
    if (it == requests_.end()) {
        return;
    }
    const gd::BytesCallback done = std::move(it->second.done);
    requests_.erase(it);
    gd::BytesAnswer answer;
    answer.result = gd::BytesAnswer::Result::bytes;
    answer.data.assign(bytes.begin(), bytes.end());
    answer.downloaded = true;
    done(std::move(answer));
}

void WebHost::request_failed(int ticket, int status, double retry_after, const std::string& error) {
    const auto it = requests_.find(ticket);
    if (it == requests_.end()) {
        return;
    }
    const Request request = std::move(it->second);
    requests_.erase(it);
    const bool missing = status == 404 || status == 410;
    if (request.done) {
        gd::BytesAnswer answer;
        answer.result =
            missing ? gd::BytesAnswer::Result::no_data : gd::BytesAnswer::Result::failed;
        answer.error = missing ? "" : error;
        request.done(std::move(answer));
    } else if (listener_) {
        listener_->image_failed(request.request_id, missing, retry_after);
    }
}

void WebHost::cancel_requests() {
    // The images' only: a height layer's calls are always answered
    for (auto it = requests_.begin(); it != requests_.end();) {
        if (it->second.done) {
            ++it;
        } else {
            mapglobe_js_abort(id_, it->first);
            it = requests_.erase(it);
        }
    }
}

void WebHost::fail_later(gd::RequestId request_id) {
    post([this, request_id]() {
        if (listener_) {
            listener_->image_failed(request_id, true, 0.0);
        }
    });
}

void WebHost::read_image(const std::string& path, gd::RequestId request_id, double max_size) {
    if (stopped_) {
        return;
    }
    const auto file = files_.find(path);
    if (file != files_.end()) {
        decode_image(file->second, request_id, max_size);
    } else if (is_address(path)) {
        mapglobe_js_fetch(id_, add_request({request_id, nullptr}), path.c_str(), 1, max_size);
    } else {
        fail_later(request_id);
    }
}

bool WebHost::decode_image(std::vector<std::uint8_t> bytes, gd::RequestId request_id,
                           double max_size) {
    if (!stopped_) {
        mapglobe_js_decode(id_, add_request({request_id, nullptr}), bytes.data(),
                           static_cast<int>(bytes.size()), max_size);
    }
    return true;
}

void WebHost::fetch_image(const std::string& url, const std::string&, const std::string&,
                          gd::RequestId request_id) {
    if (!stopped_) {
        mapglobe_js_fetch(id_, add_request({request_id, nullptr}), url.c_str(), 1, 0.0);
    }
}

void WebHost::read_tile(const gd::StoreTile&, gd::RequestId request_id) {
    fail_later(request_id); // no store files here
}

void WebHost::fetch_tile(const std::string& url, const std::string& user_agent,
                         const gd::StoreTile&, gd::RequestId request_id) {
    fetch_image(url, user_agent, "", request_id);
}

void WebHost::read_tile_bytes(const gd::StoreTile&, gd::BytesCallback done) {
    post([done = std::move(done)]() { done(gd::BytesAnswer()); }); // absent
}

void WebHost::read_file_bytes(const std::string& path, gd::BytesCallback done) {
    gd::BytesAnswer answer;
    const auto file = files_.find(path);
    if (file == files_.end() && is_address(path)) {
        fetch_tile_bytes(path, "", gd::StoreTile(), std::move(done));
        return;
    }
    if (file != files_.end()) {
        answer.result = gd::BytesAnswer::Result::bytes;
        answer.data = file->second;
    }
    post([done = std::move(done), answer = std::move(answer)]() { done(answer); });
}

void WebHost::fetch_tile_bytes(const std::string& url, const std::string&, const gd::StoreTile&,
                               gd::BytesCallback done) {
    if (!stopped_) {
        mapglobe_js_fetch(id_, add_request({0, std::move(done)}), url.c_str(), 0, 0.0);
    }
}

// ----------------------------------------------------------------- labels and symbols

void WebHost::deliver(gd::RequestId request_id, gv::LabelImage image) {
    post([this, request_id, image = std::move(image)]() {
        if (listener_) {
            listener_->image_ready(request_id, image.width, image.height, image.rgba);
        }
    });
}

gv::LabelImage WebHost::paint_label(const std::string& text, double font_size,
                                    const gd::Rgba& colour, const gd::Rgba& background,
                                    double padding) const {
    int size[2] = {0, 0};
    std::uint8_t* pixels =
        mapglobe_js_label(text.c_str(), font_size, font_.c_str(), css_colour(colour).c_str(),
                          css_colour(background).c_str(), padding, size);
    return take_image(pixels, size[0], size[1]);
}

void WebHost::draw_label(gd::RequestId request_id, const std::string& text, double font_size,
                         const gd::Rgba& colour, const gd::Rgba& background, double padding) {
    deliver(request_id, paint_label(text, font_size, colour, background, padding));
}

void WebHost::draw_symbol(gd::RequestId request_id, const std::string& name, double size,
                          const gd::Rgba& fill, const gd::Rgba& outline, double outline_width) {
    const double margin = outline_width * 0.5 + 1.0;
    const int side = std::max(1, static_cast<int>(std::ceil(size + 2.0 * margin)));
    const auto polygon = globe_atlas::symbol_polygon(name, size * 0.5);
    const double* points = polygon ? polygon->front().data() : nullptr;
    const int count = polygon ? static_cast<int>(polygon->size()) : 0;
    std::uint8_t* pixels =
        mapglobe_js_symbol(side, points, count, size * 0.5, css_colour(fill).c_str(),
                           css_colour(outline).c_str(), outline[3] > 0.0 ? outline_width : 0.0);
    deliver(request_id, take_image(pixels, side, side));
}

} // namespace mapglobe::web

// ----------------------------------------------------------------- called by globe_web.js

extern "C" {

EMSCRIPTEN_KEEPALIVE void mapglobe_web_image(int host, int ticket, int width, int height,
                                             const std::uint8_t* rgba) {
    if (mapglobe::web::WebHost* h = mapglobe::web::host_of(host)) {
        h->image_came(
            ticket, width, height,
            {rgba, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4});
    }
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_bytes(int host, int ticket, const std::uint8_t* bytes,
                                             int size) {
    if (mapglobe::web::WebHost* h = mapglobe::web::host_of(host)) {
        h->bytes_came(ticket, {bytes, static_cast<std::size_t>(size)});
    }
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_failed(int host, int ticket, int status, double retry_after,
                                              const char* error) {
    if (mapglobe::web::WebHost* h = mapglobe::web::host_of(host)) {
        h->request_failed(ticket, status, retry_after, error);
    }
}
}
