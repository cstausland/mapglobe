#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_view.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace mapglobe::globe_view {

namespace gs = globe_scene;
namespace gt = globe_tiles;

std::string format_lon_lat(double lon, double lat) {
    return py::fixed(std::abs(lat), 5) + "°" + (lat >= 0.0 ? "N" : "S") + "  " +
           py::fixed(std::abs(lon), 5) + "°" + (lon >= 0.0 ? "E" : "W");
}

std::string format_distance(double metres) {
    if (metres >= 100000.0) {
        // Thousands apart by spaces: "12 345 km"
        std::string digits = py::fixed(metres / 1000.0, 0);
        std::string out;
        const std::size_t n = digits.size();
        for (std::size_t i = 0; i < n; ++i) {
            out += digits[i];
            if ((n - 1 - i) % 3 == 0 && i + 1 < n) {
                out += ' ';
            }
        }
        return out + " km";
    }
    if (metres >= 1000.0) {
        return py::fixed(metres / 1000.0, 2) + " km";
    }
    return py::fixed(metres, 1) + " m";
}

/// Turns the scene's callbacks into the view's.
class GlobeView::SceneEvents : public gs::SceneListener {
public:
    explicit SceneEvents(GlobeView& view) : view_(view) {}

    void view_changed() override { view_.listener_->view_changed(); }
    void cursor_changed() override { view_.emit_status(); }
    void context_menu_requested(double x, double y, double lon, double lat, bool on_ground,
                                const std::string& object_id) override {
        if (!on_ground) {
            lon = lat = std::numeric_limits<double>::quiet_NaN();
        }
        view_.listener_->context_menu_requested(object_id, lon, lat, x, y);
    }
    void double_clicked(const std::string& object_id, double lon, double lat,
                        int modifiers) override {
        view_.listener_->double_clicked(object_id, lon, lat, modifiers);
    }
    void empty_clicked(double lon, double lat) override {
        view_.listener_->empty_clicked(lon, lat);
    }
    void object_hovered(const std::string& object_id, long long index) override {
        view_.listener_->object_hovered(object_id);
        view_.listener_->point_hovered(index >= 0 ? object_id : "", index);
    }
    void object_clicked(const std::string& object_id, long long index, double lon,
                        double lat) override {
        view_.listener_->object_clicked(object_id);
        if (index >= 0) {
            view_.listener_->point_clicked(object_id, index, lon, lat);
        }
    }
    void handle_dragged(const std::string& handle_id, double lon, double lat) override {
        view_.listener_->handle_dragged(handle_id, lon, lat);
    }
    void handle_released(const std::string& handle_id, double lon, double lat) override {
        view_.listener_->handle_released(handle_id, lon, lat);
    }
    void handle_clicked(const std::string& handle_id) override {
        view_.listener_->handle_clicked(handle_id);
    }
    void handle_drag_refused(const std::string& handle_id) override {
        view_.listener_->handle_drag_refused(handle_id);
    }
    void ruler_changed() override { view_.listener_->ruler_changed(); }
    void ruler_enabled_changed(bool on) override { view_.listener_->ruler_enabled_changed(on); }
    void pointer_shape(const std::string& shape) override { view_.listener_->pointer_shape(shape); }

private:
    GlobeView& view_;
};

GlobeView::GlobeView(std::shared_ptr<globe_device::Host> host)
    : listener_(&default_listener_), host_(std::move(host)),
      scene_(std::make_unique<gs::GlobeScene>(*host_)),
      events_(std::make_unique<SceneEvents>(*this)) {
    scene_->set_listener(*events_);
}

GlobeView::~GlobeView() = default;

void GlobeView::set_listener(GlobeViewListener* listener) {
    listener_ = listener ? listener : &default_listener_;
}

// ----------------------------------------------------------------- frames

void GlobeView::frame_drawn(double ms) {
    frame_ms_ = ms;
    frame_count_ += 1;
    emit_status();
}

const globe_device::DeviceCapabilities& GlobeView::capabilities() const {
    static const globe_device::DeviceCapabilities none;
    return none;
}

GraphicsInfo GlobeView::graphics_info() const {
    const globe_device::DeviceCapabilities& caps = capabilities();
    return {caps.backend,          caps.device,  caps.device_type,
            caps.max_texture_size, frame_count_, frame_ms_};
}

// ----------------------------------------------------------------- the globe's data

void GlobeView::set_data(const std::string& file, std::vector<std::uint8_t> bytes) {
    given_data_[file] = std::move(bytes);
}

void GlobeView::load_data(const std::string& file, DataDone done) {
    if (data_url_.empty()) {
        done({}, "no address is set for it");
        return;
    }
    host_->fetch_tile_bytes(data_url_ + file, user_agent_, globe_device::StoreTile{},
                            [done = std::move(done)](globe_device::BytesAnswer answer) {
                                if (answer.result == globe_device::BytesAnswer::Result::bytes) {
                                    done(answer.data, "");
                                } else {
                                    done({}, answer.error.empty() ? "not found" : answer.error);
                                }
                            });
}

void GlobeView::read_data(const std::string& file, std::function<void(Bytes)> use) {
    if (!data_loading_.insert(file).second) {
        return; // on its way
    }
    data_errors_.erase(file);
    // An answer that comes after the view has gone finds `alive` gone
    const DataDone done = [this, file, use = std::move(use), alive = std::weak_ptr<int>(alive_)](
                              Bytes bytes, const std::string& error) {
        if (alive.expired()) {
            return;
        }
        data_loading_.erase(file);
        if (!error.empty()) {
            data_errors_[file] = error;
        } else {
            try {
                use(bytes);
            } catch (const std::exception& e) {
                data_errors_[file] = e.what();
            }
        }
        if (data_errors_.contains(file)) {
            emit_status();
        }
        host_->request_redraw();
    };
    const auto given = given_data_.find(file);
    if (given != given_data_.end()) {
        done(given->second, "");
    } else {
        load_data(file, done);
    }
}

std::string GlobeView::data_error() const {
    std::string out;
    for (const auto& [file, error] : data_errors_) {
        out += (out.empty() ? "" : "; ") + file + ": " + error;
    }
    return out;
}

// ----------------------------------------------------------------- input

bool GlobeView::press(double x, double y, int button, int modifiers) {
    return scene_->pointer_press(x, y, button, modifiers);
}

void GlobeView::move(double x, double y) {
    scene_->pointer_move(x, y);
}

void GlobeView::release(double x, double y, int button, int modifiers) {
    scene_->pointer_release(x, y, button, modifiers);
}

void GlobeView::double_click(double x, double y, int button, int modifiers) {
    scene_->pointer_double_click(x, y, button, modifiers);
}

void GlobeView::wheel(double x, double y, double delta, int modifiers) {
    scene_->wheel(x, y, delta, modifiers);
}

bool GlobeView::key(const std::string& name, int modifiers) {
    return scene_->key(name, modifiers);
}

void GlobeView::leave() {
    scene_->pointer_leave();
}

// ----------------------------------------------------------------- tile sets and layers

std::vector<std::string> GlobeView::load_basemap_entries(const std::vector<gt::TileSet>& entries,
                                                         const std::string& root) {
    std::vector<TileSource> sources;
    for (const gt::TileSet& entry : entries) {
        sources.push_back({entry, root, {}, {}});
    }
    return add_tile_sources(std::move(sources), true);
}

std::vector<std::string> GlobeView::add_tile_sources(std::vector<TileSource> sources,
                                                     bool replace) {
    if (replace) {
        // The last list's tile sets that are not in this one go
        std::vector<std::string> names;
        for (const TileSource& source : sources) {
            names.push_back(source.tile_set.name);
        }
        const auto in = [](const std::vector<std::string>& list, const std::string& name) {
            return std::find(list.begin(), list.end(), name) != list.end();
        };
        std::erase_if(tile_sets_, [&](const auto& t) {
            return in(entry_sets_, t.first) && !in(names, t.first);
        });
        entry_sets_ = std::move(names);
    }
    std::vector<std::string> usable;
    for (TileSource& source : sources) {
        const std::string name = source.tile_set.name;
        const int set_kind = source.tile_set.kind();
        const bool shows = set_kind == gt::KIND_GEOGRAPHIC || set_kind == gt::KIND_MERCATOR;
        const auto it = std::find_if(tile_sets_.begin(), tile_sets_.end(),
                                     [&](const auto& t) { return t.first == name; });
        if (it != tile_sets_.end()) {
            it->second = std::move(source); // as a dict: the first place, the last value
        } else {
            tile_sets_.emplace_back(name, std::move(source));
        }
        if (shows) {
            usable.push_back(name);
        }
    }
    return usable;
}

const GlobeView::TileSource* GlobeView::find_tile_set(const std::string& name) const {
    for (const auto& [n, source] : tile_sets_) {
        if (n == name) {
            return &source;
        }
    }
    return nullptr;
}

std::vector<std::string> GlobeView::available_tile_sets() const {
    std::vector<std::string> out;
    for (const auto& [name, source] : tile_sets_) {
        const int kind = source.tile_set.kind();
        if (kind == gt::KIND_GEOGRAPHIC || kind == gt::KIND_MERCATOR) {
            out.push_back(name);
        }
    }
    return out;
}

std::vector<std::string> GlobeView::polar_tile_sets() const {
    std::vector<std::string> out;
    for (const auto& [name, source] : tile_sets_) {
        if (source.tile_set.kind() == gt::KIND_POLAR) {
            out.push_back(name);
        }
    }
    return out;
}

std::string GlobeView::tile_set_title(const std::string& name) const {
    const TileSource* source = find_tile_set(name);
    return source ? source->tile_set.title : "";
}

void GlobeView::set_layers(const std::vector<std::string>& names) {
    std::vector<std::shared_ptr<gt::ImageryLayer>> layers;
    std::map<std::string, std::shared_ptr<gt::ImageryLayer>> kept;
    for (const std::string& name : names) {
        const TileSource* source = find_tile_set(name);
        if (!source) {
            continue;
        }
        std::shared_ptr<gt::ImageryLayer> layer;
        // A layer is kept while its files are the same (load_basemaps() again, after
        // packages are added, gives it new ones)
        const auto old = layer_objects_.find(name);
        if (old != layer_objects_.end() && old->second->packages == source->packages &&
            old->second->cache == source->cache && old->second->root == source->root &&
            old->second->tile_set.folder == source->tile_set.folder &&
            old->second->tile_set.url_template == source->tile_set.url_template) {
            layer = old->second;
        } else {
            layer = std::make_shared<gt::ImageryLayer>(name, source->tile_set, source->root);
            layer->packages = source->packages;
            layer->cache = source->cache;
        }
        kept[name] = layer;
        layers.push_back(layer);
    }
    layer_objects_ = std::move(kept);
    scene_->set_layers(layers);
    update_attribution_overlay();
}

std::shared_ptr<gt::ImageryLayer> GlobeView::layer(const std::string& name) const {
    const auto it = layer_objects_.find(name);
    return it != layer_objects_.end() ? it->second : nullptr;
}

std::vector<std::string> GlobeView::layer_names() const {
    std::vector<std::string> out;
    for (const auto& layer : scene_->layers()) {
        out.push_back(layer->layer_id);
    }
    return out;
}

void GlobeView::set_layer_visible(const std::string& name, bool on) {
    scene_->set_layer_visible(name, on);
    update_attribution_overlay();
}

void GlobeView::set_layer_opacity(const std::string& name, double opacity) {
    scene_->set_layer_opacity(name, opacity);
}

void GlobeView::set_layer_shading(const std::string& name, double shading) {
    scene_->set_layer_shading(name, shading);
}

void GlobeView::set_pole_feather(double degrees) {
    scene_->set_pole_feather(degrees);
}

void GlobeView::set_user_agent(const std::string& user_agent) {
    scene_->set_user_agent(user_agent);
    user_agent_ = user_agent;
    if (heights_) {
        heights_->set_user_agent(user_agent);
    }
}

// ----------------------------------------------------------------- terrain

void GlobeView::set_height_sources(std::vector<globe_heights::HeightSource> sources,
                                   const std::string& root) {
    globe_heights::Heights check(*host_, sources, root, nullptr); // names once each
    height_sources_ = std::move(sources);
    heights_root_ = root;
    heights_.reset();
    if (terrain_) {
        apply_terrain();
    }
}

std::vector<std::string> GlobeView::height_sources() const {
    std::vector<std::string> names;
    for (const globe_heights::HeightSource& s : height_sources_) {
        names.push_back(s.tile_set.name);
    }
    return names;
}

std::shared_ptr<globe_heights::Heights>
GlobeView::make_height_layer(const std::vector<globe_heights::HeightSource>& sources,
                             const std::string& root,
                             std::shared_ptr<const globe_geoid::Geoid> geoid) {
    return std::make_shared<globe_heights::Heights>(*host_, sources, root, std::move(geoid));
}

const std::shared_ptr<globe_heights::Heights>& GlobeView::height_layer() {
    if (!heights_) {
        heights_ = make_height_layer(height_sources_, heights_root_, view_geoid());
        heights_->set_user_agent(user_agent_);
    }
    return heights_;
}

globe_heights::Heights& GlobeView::heights() {
    return *height_layer();
}

void GlobeView::set_terrain(bool on) {
    if (on == terrain_) {
        return;
    }
    terrain_ = on;
    apply_terrain();
}

std::shared_ptr<const globe_geoid::Geoid> GlobeView::view_geoid() {
    if (geoid_) {
        return geoid_;
    }
    return geoid_url_.empty() ? platform_geoid() : nullptr;
}

std::string GlobeView::default_geoid_url() const {
    return data_url_.empty() ? std::string() : data_url_ + globe_geoid::GEOID_FILE;
}

void GlobeView::apply_terrain() {
    std::shared_ptr<globe_heights::Heights> layer;
    if (terrain_) {
        if (height_layer()->has_geoid()) {
            layer = height_layer();
        } else {
            fetch_geoid(); // the terrain shows once it has come
        }
    }
    if (layer) {
        scene_->ground_pending = true; // busy until a frame has asked for its heights
    }
    scene_->heights.set_layer(std::move(layer), host_.get());
    host_->request_redraw();
}

void GlobeView::fetch_geoid() {
    if (geoid_loading_) {
        return;
    }
    const std::string url = geoid_url_.empty() ? default_geoid_url() : geoid_url_;
    if (url.empty()) {
        geoid_done(nullptr, "no address is set for the geoid's grid");
        return;
    }
    geoid_loading_ = true;
    geoid_error_.clear();
    host_->fetch_tile_bytes(
        url, user_agent_, globe_device::StoreTile{},
        [this, url, alive = std::weak_ptr<int>(alive_)](globe_device::BytesAnswer answer) {
            if (alive.expired()) {
                return;
            }
            if (answer.result != globe_device::BytesAnswer::Result::bytes) {
                geoid_done(nullptr, "the geoid's grid could not be fetched from " + url + ": " +
                                        (answer.error.empty() ? "not found" : answer.error));
                return;
            }
            // Decoded on the Host's pool (about 0.3 s; between frames in the browser)
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(answer.data));
            auto geoid = std::make_shared<std::shared_ptr<const globe_geoid::Geoid>>();
            auto error = std::make_shared<std::string>();
            host_->work(
                [bytes, geoid, error] {
                    try {
                        *geoid = std::make_shared<const globe_geoid::Geoid>(
                            globe_geoid::Geoid::decode(*bytes));
                    } catch (const std::exception& e) {
                        *error = e.what();
                    }
                },
                [this, url, geoid, error, alive] {
                    if (alive.expired()) {
                        return;
                    }
                    geoid_done(*geoid, error->empty() ? std::string()
                                                      : "the geoid's grid from " + url +
                                                            " is not one: " + *error);
                });
        });
}

void GlobeView::geoid_done(std::shared_ptr<const globe_geoid::Geoid> geoid,
                           const std::string& error) {
    geoid_loading_ = false;
    if (!geoid) {
        geoid_error_ = error; // terrain waits; turning it on again tries again
    } else {
        geoid_ = std::move(geoid);
        if (heights_ && !heights_->has_geoid()) {
            heights_->set_geoid(geoid_);
        }
        if (terrain_) {
            apply_terrain();
        }
    }
    host_->request_redraw();
    emit_status();
}

std::string GlobeView::attribution() const {
    std::vector<std::string> parts;
    const auto layers = scene_->layers();
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        const std::string& text = (*it)->tile_set.attribution;
        if ((*it)->visible && !text.empty() &&
            std::find(parts.begin(), parts.end(), text) == parts.end()) {
            parts.push_back(text);
        }
    }
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        out += (i ? " | " : "") + parts[i];
    }
    return out;
}

// ----------------------------------------------------------------- lines and points

void GlobeView::add_lines(const std::string& name, std::span<const double> lons,
                          std::span<const double> lats, std::span<const std::int64_t> starts,
                          const std::string& colour, double width, double dash, double gap,
                          double height, double densify) {
    const std::int64_t one_line[1] = {0};
    scene_->set_lines(name, lons, lats,
                      starts.empty() ? std::span<const std::int64_t>(one_line) : starts, colour,
                      width, dash, gap, height, densify);
}

void GlobeView::remove_lines(const std::string& name) {
    scene_->remove_lines(name);
}

void GlobeView::set_lines_visible(const std::string& name, bool on) {
    scene_->set_lines_visible(name, on);
}

void GlobeView::add_points(const std::string& name, std::span<const double> lons,
                           std::span<const double> lats, std::span<const double> heights,
                           const std::string& colour, double size,
                           const std::string& outline_colour, double outline_width) {
    const double zero[1] = {0.0};
    scene_->set_points(name, lons, lats, heights.empty() ? std::span<const double>(zero) : heights,
                       colour, size, outline_colour, outline_width);
}

void GlobeView::remove_points(const std::string& name) {
    scene_->remove_points(name);
}

void GlobeView::set_points_visible(const std::string& name, bool on) {
    scene_->set_points_visible(name, on);
}

void GlobeView::set_coastlines(bool on, const std::string& colour, double width) {
    coastlines_on_ = on;
    if (on && !scene_->lines.find({"coastlines", "", false})) {
        coastline_colour_ = colour;
        coastline_width_ = width;
        read_data(COASTLINE_FILE, [this](Bytes bytes) {
            const globe_lines::Lines lines = globe_lines::read_lines_file(bytes);
            add_lines("coastlines", lines.lons, lines.lats, lines.starts, coastline_colour_,
                      coastline_width_);
            scene_->set_lines_visible("coastlines", coastlines_on_);
        });
    }
    scene_->set_lines_visible("coastlines", on);
}

void GlobeView::set_graticule(bool on) {
    scene_->set_graticule(on);
}

// ----------------------------------------------------------------- objects

void GlobeView::add_object(const globe_objects::Item& item, const std::string& object_id) {
    scene_->add_object(item, object_id);
}

void GlobeView::remove_object_id(const std::string& object_id) {
    scene_->remove_object_id(object_id);
}

void GlobeView::set_object_visible(const std::string& object_id, bool on) {
    scene_->set_object_visible(object_id, on);
}

void GlobeView::set_object_z(const std::string& object_id, double z) {
    scene_->set_object_z(object_id, z);
}

void GlobeView::set_object_highlighted(const std::string& object_id, bool on) {
    scene_->set_object_highlighted(object_id, on);
}

void GlobeView::set_object_pose(const std::string& object_id, const globe_objects::Pose& pose) {
    scene_->set_object_pose(object_id, pose);
}

void GlobeView::set_object_poses(std::span<const std::string> object_ids,
                                 std::span<const globe_objects::Pose> poses) {
    scene_->set_object_poses(object_ids, poses);
}

void GlobeView::set_object_range(const std::string& object_id, double from, double to) {
    scene_->set_object_range(object_id, from, to);
}

void GlobeView::set_object_ranges(std::span<const std::string> object_ids,
                                  std::span<const double> froms, std::span<const double> tos) {
    scene_->set_object_ranges(object_ids, froms, tos);
}

void GlobeView::set_object_transform(const std::string& object_id,
                                     const std::optional<globe_objects::Transform>& transform) {
    scene_->set_object_transform(object_id, transform);
}

void GlobeView::set_object_transforms(std::span<const std::string> object_ids,
                                      std::span<const globe_objects::Transform> transforms) {
    scene_->set_object_transforms(object_ids, transforms);
}

void GlobeView::set_segments(const std::string& object_id,
                             std::span<const globe_objects::GeoPoint> starts,
                             std::span<const globe_objects::GeoPoint> ends,
                             std::span<const std::string> colours, double width) {
    scene_->set_segments(object_id, starts, ends, colours, width);
}

void GlobeView::set_object_points(const std::string& object_id, std::span<const double> lons,
                                  std::span<const double> lats, std::span<const double> alts) {
    scene_->set_object_points(object_id, lons, lats, alts);
}

void GlobeView::set_grid_values(const std::string& object_id, std::span<const float> levels) {
    scene_->set_grid_values(object_id, levels);
}

std::vector<std::string> GlobeView::object_ids() const {
    return scene_->object_ids();
}

std::pair<std::string, long long> GlobeView::object_at(double x, double y) const {
    return scene_->object_at(x, y);
}

void GlobeView::set_tile_download_enabled(bool on) {
    scene_->set_download_enabled(on);
}

bool GlobeView::tile_download_enabled() const {
    return scene_->surface.download_enabled;
}

// ----------------------------------------------------------------- editing

void GlobeView::set_handles(
    const std::vector<std::tuple<std::string, double, double, std::string>>& handles) {
    scene_->set_handles(handles);
}

void GlobeView::set_selected_handle(const std::string& handle_id) {
    scene_->set_selected_handle(handle_id);
}

void GlobeView::set_fixed_handles(const std::vector<std::string>& handle_ids) {
    scene_->set_fixed_handles(handle_ids);
}

void GlobeView::move_handle(const std::string& handle_id, double lon, double lat) {
    scene_->move_handle(handle_id, lon, lat);
}

void GlobeView::clear_handles() {
    scene_->clear_handles();
}

std::vector<std::string> GlobeView::handle_ids() const {
    return scene_->handle_ids();
}

bool GlobeView::handle_drag_active() const {
    return scene_->handle_drag_active();
}

void GlobeView::cancel_handle_drag() {
    scene_->cancel_handle_drag();
}

void GlobeView::set_handle_guides(std::vector<globe_editing::Guide> lines) {
    scene_->set_handle_guides(std::move(lines));
}

void GlobeView::set_ruler_enabled(bool enabled) {
    scene_->set_ruler_enabled(enabled);
}

bool GlobeView::ruler_enabled() const {
    return scene_->ruler_enabled();
}

void GlobeView::set_ruler(double lon1, double lat1, double lon2, double lat2, bool measuring) {
    scene_->set_ruler(lon1, lat1, lon2, lat2, measuring);
}

void GlobeView::start_ruler(double lon, double lat) {
    scene_->start_ruler(lon, lat);
}

void GlobeView::clear_ruler() {
    scene_->clear_ruler();
}

std::optional<globe_editing::Ruler> GlobeView::ruler() const {
    return scene_->ruler();
}

bool GlobeView::ruler_measuring() const {
    return scene_->ruler_measuring();
}

void GlobeView::ruler_escape() {
    scene_->ruler_escape();
}

// ----------------------------------------------------------------- overlays

void GlobeView::set_overlay_rgba(const std::string& name, int width, int height,
                                 std::span<const std::uint8_t> rgba, const std::string& corner,
                                 double margin) {
    scene_->set_overlay(name, width, height, rgba, corner, margin);
}

void GlobeView::remove_overlay(const std::string& name) {
    scene_->remove_overlay(name);
}

void GlobeView::set_attribution_overlay(bool on) {
    attribution_overlay_ = on;
    update_attribution_overlay();
}

void GlobeView::set_device_pixel_ratio(double ratio) {
    if (ratio > 0.0 && ratio != device_pixel_ratio_) {
        device_pixel_ratio_ = ratio;
        update_attribution_overlay();
    }
}

std::optional<LabelImage> GlobeView::attribution_image(const std::string& /*text*/,
                                                       double /*ratio*/) {
    return std::nullopt;
}

void GlobeView::update_attribution_overlay() {
    const std::string text = attribution();
    std::optional<LabelImage> image;
    if (attribution_overlay_ && !text.empty()) {
        image = attribution_image(text, device_pixel_ratio_);
    }
    if (!image) {
        scene_->remove_overlay("attribution");
        return;
    }
    set_overlay_rgba("attribution", image->width, image->height, image->rgba, "bottom-right", 0.0);
}

// ----------------------------------------------------------------- the view

void GlobeView::center_on(double lon, double lat) {
    scene_->centre_on(lon, lat);
}

void GlobeView::set_sky(bool on, const std::optional<std::string>& zenith,
                        const std::optional<std::string>& horizon,
                        std::optional<double> height_scale) {
    scene_->set_sky(on, zenith, horizon, height_scale);
}

void GlobeView::fly_to(double lon, double lat, double range_m, double heading, double tilt,
                       double duration) {
    scene_->fly_to(lon, lat, range_m, heading, tilt, duration);
}

void GlobeView::zoom_to_bbox(double west, double south, double east, double north) {
    scene_->zoom_to_bbox(west, south, east, north);
}

void GlobeView::follow_object(const std::string& object_id, std::optional<double> range_m,
                              std::optional<double> heading, std::optional<double> tilt, bool turn,
                              double duration) {
    scene_->follow_object(object_id, range_m, heading, tilt, turn, duration);
}

void GlobeView::stop_following() {
    scene_->stop_following();
}

std::string GlobeView::followed_object() const {
    return scene_->followed_object();
}

gs::SavedView GlobeView::view_state() const {
    return scene_->view_state();
}

void GlobeView::apply_view_state(const gs::ViewState& state) {
    scene_->apply_view_state(state);
}

void GlobeView::set_lighting(bool on) {
    scene_->set_lighting(on);
}

bool GlobeView::lighting() const {
    return scene_->light.lit;
}

void GlobeView::set_night_brightness(double brightness) {
    scene_->set_night_brightness(brightness);
}

double GlobeView::night_brightness() const {
    return scene_->light.night_brightness;
}

void GlobeView::set_sun_follows_camera(bool on) {
    scene_->set_sun_follows_camera(on);
}

bool GlobeView::sun_follows_camera() const {
    return scene_->light.sun_follows_camera;
}

void GlobeView::set_shadows(bool on) {
    scene_->set_shadows(on);
}

bool GlobeView::shadows() const {
    return scene_->light.shadows;
}

void GlobeView::set_shadow_distance(double metres) {
    scene_->set_shadow_distance(metres);
}

double GlobeView::shadow_distance() const {
    return scene_->light.shadow_distance;
}

void GlobeView::set_vertical_exaggeration(double factor) {
    scene_->set_vertical_exaggeration(factor);
}

double GlobeView::vertical_exaggeration() const {
    return scene_->vertical_exaggeration();
}

void GlobeView::set_field_of_view(double degrees) {
    scene_->set_field_of_view(degrees);
}

double GlobeView::field_of_view() const {
    return scene_->field_of_view();
}

void GlobeView::set_camera_pose(Vec3 eye, Vec3 forward, Vec3 up) {
    scene_->set_camera_pose(eye, forward, up);
}

globe_camera::Pose GlobeView::camera_pose() const {
    return scene_->camera_pose();
}

void GlobeView::set_camera_input(bool on) {
    scene_->set_camera_input(on);
}

bool GlobeView::camera_input() const {
    return scene_->camera_input();
}

void GlobeView::set_max_distance(double metres) {
    scene_->set_max_distance(metres);
}

double GlobeView::max_distance() const {
    return scene_->max_distance();
}

void GlobeView::set_star_rotation(std::optional<Mat3> j2000_to_ecef) {
    scene_->set_star_rotation(j2000_to_ecef);
}

void GlobeView::set_stars(bool on, std::optional<double> brightness) {
    if (on && !stars_given_) {
        read_data(STARS_FILE, [this](Bytes bytes) {
            if (!stars_given_) { // the application's own may have come first
                set_star_catalogue(globe_stars::read_catalogue(
                    std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())));
            }
        });
    }
    scene_->set_stars(on, brightness);
}

bool GlobeView::stars() const {
    return scene_->stars_on;
}

double GlobeView::star_brightness() const {
    return scene_->star_brightness;
}

void GlobeView::set_star_catalogue(const globe_stars::Catalogue& catalogue) {
    scene_->set_star_catalogue(catalogue);
    stars_given_ = true;
}

void GlobeView::set_time(std::optional<double> unix_seconds) {
    scene_->set_time(unix_seconds);
}

std::optional<double> GlobeView::time() const {
    return scene_->time();
}

void GlobeView::set_double_click_zoom(bool on) {
    scene_->controller.double_click_zoom = on;
}

void GlobeView::set_inertia(bool on) {
    scene_->controller.inertia_enabled = on;
}

void GlobeView::set_keep_north(bool on) {
    scene_->controller.keep_north = on;
}

bool GlobeView::keep_north() const {
    return scene_->controller.keep_north;
}

void GlobeView::set_depth_slicing(int mode, double max_ratio) {
    scene_->set_depth_slicing(mode, max_ratio);
}

void GlobeView::set_tile_edges(bool on) {
    scene_->show_tile_edges = on;
    host_->request_redraw();
}

bool GlobeView::is_loading() const {
    return scene_->is_loading();
}

bool GlobeView::is_busy() const {
    return scene_->is_loading() || scene_->atlas.has_pending() || scene_->heights.loading() > 0 ||
           scene_->ground_pending || scene_->atmosphere_pending() || geoid_loading_ ||
           !data_loading_.empty();
}

// ----------------------------------------------------------------- status

void GlobeView::emit_status() {
    listener_->status_changed(status_text());
}

std::string GlobeView::status_text() const {
    const gs::GlobeScene& scene = *scene_;
    const globe_camera::GlobeCamera& camera = scene.camera;
    std::vector<std::string> parts;
    if (!notice_.empty()) {
        parts.push_back(notice_);
    } else if (scene.cursor_inside && scene.cursor_on_ground) {
        std::string at = format_lon_lat(scene.cursor_lon, scene.cursor_lat);
        if (!std::isnan(scene.cursor_height)) {
            at +=
                "   " + py::fixed(scene.cursor_height, 0) + " m"; // the terrain's, above sea level
        }
        parts.push_back(at);
    } else {
        parts.push_back("-");
    }
    parts.push_back("eye " + format_distance(camera.height) + "   heading " +
                    py::fixed(camera.heading, 0) + "°   tilt " + py::fixed(camera.tilt, 0) + "°");
    const gs::FrameStats& stats = scene.stats;
    std::string tiles = std::to_string(stats.tiles) + " tiles (" + std::to_string(stats.draws) +
                        " draws), level ≤ " + std::to_string(stats.max_level) + ", " +
                        std::to_string(stats.textures) + " textures";
    if (stats.loading > 0) {
        tiles += ", loading " + std::to_string(stats.loading);
    }
    if (stats.slices > 1) {
        tiles += ", " + std::to_string(stats.slices) + " depth slices";
    }
    parts.push_back(tiles);
    if (terrain_ && geoid_loading_) {
        parts.push_back("terrain: fetching the geoid");
    } else if (terrain_ && !scene.heights.layer()) {
        parts.push_back("terrain off: " + geoid_error_);
    } else if (terrain_) {
        const globe_terrain::HeightStore& heights = scene.heights;
        std::string terrain = "terrain " + std::to_string(heights.ready_count()) + " tiles";
        if (heights.loading() > 0) {
            terrain += ", loading " + std::to_string(heights.loading());
        }
        parts.push_back(terrain);
    }
    if (!data_errors_.empty()) {
        parts.push_back("not shown: " + data_error());
    }
    const globe_device::DeviceCapabilities& caps = capabilities();
    std::string backend = caps.backend;
    if (caps.device_type == "software") {
        backend += " (software)";
    }
    parts.push_back(backend + ", " + py::fixed(frame_ms_, 1) + " ms");
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        out += (i ? "    |    " : "") + parts[i];
    }
    return out;
}

} // namespace mapglobe::globe_view
