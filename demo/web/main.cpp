// mapglobe_web_demo: the globe in a web page, without Qt (index.html has the page).
//
// The page's address gives the options, named as mapglobe_snapshot's:
//   ?lon=16&lat=64&height=6000000&heading=0&tilt=0&lit&stars&coastlines&graticule&objects
//   &time=<unix seconds>&no-sky&no-shadows&terrain&shapes&volumes&one-finger
//   &max-ratio=<the most pixels to a CSS pixel; 0: as many as the screen has>
//   &globes=<how many, each on a canvas of its own; the others are a third of the way round>
//   &heights=<address of Terrarium tiles, with {z}, {x} and {y}>
//   &files=<address ending in "/" of the picture and the models mapglobe_snapshot makes,
//           for shapes>

#include "demo_objects.hpp"
#include "demo_volume.hpp"

#include <mapglobe/core/py.hpp>
#include <mapglobe/web/globe_web_view.hpp>

#include <algorithm>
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

using Globe = mapglobe::web::GlobeView;

std::map<std::string, std::string> options; // the page's address's
std::vector<std::unique_ptr<Globe>> globes; // nullptr: taken away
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

void show_objects(Globe& globe, const Objects& objects, bool on) {
    for (const auto& [object_id, item] : objects) {
        if (on) {
            globe.add_object(item, object_id);
        } else {
            globe.remove_object_id(object_id);
        }
    }
}

void show(Globe& globe, const std::string& what, bool on) {
    if (what == "lit") {
        globe.set_lighting(on);
    } else if (what == "stars") {
        globe.set_stars(on);
    } else if (what == "coastlines") {
        globe.set_coastlines(on);
    } else if (what == "graticule") {
        globe.set_graticule(on);
    } else if (what == "attribution") {
        globe.set_attribution_overlay(on);
    } else if (what == "objects") {
        show_objects(globe, demo::demo_objects(), on);
    } else if (what == "shapes") {
        show_objects(globe, shapes(), on);
    } else if (what == "volumes") {
        show_objects(globe, demo::volume_objects(), on);
    } else if (what == "terrain") {
        globe.set_terrain(on);
    }
}

double number(const char* name, double otherwise) {
    const auto it = options.find(name);
    return it != options.end() ? std::atof(it->second.c_str()) : otherwise;
}

/// The globe on the page's canvas number `which` (globe, globe2, globe3 ...).
std::unique_ptr<Globe> make_globe(int which) {
    auto globe =
        std::make_unique<Globe>(which == 0 ? "#globe" : "#globe" + std::to_string(which + 1));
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
    globe->set_shadows(!options.contains("no-shadows"));
    globe->set_max_pixel_ratio(number("max-ratio", globe->max_pixel_ratio()));
    globe->set_one_finger_for_page(options.contains("one-finger"));
    for (const char* what : {"stars", "coastlines", "graticule", "attribution", "objects", "shapes",
                             "volumes", "terrain"}) {
        if (options.contains(what)) {
            show(*globe, what, true);
        }
    }
    mapglobe::globe_scene::ViewState state;
    state.lon = number("lon", 15.0) + 120.0 * which;
    state.lat = number("lat", 60.0);
    state.height = number("height", 16000000.0);
    state.heading = number("heading", 0.0);
    state.tilt = number("tilt", 0.0);
    state.lit = options.contains("lit");
    globe->apply_view_state(state);
    return globe;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE void demo_show(const char* what, int on) {
    for (const auto& globe : globes) {
        if (globe) {
            show(*globe, what, on != 0);
        }
    }
}

/// Something is still on its way (pictures of the page wait for it).
EMSCRIPTEN_KEEPALIVE int demo_busy() {
    for (const auto& globe : globes) {
        if (globe && (globe->is_busy() || globe->graphics_info().frames == 0)) {
            return 1;
        }
    }
    return globes.empty() ? 1 : 0;
}

/// Take a globe off its canvas, or make one there anew.
EMSCRIPTEN_KEEPALIVE void demo_globe(int which, int there) {
    auto& globe = globes.at(static_cast<std::size_t>(which));
    globe.reset();
    if (there != 0) {
        globe = make_globe(which);
    }
}

/// Where the camera is and what has been drawn, as JSON, for tests/web/check.mjs.
EMSCRIPTEN_KEEPALIVE const char* demo_state(int which) {
    static std::string text;
    const auto& globe = globes.at(static_cast<std::size_t>(which));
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
    text = globes.at(0) ? globes[0]->data_error() + globes[0]->geoid_error() : "";
    return text.c_str();
}

/// The status text, valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* demo_status() {
    static std::string text;
    text = !globes.empty() && globes[0] ? globes[0]->status_text() : "";
    return text.c_str();
}
}

int main(int argc, char* argv[]) {
    // The page hands its options over as name=value
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        const std::size_t at = option.find('=');
        options[option.substr(0, at)] = at == std::string::npos ? "" : option.substr(at + 1);
    }
    files = options["files"];
    try {
        const int count = std::max(1, static_cast<int>(number("globes", 1.0)));
        for (int which = 0; which < count; ++which) {
            globes.push_back(make_globe(which));
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0; // the page goes on, and the globe with it
}
