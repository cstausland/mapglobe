// mapglobe_web_demo: the globe in a web page, without Qt (index.html has the page).
//
// The page's address gives the options, named as mapglobe_snapshot's:
//   ?lon=16&lat=64&height=6000000&heading=0&tilt=0&lit&stars&coastlines&graticule&objects
//   &time=<unix seconds>&no-sky&terrain&shapes&volumes&one-finger
//   &heights=<address of Terrarium tiles, with {z}, {x} and {y}>
//   &files=<address ending in "/" of the picture and the models mapglobe_snapshot makes,
//           for shapes>

#include "demo_objects.hpp"
#include "demo_volume.hpp"

#include <mapglobe/core/py.hpp>
#include <mapglobe/web/globe_web_view.hpp>

#include <cstdio>
#include <cstdlib>
#include <emscripten/emscripten.h>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace demo = mapglobe::demo;
using Objects = std::vector<std::pair<std::string, mapglobe::globe_objects::Item>>;

std::unique_ptr<mapglobe::web::GlobeView> globe;
std::string files; // where the shapes' picture and model are, or ""

/// The shapes, and a place from which they are seen, are demo_objects.hpp's.
Objects shapes() {
    Objects all = demo::shape_objects();
    const auto add = [&all](const Objects& more) {
        all.insert(all.end(), more.begin(), more.end());
    };
    if (!files.empty()) {
        add(demo::image_objects(files + "mapglobe-demo-picture.png"));
    }
    add(demo::grid_objects());
    if (!files.empty()) {
        add(demo::model_objects(files + "mapglobe-demo-launcher.glb"));
    }
    return all;
}

void show_objects(const Objects& objects, bool on) {
    for (const auto& [object_id, item] : objects) {
        if (on) {
            globe->add_object(item, object_id);
        } else {
            globe->remove_object_id(object_id);
        }
    }
}

void show(const std::string& what, bool on) {
    if (what == "lit") {
        globe->set_lighting(on);
    } else if (what == "stars") {
        globe->set_stars(on);
    } else if (what == "coastlines") {
        globe->set_coastlines(on);
    } else if (what == "graticule") {
        globe->set_graticule(on);
    } else if (what == "attribution") {
        globe->set_attribution_overlay(on);
    } else if (what == "objects") {
        show_objects(demo::demo_objects(), on);
    } else if (what == "shapes") {
        show_objects(shapes(), on);
    } else if (what == "volumes") {
        show_objects(demo::volume_objects(), on);
    } else if (what == "terrain") {
        globe->set_terrain(on);
    }
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE void demo_show(const char* what, int on) {
    show(what, on != 0);
}

/// Something is still on its way (pictures of the page wait for it).
EMSCRIPTEN_KEEPALIVE int demo_busy() {
    return globe && !globe->is_busy() && globe->graphics_info().frames > 0 ? 0 : 1;
}

/// Where the camera is and what has been drawn, as JSON, for tests/web/check.mjs.
EMSCRIPTEN_KEEPALIVE const char* demo_state() {
    static std::string text;
    const auto camera = globe->view_state().camera;
    const auto number = [](double value) {
        return mapglobe::py::fixed(value, 9);
    };
    text = "{\"lon\": " + number(camera.lon) + ", \"lat\": " + number(camera.lat) +
           ", \"height\": " + number(camera.height) + ", \"heading\": " + number(camera.heading) +
           ", \"tilt\": " + number(camera.tilt) +
           ", \"frames\": " + std::to_string(globe->graphics_info().frames) + "}";
    return text.c_str();
}

/// What could not be had, or "".
EMSCRIPTEN_KEEPALIVE const char* demo_error() {
    static std::string text;
    text = globe->data_error() + globe->geoid_error();
    return text.c_str();
}

/// The status text, valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* demo_status() {
    static std::string text;
    text = globe ? globe->status_text() : "";
    return text.c_str();
}
}

int main(int argc, char* argv[]) {
    // The page hands its options over as name=value
    std::map<std::string, std::string> options;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        const std::size_t at = option.find('=');
        options[option.substr(0, at)] = at == std::string::npos ? "" : option.substr(at + 1);
    }
    const auto number = [&options](const char* name, double otherwise) {
        const auto it = options.find(name);
        return it != options.end() ? std::atof(it->second.c_str()) : otherwise;
    };
    try {
        globe = std::make_unique<mapglobe::web::GlobeView>("#globe");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    globe->set_data_url("data/");
    if (options.contains("time")) {
        globe->set_time(number("time", 0.0));
    }
    globe->set_sky(!options.contains("no-sky"));
    if (options.contains("heights")) {
        auto sources = mapglobe::web::built_in_height_sources();
        sources.front().tile_set.url_template = options["heights"];
        globe->set_height_sources(sources, "");
    }
    files = options["files"];
    globe->set_one_finger_for_page(options.contains("one-finger"));
    for (const char* what : {"stars", "coastlines", "graticule", "attribution", "objects", "shapes",
                             "volumes", "terrain"}) {
        if (options.contains(what)) {
            show(what, true);
        }
    }
    mapglobe::globe_scene::ViewState state;
    state.lon = number("lon", 15.0);
    state.lat = number("lat", 60.0);
    state.height = number("height", 16000000.0);
    state.heading = number("heading", 0.0);
    state.tilt = number("tilt", 0.0);
    state.lit = options.contains("lit");
    globe->apply_view_state(state);
    return 0; // the page goes on, and the globe with it
}
