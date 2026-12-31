#include "web/base_layer.h"
#include "web/globe_web_js.hpp"

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/web/globe_web_view.hpp>

#include <GLES3/gl3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace mapglobe::web {

namespace gcam = globe_camera;
namespace gt = globe_tiles;

namespace {

constexpr const char* BASE_LAYER = "natural_earth";
// Where the host has the files that are in the program
constexpr const char* BUILT_IN = "mapglobe:data";
// WEBGL_debug_renderer_info's name for the GPU
constexpr GLenum UNMASKED_RENDERER = 0x9246;

/// The views there are, by the numbers the page knows them by.
std::map<int, GlobeView*>& views() {
    static std::map<int, GlobeView*> all;
    return all;
}

GlobeView* view_of(int id) {
    const auto it = views().find(id);
    return it != views().end() ? it->second : nullptr;
}

int globe_button(int button) {
    switch (button) { // as MouseEvent.button numbers them
    case 0:
        return gcam::BUTTON_LEFT;
    case 1:
        return gcam::BUTTON_MIDDLE;
    case 2:
        return gcam::BUTTON_RIGHT;
    default:
        return 0;
    }
}

/// globe_web.js: 1 Shift, 2 Ctrl, 4 Alt.
int globe_modifiers(int flags) {
    return ((flags & 1) != 0 ? gcam::MOD_SHIFT : 0) | ((flags & 2) != 0 ? gcam::MOD_CTRL : 0) |
           ((flags & 4) != 0 ? gcam::MOD_ALT : 0);
}

std::vector<std::uint8_t> bytes_of(const unsigned char* data, std::size_t size) {
    return {data, data + size};
}

} // namespace

std::vector<globe_heights::HeightSource> built_in_height_sources() {
    return globe_heights::parse_height_sources(std::string(
        reinterpret_cast<const char*>(mapglobe_heights_json), mapglobe_heights_json_size));
}

GlobeView::GlobeView(std::shared_ptr<WebHost> host)
    : globe_view::GlobeView(host), host_(host.get()) {
    host_->set_listener(&scene());
}

GlobeView::GlobeView(const std::string& canvas)
    : GlobeView(std::make_shared<WebHost>([this]() { request_frame(); })) {
    EmscriptenWebGLContextAttributes wanted;
    emscripten_webgl_init_context_attributes(&wanted);
    wanted.majorVersion = 2;
    wanted.minorVersion = 0;
    wanted.alpha = false; // the page does not shine through the globe
    wanted.antialias = true;
    wanted.stencil = false;
    context_ = static_cast<long>(emscripten_webgl_create_context(canvas.c_str(), &wanted));
    if (context_ <= 0) {
        // The destructor runs: the constructor this one started with has finished
        char* const text = mapglobe_js_refusal(canvas.c_str());
        const std::string why = text;
        std::free(text);
        throw std::runtime_error(
            "the browser gives no WebGL 2, its 3D graphics, for the canvas " + canvas +
            ". It may have turned them off after a fault: restart the browser, and see that "
            "graphics acceleration is on in its settings." +
            (why.empty() ? "" : " The browser says: " + why));
    }
    if (!start_drawing()) {
        throw std::runtime_error("the globe cannot be drawn: " + device_.error);
    }
    static int last = 0;
    id_ = ++last;
    views()[id_] = this;
    mapglobe_js_attach(id_, canvas.c_str()); // the context was made on it, so it is there

    host_->set_file(std::string(BUILT_IN) + "/natural_earth/0/0/0.jpg",
                    bytes_of(mapglobe_natural_earth_west, mapglobe_natural_earth_west_size));
    host_->set_file(std::string(BUILT_IN) + "/natural_earth/0/0/1.jpg",
                    bytes_of(mapglobe_natural_earth_east, mapglobe_natural_earth_east_size));
    show_base_layer();
    set_layers({BASE_LAYER});
    set_height_sources(built_in_height_sources(), "");
    request_frame();
}

/// Start the device on the canvas's context.
bool GlobeView::start_drawing() {
    emscripten_webgl_make_context_current(context_);
    std::string gpu;
    if (emscripten_webgl_enable_extension(context_, "WEBGL_debug_renderer_info")) {
        const GLubyte* name = glGetString(UNMASKED_RENDERER);
        gpu = name ? reinterpret_cast<const char*>(name) : "";
    }
    return device_.attach("WebGL 2", gpu);
}

GlobeView::~GlobeView() {
    views().erase(id_);
    if (frame_request_ != 0) {
        emscripten_cancel_animation_frame(frame_request_);
    }
    mapglobe_js_detach(id_);
    host_->shutdown();
    if (context_ > 0) {
        emscripten_webgl_make_context_current(context_);
        device_.release();
        emscripten_webgl_destroy_context(context_);
    }
}

// ----------------------------------------------------------------- the globe's data

void GlobeView::show_base_layer() {
    const std::string_view json(reinterpret_cast<const char*>(mapglobe_basemaps_json),
                                mapglobe_basemaps_json_size);
    for (gt::TileSet& set : gt::parse_tile_sets(std::string(json))) {
        if (set.name == BASE_LAYER) {
            if (data_url().empty()) {
                set.max_zoom = 0; // what is in the program
            } else {
                set.url_template = data_url() + set.folder + "/{z}/{y}/{x}." + set.extension;
            }
            add_tile_sources({TileSource{std::move(set), BUILT_IN, {}, {}}}, false);
            return;
        }
    }
}

void GlobeView::set_data_url(const std::string& url) {
    if (url == data_url()) {
        return;
    }
    globe_view::GlobeView::set_data_url(url);
    show_base_layer();
    // A shown layer keeps its tile set, so it is made anew
    const std::shared_ptr<gt::ImageryLayer> old = layer(BASE_LAYER);
    if (old) {
        const std::vector<std::string> names = layer_names();
        std::vector<std::string> others = names;
        std::erase(others, BASE_LAYER);
        set_layers(others);
        set_layers(names);
        set_layer_visible(BASE_LAYER, old->visible);
        set_layer_opacity(BASE_LAYER, old->opacity);
        set_layer_shading(BASE_LAYER, old->shading);
    }
}

std::optional<globe_view::LabelImage> GlobeView::attribution_image(const std::string& text,
                                                                   double ratio) {
    return host_->paint_label(text, 11.0 * ratio, {0.1, 0.1, 0.1, 1.0}, {1.0, 1.0, 1.0, 0.7},
                              3.0 * ratio);
}

// ----------------------------------------------------------------- frames

const globe_device::DeviceCapabilities& GlobeView::capabilities() const {
    return device_.capabilities();
}

void GlobeView::request_frame() {
    if (id_ == 0 || frame_request_ != 0) {
        return; // not made yet, or one is on its way
    }
    if (!shown_ || context_lost_) {
        frame_missed_ = true; // asked for again when it can be drawn
        return;
    }
    frame_request_ = emscripten_request_animation_frame(
        [](double, void* id) -> bool {
            GlobeView* view = view_of(static_cast<int>(reinterpret_cast<std::intptr_t>(id)));
            if (view) {
                view->frame_request_ = 0;
                view->draw_frame();
            }
            return false;
        },
        reinterpret_cast<void*>(static_cast<std::intptr_t>(id_)));
}

void GlobeView::resized(double width, double height, int pixel_width, int pixel_height) {
    if (width == width_ && height == height_ && pixel_width == pixel_width_ &&
        pixel_height == pixel_height_) {
        return;
    }
    width_ = width;
    height_ = height;
    pixel_width_ = pixel_width;
    pixel_height_ = pixel_height;
    size_changed_ = true;
    request_frame();
}

void GlobeView::set_max_pixel_ratio(double ratio) {
    if (!(ratio >= 0.0)) {
        throw std::invalid_argument("the most pixels to a CSS pixel must be 0 or more");
    }
    if (ratio != max_pixel_ratio_) {
        max_pixel_ratio_ = ratio;
        size_changed_ = true;
        request_frame();
    }
}

void GlobeView::shown(bool in_sight) {
    shown_ = in_sight;
    if (shown_ && std::exchange(frame_missed_, false)) {
        request_frame();
    }
}

void GlobeView::context_changed(bool there) {
    emscripten_webgl_make_context_current(context_);
    if (!there) {
        context_lost_ = true;
        device_.release(); // WebGL lets what is lost be deleted, and Emscripten forgets it
        scene().gpu_lost();
        return;
    }
    if (!start_drawing()) {
        std::fprintf(stderr, "MapGlobe: the globe cannot be drawn: %s\n", device_.error.c_str());
        return;
    }
    context_lost_ = false;
    size_changed_ = true;
    request_frame();
}

void GlobeView::draw_frame() {
    if (!shown_ || context_lost_ || emscripten_is_webgl_context_lost(context_)) {
        frame_missed_ = true; // shown() or context_changed() asks again
        return;
    }
    if (width_ < 1.0 || height_ < 1.0 || pixel_width_ < 1 || pixel_height_ < 1) {
        return; // not shown: resized() asks again
    }
    const double start = emscripten_get_now();
    if (size_changed_) {
        size_changed_ = false;
        // Now, not when the size changed: a new size empties the canvas
        const double most = max_pixel_ratio_ > 0.0 ? max_pixel_ratio_ : 1e9;
        const auto pixels = [most](int screen, double css) {
            return screen <= css * most ? screen
                                        : std::max(1, static_cast<int>(std::lround(css * most)));
        };
        mapglobe_js_pixels(id_, pixels(pixel_width_, width_), pixels(pixel_height_, height_));
        // A browser gives a very large canvas fewer pixels than were asked for
        emscripten_webgl_get_drawing_buffer_size(context_, &drawn_width_, &drawn_height_);
        const double ratio = drawn_width_ / width_;
        scene().resize(width_, height_, ratio);
        set_device_pixel_ratio(ratio);
    }
    emscripten_webgl_make_context_current(context_);
    const globe_device::Frame frame = scene().render(device_);
    device_.render(frame, 0, drawn_width_, drawn_height_);
    if (!device_.error.empty()) {
        std::fprintf(stderr, "MapGlobe: %s\n", device_.error.c_str());
        device_.error.clear();
    }
    frame_drawn(emscripten_get_now() - start);
}

// ----------------------------------------------------------------- the page's events

void GlobeView::set_cursor(const std::string& css) {
    if (css != cursor_) {
        cursor_ = css;
        mapglobe_js_cursor(id_, css.c_str());
    }
}

void GlobeView::show_pointer_shape() {
    const std::string& shape = pointer_shape();
    set_cursor(shape == "move"    ? "move"
               : shape == "point" ? "pointer"
               : shape == "cross" ? "crosshair"
                                  : "");
}

void GlobeView::mouse_event(Mouse event, double x, double y, int button, int modifiers) {
    const int pressed = globe_button(button);
    const int with = globe_modifiers(modifiers);
    switch (event) {
    case Mouse::press:
        if (!press(x, y, pressed, with) && pressed == gcam::BUTTON_LEFT && with == 0) {
            set_cursor("grabbing");
            return;
        }
        break;
    case Mouse::move:
        move(x, y);
        if (cursor_ == "grabbing") {
            return; // until the release
        }
        break;
    case Mouse::release:
        release(x, y, pressed, with);
        break;
    case Mouse::double_click:
        double_click(x, y, pressed, with);
        break;
    case Mouse::leave:
        leave();
        break;
    }
    show_pointer_shape();
}

void GlobeView::wheel_event(double x, double y, double delta, int modifiers) {
    wheel(x, y, delta, globe_modifiers(modifiers));
}

void GlobeView::touch_event(std::span<const globe_camera::TouchPoint> fingers, bool taken_away,
                            double when) {
    if (taken_away) {
        touch_cancel();
    } else {
        touch(fingers, when);
    }
}

void GlobeView::set_one_finger_for_page(bool on) {
    one_finger_for_page_ = on;
    mapglobe_js_one_finger(id_, on ? 1 : 0);
}

bool GlobeView::key_event(const std::string& name, int modifiers) {
    return key(name, globe_modifiers(modifiers));
}

} // namespace mapglobe::web

// ----------------------------------------------------------------- called by globe_web.js

extern "C" {

EMSCRIPTEN_KEEPALIVE void mapglobe_web_mouse(int view, int event, double x, double y, int button,
                                             int modifiers) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        v->mouse_event(static_cast<mapglobe::web::GlobeView::Mouse>(event), x, y, button,
                       modifiers);
    }
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_wheel(int view, double x, double y, double delta,
                                             int modifiers) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        v->wheel_event(x, y, delta, modifiers);
    }
}

/// fingers: id, x and y of each; ms: when, on performance.now()'s clock.
EMSCRIPTEN_KEEPALIVE void mapglobe_web_touch(int view, const double* fingers, int count,
                                             int taken_away, double ms) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        std::vector<mapglobe::globe_camera::TouchPoint> points;
        for (int i = 0; i < count; ++i) {
            const double* f = fingers + 3 * i;
            points.push_back({static_cast<long long>(f[0]), f[1], f[2]});
        }
        v->touch_event(points, taken_away != 0, ms / 1000.0);
    }
}

EMSCRIPTEN_KEEPALIVE int mapglobe_web_key(int view, const char* name, int modifiers) {
    mapglobe::web::GlobeView* v = mapglobe::web::view_of(view);
    return v && v->key_event(name, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_resized(int view, double width, double height,
                                               int pixel_width, int pixel_height) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        v->resized(width, height, pixel_width, pixel_height);
    }
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_shown(int view, int in_sight) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        v->shown(in_sight != 0);
    }
}

EMSCRIPTEN_KEEPALIVE void mapglobe_web_context(int view, int there) {
    if (mapglobe::web::GlobeView* v = mapglobe::web::view_of(view)) {
        v->context_changed(there != 0);
    }
}
}
