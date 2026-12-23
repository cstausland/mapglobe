#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_remote.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <stdexcept>

namespace mapglobe::globe_remote {

namespace ge = globe_editing;
namespace go = globe_objects;
namespace gs = globe_scene;
namespace gt = globe_tiles;

namespace {

using Run = void (*)(GlobeView&, PageCalls&, globe_wire::Reader&);

template <auto F>
void run(GlobeView& view, PageCalls& page, globe_wire::Reader& in) {
    using M = detail::Member<decltype(F)>;
    if constexpr (is_page_call<F>) {
        M::template run<F>(page, in);
    } else {
        M::template run<F>(view, in);
    }
}

template <auto... F>
constexpr std::array<Run, sizeof...(F)> runs_of(CallList<F...>) {
    return {&run<F>...};
}
constexpr auto RUNS = runs_of(Calls{});

/// "#aarrggbb"
std::string colour_text(const globe_device::Rgba& c) {
    std::string out = "#";
    for (const std::size_t i : {3, 0, 1, 2}) {
        char part[3];
        std::snprintf(part, sizeof(part), "%02x",
                      static_cast<unsigned>(std::lround(std::clamp(c[i], 0.0, 1.0) * 255.0)));
        out += part;
    }
    return out;
}

} // namespace

std::string apply(std::span<const std::uint8_t> messages, GlobeView& view, PageCalls& page) {
    std::string failure;
    globe_wire::Reader all(messages);
    while (!all.at_end()) {
        globe_wire::Reader one(all.take(all.get<std::uint32_t>()));
        const auto number = one.get<std::uint16_t>();
        if (number >= RUNS.size()) {
            throw std::runtime_error("a message for a call that is not there");
        }
        try {
            RUNS[number](view, page, one);
        } catch (const std::exception& e) {
            failure = e.what();
        }
    }
    return failure;
}

// ----------------------------------------------------------------- RemoteGlobe

/// Draws nothing and fetches nothing; its clock moves only when it is told to.
class RemoteGlobe::QuietHost : public globe_device::Host {
public:
    double clock = 0.0;
    double now() override { return clock; }
};

RemoteGlobe::RemoteGlobe(std::shared_ptr<QuietHost> host) : GlobeView(host), quiet_(host) {
    scene().resize(1000.0, 700.0, 1.0); // until a page says its size
}

RemoteGlobe::RemoteGlobe(const std::string& basemaps, const std::string& heights)
    : RemoteGlobe(std::make_shared<QuietHost>()) {
    if (!basemaps.empty()) {
        std::vector<TileSource> sources;
        std::vector<std::string> names;
        for (gt::TileSet& set : gt::parse_tile_sets(basemaps)) {
            names.push_back(set.name);
            sources.push_back({std::move(set), {}, {}, {}});
        }
        add_tile_sources(std::move(sources), false);
        set_layers(names);
    }
    if (!heights.empty()) {
        set_height_sources(globe_heights::parse_height_sources(heights), "");
    }
}

RemoteGlobe::~RemoteGlobe() = default;

void RemoteGlobe::check_sources(std::span<const gt::TileSet> sources, const std::string& root) {
    for (const gt::TileSet& set : sources) {
        if (set.url_template.empty() && (root.empty() || set.folder.empty())) {
            throw std::invalid_argument("the tile set " + set.name +
                                        " has no address (url_template): a globe in a page "
                                        "cannot read tiles from this computer's files");
        }
    }
}

void RemoteGlobe::check_sources(std::span<const globe_heights::HeightSource> sources) {
    for (const globe_heights::HeightSource& source : sources) {
        check_sources(std::span(&source.tile_set, 1));
    }
}

/// The camera is where the call takes it, at once: nothing here draws the way there.
void RemoteGlobe::camera_moved() {
    quiet_->clock += 1000.0;
    scene().controller.tick(quiet_->clock);
}

/// What a frame would throw away is thrown away here: there are no frames.
void RemoteGlobe::settle() {
    if (++calls_ % 64 == 0) {
        scene().gpu_lost();
    }
}

void RemoteGlobe::keep(std::size_t call, const std::string& name, const Message& bytes) {
    kept_[{call, name}] = {++serial_, bytes};
}

Message RemoteGlobe::state() {
    Message out;
    const auto add = [&out](const Message& bytes) {
        out.insert(out.end(), bytes.begin(), bytes.end());
    };
    // The tile sets before the layers that show them
    const auto entries = kept_.find({number_of<&GlobeView::load_basemap_entries>, ""});
    if (entries != kept_.end()) {
        add(entries->second.second);
    }
    add(message<&GlobeView::set_layers>(layer_names()));
    for (const std::string& name : layer_names()) {
        const auto shown = layer(name);
        add(message<&GlobeView::set_layer_visible>(name, shown->visible));
        add(message<&GlobeView::set_layer_opacity>(name, shown->opacity));
        add(message<&GlobeView::set_layer_shading>(name, shown->shading));
    }
    std::vector<const std::pair<long long, Message>*> kept;
    for (const auto& [key, value] : kept_) {
        if (key.first != number_of<&GlobeView::load_basemap_entries>) {
            kept.push_back(&value);
        }
    }
    std::sort(kept.begin(), kept.end(), [](auto* a, auto* b) { return a->first < b->first; });
    for (const auto* value : kept) {
        add(value->second);
    }
    const gs::GlobeScene& s = scene();
    add(message<&GlobeView::set_sky>(s.sky_on, std::optional(colour_text(s.sky_zenith)),
                                     std::optional(colour_text(s.sky_horizon)),
                                     std::optional(s.sky_height_scale)));
    add(message<&GlobeView::set_night_brightness>(night_brightness()));
    add(message<&GlobeView::set_sun_follows_camera>(sun_follows_camera()));
    add(message<&GlobeView::set_shadows>(shadows()));
    add(message<&GlobeView::set_shadow_distance>(shadow_distance()));
    add(message<&GlobeView::set_stars>(stars(), std::optional(star_brightness())));
    add(message<&GlobeView::set_time>(time()));
    add(message<&GlobeView::set_vertical_exaggeration>(vertical_exaggeration()));
    add(message<&GlobeView::set_terrain>(terrain()));
    add(message<&GlobeView::set_keep_north>(keep_north()));
    // The objects, as they are now
    for (const std::string& id : s.object_order) {
        const gs::SceneObject& object = s.objects.at(id);
        add(message<&GlobeView::add_object>(object.item, id));
        add(message<&GlobeView::set_object_z>(id, object.z));
        if (!object.visible) {
            add(message<&GlobeView::set_object_visible>(id, false));
        }
        if (object.highlighted) {
            add(message<&GlobeView::set_object_highlighted>(id, true));
        }
    }
    // Editing
    const ge::Editing& e = s.editing;
    std::vector<std::tuple<std::string, double, double, std::string>> handles;
    for (const ge::Handle& h : e.handles) {
        handles.emplace_back(h.handle_id, h.lon, h.lat, h.symbol);
    }
    add(message<&GlobeView::set_handles>(handles));
    add(message<&GlobeView::set_selected_handle>(e.selected));
    add(message<&GlobeView::set_fixed_handles>(
        std::vector<std::string>(e.fixed.begin(), e.fixed.end())));
    add(message<&GlobeView::set_handle_guides>(e.guides));
    add(message<&GlobeView::set_ruler_enabled>(e.ruler_on));
    if (e.ruler_step != ge::RULER_EMPTY) {
        const auto& p = e.ruler_points;
        add(message<&GlobeView::set_ruler>(p[0], p[1], p[2], p[3],
                                           e.ruler_step == ge::RULER_MEASURING));
    }
    // The camera last: it may follow an object
    add(message<&GlobeView::set_field_of_view>(field_of_view()));
    add(message<&GlobeView::set_max_distance>(max_distance()));
    add(message<&PageCalls::camera_calls>(camera_calls_));
    const gs::SavedView view = view_state();
    gs::ViewState there;
    there.lon = view.camera.lon;
    there.lat = view.camera.lat;
    there.height = view.camera.height;
    there.heading = view.camera.heading;
    there.tilt = view.camera.tilt;
    there.roll = view.camera.roll;
    there.lit = view.lit;
    add(message<&GlobeView::apply_view_state>(there));
    if (placed_) {
        const globe_camera::Pose pose = camera_pose();
        add(message<&GlobeView::set_camera_pose>(pose.eye, pose.forward, pose.cam_up));
    } else if (follow_ && !followed_object().empty()) {
        add(*follow_);
    }
    add(message<&GlobeView::set_camera_input>(camera_input()));
    return out;
}

// ----------------------------------------------------------------- what the user does

void RemoteGlobe::page_view(const PageView& view) {
    if (view.width > 0.0 && view.height > 0.0) {
        scene().resize(view.width, view.height, 1.0);
    }
    if (view.camera_calls != camera_calls_) {
        if (view.camera.lit) {
            GlobeView::set_lighting(*view.camera.lit);
        }
        return; // from before the last call that moved the camera
    }
    const std::string followed = followed_object();
    if (placed_ && !view.camera.roll.value_or(0.0)) {
        placed_ = false; // the user has moved it: it is level again
    }
    if (placed_) {
        if (view.camera.lit) {
            GlobeView::set_lighting(*view.camera.lit);
        }
        return; // the pose says more than the state does
    }
    GlobeView::apply_view_state(view.camera); // this ends following
    if (!followed.empty() && view.followed == followed) {
        GlobeView::follow_object(followed, std::nullopt, std::nullopt, std::nullopt, false, 0.0);
    } else {
        follow_.reset();
    }
}

void RemoteGlobe::page_handle(const std::string& handle_id, double lon, double lat) {
    GlobeView::move_handle(handle_id, lon, lat);
}

void RemoteGlobe::page_ruler(bool enabled, int step, const std::array<double, 4>& points) {
    GlobeView::set_ruler_enabled(enabled);
    if (step == ge::RULER_EMPTY) {
        GlobeView::clear_ruler();
    } else {
        GlobeView::set_ruler(points[0], points[1], points[2], points[3],
                             step == ge::RULER_MEASURING);
    }
}

} // namespace mapglobe::globe_remote
