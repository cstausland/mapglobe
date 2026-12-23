// The page's globe of the Python package (mapglobe.Globe), steered by the calls that come
// from there (globe_remote). globe_page.js, beside it, brings the calls and takes back what
// the user does and where the globe is, as JSON.

#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_remote.hpp>
#include <mapglobe/core/py.hpp>
#include <mapglobe/web/globe_web_view.hpp>

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstdio>
#include <emscripten/emscripten.h>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Something has happened that Python is to hear of now
// clang-format off
EM_JS(void, mapglobe_page_event, (), { Module.onglobeevent?.(); });
// clang-format on

namespace {

std::string json(double value) {
    return std::isfinite(value) ? mapglobe::py::repr(value) : "null";
}
std::string json(bool value) {
    return value ? "true" : "false";
}
template <std::integral T>
std::string json(T value) {
    return std::to_string(value);
}
std::string json(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char code[8];
            std::snprintf(code, sizeof(code), "\\u%04x", static_cast<unsigned>(c));
            out += code;
        } else {
            out += c;
        }
    }
    return out + '"';
}

/// The globe's callbacks as JSON arrays: the name, and then what it says.
class Events : public mapglobe::globe_view::GlobeViewListener {
public:
    mapglobe::web::GlobeView* globe = nullptr;
    std::vector<std::string> waiting;

    void context_menu_requested(const std::string& id, double lon, double lat, double x,
                                double y) override {
        add("context_menu_requested", id, lon, lat, x, y);
    }
    void double_clicked(const std::string& id, double lon, double lat, int modifiers) override {
        add("double_clicked", id, lon, lat, modifiers);
    }
    void empty_clicked(double lon, double lat) override { add("empty_clicked", lon, lat); }
    void object_hovered(const std::string& id) override { add("object_hovered", id); }
    void object_clicked(const std::string& id) override { add("object_clicked", id); }
    void point_hovered(const std::string& id, long long index) override {
        add("point_hovered", id, index);
    }
    void point_clicked(const std::string& id, long long index, double lon, double lat) override {
        add("point_clicked", id, index, lon, lat);
    }
    void handle_dragged(const std::string& id, double lon, double lat) override {
        // Only where it is now matters
        const std::string start = "[\"handle_dragged\", " + json(id) + ",";
        if (!waiting.empty() && waiting.back().starts_with(start)) {
            waiting.pop_back();
        }
        add("handle_dragged", id, lon, lat);
    }
    void handle_released(const std::string& id, double lon, double lat) override {
        add("handle_released", id, lon, lat);
    }
    void handle_clicked(const std::string& id) override { add("handle_clicked", id); }
    void handle_drag_refused(const std::string& id) override { add("handle_drag_refused", id); }
    void ruler_changed() override { ruler("ruler_changed"); }
    void ruler_enabled_changed(bool /*on*/) override { ruler("ruler_enabled_changed"); }

private:
    template <typename... A>
    void add(const std::string& name, const A&... said) {
        std::string event = "[" + json(name);
        ((event += ", " + json(said)), ...);
        waiting.push_back(event + "]");
        mapglobe_page_event();
    }
    void ruler(const std::string& name) {
        if (globe != nullptr) {
            const auto& e = globe->scene().editing;
            const auto& p = e.ruler_points;
            add(name, e.ruler_on, static_cast<int>(e.ruler_step), p[0], p[1], p[2], p[3]);
        }
    }
};

class Page : public mapglobe::globe_remote::PageCalls {
public:
    mapglobe::web::GlobeView globe;
    Events events;
    std::uint32_t moved = 0; // camera_calls
    bool lit = false;        // as Python has it

    explicit Page(const std::string& canvas) : globe(canvas) {}
    ~Page() override { globe.set_listener(nullptr); }

    void set_file(const std::string& path, const std::vector<std::uint8_t>& bytes) override {
        globe.web_host().set_file(path, bytes);
    }
    void set_max_pixel_ratio(double ratio) override { globe.set_max_pixel_ratio(ratio); }
    void set_one_finger_for_page(bool on) override { globe.set_one_finger_for_page(on); }
    void camera_calls(std::uint32_t count) override { moved = count; }
};

std::unique_ptr<Page> page;
std::string answer;

} // namespace

extern "C" {

/// The globe on this canvas; what stopped it, or "".
EMSCRIPTEN_KEEPALIVE const char* page_start(const char* canvas, const char* data_url) {
    answer.clear();
    try {
        page = std::make_unique<Page>(canvas);
        page->globe.set_data_url(data_url);
    } catch (const std::exception& e) {
        page.reset();
        answer = e.what();
    }
    return answer.c_str();
}

/// Make these calls (whole messages); what failed, or "".
EMSCRIPTEN_KEEPALIVE const char* page_apply(const std::uint8_t* bytes, std::size_t size) {
    // What the calls themselves bring about is not the user's doing: Python knows of it
    page->globe.set_listener(nullptr);
    try {
        answer = mapglobe::globe_remote::apply({bytes, size}, page->globe, *page);
    } catch (const std::exception& e) {
        answer = e.what();
    }
    page->events.globe = &page->globe;
    page->globe.set_listener(&page->events);
    page->lit = page->globe.lighting();
    return answer.c_str();
}

/// Press one of the globe's keys, for a button that does the same.
EMSCRIPTEN_KEEPALIVE void page_key(const char* name) {
    page->globe.key(name, 0);
}

/// Draw a frame now, for a picture of the canvas.
EMSCRIPTEN_KEEPALIVE void page_draw() {
    page->globe.draw_now();
}

/// What the user has done since the last time: a JSON array.
EMSCRIPTEN_KEEPALIVE const char* page_events() {
    if (page->globe.lighting() != page->lit) { // by its key
        page->lit = page->globe.lighting();
        page->events.waiting.push_back("[\"lighting\", " + json(page->lit) + "]");
    }
    answer = "[";
    for (const std::string& event : std::exchange(page->events.waiting, {})) {
        answer += (answer.size() > 1 ? ", " : "") + event;
    }
    answer += "]";
    return answer.c_str();
}

/// The maps, and the polar ones that lie over them, for a choice: a JSON array.
EMSCRIPTEN_KEEPALIVE const char* page_maps() {
    const auto& globe = page->globe;
    const std::vector<std::string> polar = globe.polar_tile_sets();
    const auto in = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    std::vector<std::string> names = globe.available_tile_sets();
    names.insert(names.end(), polar.begin(), polar.end());
    std::string map; // the one on top hides the others
    std::vector<std::string> over;
    for (const auto& layer : globe.scene().layers()) {
        if (layer->visible && in(polar, layer->layer_id)) {
            over.push_back(layer->layer_id);
        } else if (layer->visible) {
            map = layer->layer_id;
        }
    }
    answer = "[";
    for (const std::string& name : names) {
        const bool shown = in(polar, name) ? in(over, name) : name == map;
        answer += std::string(answer.size() > 1 ? ", " : "") + "{\"name\": " + json(name) +
                  ", \"title\": " + json(globe.tile_set_title(name)) +
                  ", \"polar\": " + json(in(polar, name)) + ", \"shown\": " + json(shown) + "}";
    }
    answer += "]";
    return answer.c_str();
}

/// Where the globe is: a JSON object.
EMSCRIPTEN_KEEPALIVE const char* page_view(double width, double height) {
    const auto& globe = page->globe;
    const auto view = globe.view_state();
    const auto& c = view.camera;
    const auto graphics = globe.graphics_info();
    std::string error = globe.data_error();
    if (error.empty()) {
        error = globe.geoid_error();
    }
    answer = "{\"camera\": {\"lon\": " + json(c.lon) + ", \"lat\": " + json(c.lat) +
             ", \"height\": " + json(c.height) + ", \"heading\": " + json(c.heading) +
             ", \"tilt\": " + json(c.tilt) + ", \"roll\": " + json(c.roll) +
             "}, \"shown\": {\"lighting\": " + json(globe.lighting()) +
             ", \"terrain\": " + json(globe.terrain()) + ", \"stars\": " + json(globe.stars()) +
             ", \"coastlines\": " + json(globe.coastlines()) +
             "}, \"followed\": " + json(globe.followed_object()) + ", \"width\": " + json(width) +
             ", \"height\": " + json(height) + ", \"camera_calls\": " + json(page->moved) +
             ", \"busy\": " + json(globe.is_busy() || globe.frame_waits()) +
             ", \"loading\": " + json(globe.is_loading()) +
             ", \"status\": " + json(globe.status_text()) + ", \"error\": " + json(error) +
             ", \"backend\": " + json(graphics.backend) + ", \"device\": " + json(graphics.device) +
             ", \"device_type\": " + json(graphics.device_type) +
             ", \"max_texture_size\": " + json(graphics.max_texture_size) + "}";
    return answer.c_str();
}
}
