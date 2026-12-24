// The "scene" kind of the shared cases (as run_scene in the first version's case runner):
// a script of steps on a GlobeScene with a recording host and device, and what each step
// gives.

#include "case_runner.hpp"

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace cases {

namespace gd = mapglobe::globe_device;
namespace gm = mapglobe::globe_math;
namespace gs = mapglobe::globe_scene;
namespace gt = mapglobe::globe_tiles;

namespace {

json rgba_json(const gd::Rgba& c) {
    return json::array({num(c[0]), num(c[1]), num(c[2]), num(c[3])});
}

std::string slashes(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

/// Characters, as Python's len counts them (UTF-8 code points).
std::size_t characters(const std::string& text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    }));
}

/// A Host that records the requests. The clock is set by the script ("time"); wall time
/// is fixed, so the sun is too.
class CaseHost : public gd::Host {
public:
    struct Pending {
        std::string kind;
        gd::RequestId request_id;
        int width;
        int height;
        std::string what;
    };

    double time = 0.0;
    json requests = json::array(); // what the core asked for since the last take
    std::vector<Pending> pending;  // to answer
    int redraws = 0;
    std::vector<double> delays; // request_redraw_after's, since the last delayed_frames

    double now() override { return time; }
    double wall_time() override { return 1.7e9; }
    void request_redraw() override { ++redraws; }
    void request_redraw_after(double seconds) override { delays.push_back(seconds); }

    void read_image(const std::string& path, gd::RequestId request_id, double max_size) override {
        const std::string p = slashes(path);
        requests.push_back(json::array({"read", p, num(max_size)}));
        pending.push_back({"read", request_id, 256, 256, p});
    }
    void fetch_image(const std::string& url, const std::string& user_agent,
                     const std::string& save_path, gd::RequestId request_id) override {
        requests.push_back(json::array({"fetch", url, user_agent, slashes(save_path)}));
        pending.push_back({"fetch", request_id, 256, 256, url});
    }
    void draw_symbol(gd::RequestId request_id, const std::string& name, double size,
                     const gd::Rgba& fill, const gd::Rgba& outline, double outline_width) override {
        requests.push_back(json::array(
            {"symbol", name, num(size), rgba_json(fill), rgba_json(outline), num(outline_width)}));
        const int side = static_cast<int>(std::ceil(size + 2.0 * outline_width)) + 2;
        pending.push_back({"symbol", request_id, side, side, name});
    }
    void draw_label(gd::RequestId request_id, const std::string& text, double font_size,
                    const gd::Rgba& colour, const gd::Rgba& background, double padding) override {
        requests.push_back(json::array({"label", text, num(font_size), rgba_json(colour),
                                        rgba_json(background), num(padding)}));
        std::size_t longest = 0;
        std::size_t lines = 0;
        std::size_t start = 0;
        while (true) {
            const std::size_t end = text.find('\n', start);
            const std::string line =
                text.substr(start, end == std::string::npos ? end : end - start);
            longest = std::max(longest, characters(line));
            ++lines;
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
        const int width = static_cast<int>(
            std::ceil(0.6 * font_size * static_cast<double>(longest) + 2.0 * padding));
        const int height = static_cast<int>(
            std::ceil(1.3 * font_size * static_cast<double>(lines) + 2.0 * padding));
        pending.push_back({"label", request_id, width, height, text});
    }
    void cancel_requests() override {
        requests.push_back(json::array({"cancel"}));
        pending.clear();
    }

    json take_requests() {
        json out = std::move(requests);
        requests = json::array();
        return out;
    }
};

/// Records what the scene tells its listener, in order: [method name, arguments...].
class EventLog : public gs::SceneListener {
public:
    json events = json::array();

    json take() {
        json out = std::move(events);
        events = json::array();
        return out;
    }

    void view_changed() override { events.push_back(json::array({"view_changed"})); }
    void cursor_changed() override { events.push_back(json::array({"cursor_changed"})); }
    void context_menu_requested(double x, double y, double lon, double lat, bool on_ground,
                                const std::string& object_id) override {
        events.push_back(json::array(
            {"context_menu_requested", num(x), num(y), num(lon), num(lat), on_ground, object_id}));
    }
    void double_clicked(const std::string& object_id, double lon, double lat,
                        int modifiers) override {
        events.push_back(json::array({"double_clicked", object_id, num(lon), num(lat), modifiers}));
    }
    void empty_clicked(double lon, double lat) override {
        events.push_back(json::array({"empty_clicked", num(lon), num(lat)}));
    }
    void object_hovered(const std::string& object_id, long long index) override {
        events.push_back(json::array({"object_hovered", object_id, index}));
    }
    void object_clicked(const std::string& object_id, long long index, double lon,
                        double lat) override {
        events.push_back(json::array({"object_clicked", object_id, index, num(lon), num(lat)}));
    }
    void handle_dragged(const std::string& handle_id, double lon, double lat) override {
        events.push_back(json::array({"handle_dragged", handle_id, num(lon), num(lat)}));
    }
    void handle_released(const std::string& handle_id, double lon, double lat) override {
        events.push_back(json::array({"handle_released", handle_id, num(lon), num(lat)}));
    }
    void handle_clicked(const std::string& handle_id) override {
        events.push_back(json::array({"handle_clicked", handle_id}));
    }
    void handle_drag_refused(const std::string& handle_id) override {
        events.push_back(json::array({"handle_drag_refused", handle_id}));
    }
    void ruler_changed() override { events.push_back(json::array({"ruler_changed"})); }
    void ruler_enabled_changed(bool on) override {
        events.push_back(json::array({"ruler_enabled_changed", on}));
    }
    void pointer_shape(const std::string& shape) override {
        events.push_back(json::array({"pointer_shape", shape}));
    }
};

std::vector<double> floats_of(const std::vector<std::uint8_t>& bytes) {
    std::vector<double> out(bytes.size() / 4);
    for (std::size_t i = 0; i < out.size(); ++i) {
        float f;
        std::memcpy(&f, bytes.data() + 4 * i, 4);
        out[i] = f;
    }
    return out;
}

// The layouts the cases were recorded with, where they have grown since: the columns
// added later are left out of a summary.
constexpr std::size_t RECORDED_LINE_FLOATS = 14; // without the measures
constexpr std::size_t RECORDED_MESH_BYTES = 40;  // without the measure

/// A line chunk's rows as they were recorded: its segments between two blank rows, without the
/// rows inside that are not drawn (globe_lines::LineSet: other chunks' segments, there for a
/// join).
std::vector<double> recorded_line_rows(const std::vector<double>& all) {
    constexpr std::size_t width = gd::LINE_INSTANCE_FLOATS;
    constexpr double not_a_segment = 0.5e30;
    const std::size_t count = all.size() / width;
    bool joined = false;
    for (std::size_t i = 0; i < count; ++i) {
        joined = joined || (all[i * width + 12] > not_a_segment && all[i * width] < not_a_segment);
    }
    if (!joined) {
        return all;
    }
    const std::vector<double> blank(width, static_cast<double>(1e30f));
    std::vector<double> rows = blank;
    for (std::size_t i = 0; i < count; ++i) {
        if (all[i * width + 12] < not_a_segment) {
            const auto row = all.begin() + static_cast<std::ptrdiff_t>(i * width);
            rows.insert(rows.end(), row, row + static_cast<std::ptrdiff_t>(width));
        }
    }
    rows.insert(rows.end(), blank.begin(), blank.end());
    return rows;
}

/// How many of a line draw's instances were recorded.
int recorded_instances(const gd::RecordingDevice& device, const gd::DrawCommand& d) {
    if (d.pipeline != gd::PIPELINE_LINE || !device.buffers.contains(d.instance_buffer)) {
        return d.instance_count;
    }
    const std::vector<double> all = floats_of(device.buffers.at(d.instance_buffer).second);
    const std::size_t left_out = all.size() - recorded_line_rows(all).size();
    return d.instance_count - static_cast<int>(left_out / gd::LINE_INSTANCE_FLOATS);
}

/// The floats per vertex or instance, by pipeline and role (GlobeDevice); 0: unknown.
std::size_t float_layout(int pipeline, const std::string& role) {
    if (pipeline == gd::PIPELINE_SURFACE && role == "vertex") {
        return gd::SURFACE_VERTEX_FLOATS;
    }
    if ((pipeline == gd::PIPELINE_LINE || pipeline == gd::PIPELINE_BILLBOARD) && role == "vertex") {
        return 2;
    }
    if (pipeline == gd::PIPELINE_LINE && role == "instance") {
        return gd::LINE_INSTANCE_FLOATS;
    }
    if (pipeline == gd::PIPELINE_BILLBOARD && role == "instance") {
        return gd::POINT_INSTANCE_FLOATS;
    }
    return 0;
}

/// What a frame summary says about one buffer (as buffer_summary in case_runner.py).
json buffer_summary(const gd::RecordingDevice& device, int handle, int pipeline,
                    const std::string& role) {
    const auto& [kind, data] = device.buffers.at(handle);
    json summary = {{"kind", kind}, {"bytes", data.size()}};
    if (kind == gd::BUFFER_INDEX || kind == gd::BUFFER_INDEX32) {
        const std::size_t width = kind == gd::BUFFER_INDEX ? 2 : 4;
        const std::size_t count = data.size() / width;
        long long lo = 0;
        long long hi = 0;
        long long sum = 0;
        for (std::size_t i = 0; i < count; ++i) {
            long long v = 0;
            for (std::size_t b = 0; b < width; ++b) {
                v |= static_cast<long long>(data[i * width + b]) << (8 * b);
            }
            lo = i == 0 ? v : std::min(lo, v);
            hi = i == 0 ? v : std::max(hi, v);
            sum += v;
        }
        summary["indices"] = json::array({count, lo, hi, sum});
        return summary;
    }
    if ((pipeline == gd::PIPELINE_MESH || pipeline == gd::PIPELINE_MESH_TRANSLUCENT) &&
        role == "vertex") {
        const std::size_t count = data.size() / gd::MESH_VERTEX_BYTES;
        std::vector<double> table;
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* at = data.data() + i * gd::MESH_VERTEX_BYTES;
            float f[9];
            std::memcpy(f, at, sizeof f);
            table.insert(table.end(), f, f + 9);
            table.insert(table.end(), at + 36, at + 40);
        }
        summary["bytes"] = count * RECORDED_MESH_BYTES;
        summary["columns"] = column_stats(table, 13);
        return summary;
    }
    if (pipeline == gd::PIPELINE_LINE && role == "instance" && !data.empty() &&
        data.size() % (4 * gd::LINE_INSTANCE_FLOATS) == 0) {
        const std::vector<double> all = recorded_line_rows(floats_of(data));
        const std::size_t count = all.size() / gd::LINE_INSTANCE_FLOATS;
        std::vector<double> table;
        for (std::size_t i = 0; i < count; ++i) {
            const auto row =
                all.begin() + static_cast<std::ptrdiff_t>(i * gd::LINE_INSTANCE_FLOATS);
            table.insert(table.end(), row, row + static_cast<std::ptrdiff_t>(RECORDED_LINE_FLOATS));
        }
        summary["bytes"] = count * RECORDED_LINE_FLOATS * 4;
        summary["columns"] = column_stats(table, RECORDED_LINE_FLOATS);
        return summary;
    }
    const std::size_t width = float_layout(pipeline, role);
    if (width > 0 && !data.empty() && data.size() % (4 * width) == 0) {
        summary["columns"] = column_stats(floats_of(data), width);
    }
    return summary;
}

json float_rows(const std::vector<float>& values, std::size_t width) {
    json rows = json::array();
    for (std::size_t i = 0; i + width <= values.size(); i += width) {
        json row = json::array();
        for (std::size_t k = 0; k < width; ++k) {
            row.push_back(num(values[i + k]));
        }
        rows.push_back(row);
    }
    return rows;
}

/// A frame as plain data; buffers and textures numbered in the order the frame first uses
/// them (as frame_summary in case_runner.py).
json frame_summary(const gd::RecordingDevice& device, const gd::Frame& frame, bool full) {
    std::map<int, int> buffer_numbers = {{0, 0}};
    std::map<int, int> texture_numbers = {{0, 0}};
    json buffers = json::array();
    json textures = json::array();
    auto buffer_number = [&](int handle, int pipeline, const std::string& role) {
        const auto it = buffer_numbers.find(handle);
        if (it != buffer_numbers.end()) {
            return it->second;
        }
        const int number = static_cast<int>(buffer_numbers.size());
        buffer_numbers[handle] = number;
        buffers.push_back(buffer_summary(device, handle, pipeline, role));
        return number;
    };
    auto texture_number = [&](int handle) {
        const auto it = texture_numbers.find(handle);
        if (it != texture_numbers.end()) {
            return it->second;
        }
        const int number = static_cast<int>(texture_numbers.size());
        texture_numbers[handle] = number;
        const auto& [w, h] = device.textures.at(handle);
        textures.push_back(json::array({w, h}));
        return number;
    };
    json passes = json::array();
    for (const gd::RenderPass& render_pass : frame.passes) {
        json slices = json::array();
        for (const gd::DepthSlice& slice : render_pass.slices) {
            json draws = json::array();
            for (const gd::DrawCommand& d : slice.draws) {
                const int vertex = buffer_number(d.vertex_buffer, d.pipeline, "vertex");
                const int index = buffer_number(d.index_buffer, d.pipeline, "index");
                const int texture = texture_number(d.texture);
                const int instance = buffer_number(d.instance_buffer, d.pipeline, "instance");
                draws.push_back(json::array({d.pipeline, vertex, index, d.index_count, texture,
                                             instance, recorded_instances(device, d)}));
            }
            json entry = {{"near", num(slice.near_plane)},
                          {"far", num(slice.far_plane)},
                          {"cut", json::array({num(slice.cut_near), num(slice.cut_far)})},
                          {"depth_range",
                           json::array({num(slice.depth_range[0]), num(slice.depth_range[1])})},
                          {"clear_depth", slice.clear_depth},
                          {"draws", draws}};
            if (full) {
                entry["projection"] = to_json(slice.projection);
                entry["uniforms"] = float_rows(slice.draw_uniforms, gd::DRAW_UNIFORM_FLOATS);
            }
            slices.push_back(entry);
        }
        json entry = {{"clear", rgba_json(render_pass.clear_color)}, {"slices", slices}};
        if (full) {
            json block = json::array();
            for (float v : render_pass.frame_uniforms) {
                block.push_back(num(v));
            }
            entry["frame_uniforms"] = block;
        }
        passes.push_back(entry);
    }
    json summary = {{"passes", passes}};
    if (full) {
        summary["buffers"] = buffers;
        summary["textures"] = textures;
    }
    return summary;
}

bool contains_any(const std::string& what, const json& texts) {
    for (const json& t : texts) {
        if (what.find(t.get<std::string>()) != std::string::npos) {
            return true;
        }
    }
    return false;
}

/// Answer every pending request, in the order they were made (as answer in
/// case_runner.py).
int answer(gs::GlobeScene& scene, CaseHost& host, const json& step) {
    const std::vector<CaseHost::Pending> pending = std::move(host.pending);
    host.pending.clear();
    const json missing = step.value("missing", json::array());
    const json busy = step.value("busy", json::array());
    for (const CaseHost::Pending& p : pending) {
        if (contains_any(p.what, missing)) {
            scene.image_failed(p.request_id, true, 0.0);
        } else if (contains_any(p.what, busy)) {
            scene.image_failed(p.request_id, false, step.value("retry_after", 0.0));
        } else {
            const std::uint8_t value = p.kind == "read" || p.kind == "fetch" ? 128 : 255;
            const std::vector<std::uint8_t> pixels(
                static_cast<std::size_t>(p.width) * static_cast<std::size_t>(p.height) * 4, value);
            scene.image_ready(p.request_id, p.width, p.height, pixels);
        }
    }
    return static_cast<int>(pending.size());
}

/// A step's logical pixel: x and y, or the screen position of lon, lat (height) plus dx,
/// dy.
std::pair<double, double> step_xy(const gs::GlobeScene& scene, const json& step) {
    if (step.contains("lon")) {
        const mapglobe::globe_camera::ScreenPoint s = scene.camera.project(gm::geodetic_point(
            number(step["lon"]), number(step["lat"]), step.value("height", 0.0)));
        return {s.x + step.value("dx", 0.0), s.y + step.value("dy", 0.0)};
    }
    return {number(step["x"]), number(step["y"])};
}

std::optional<std::string> optional_string(const json& step, const char* key) {
    if (step.contains(key) && !step[key].is_null()) {
        return step[key].get<std::string>();
    }
    return std::nullopt;
}

} // namespace

json run_scene(const json& c, const std::string& tile_sets_text) {
    CaseHost host;
    gs::GlobeScene scene(host);
    // The cases are the first version's frames: its poles, before the cap
    // colours and the polar layers (tests/test_tiles.cpp tests those)
    scene.surface.recorded_poles = true;
    EventLog log;
    scene.set_listener(log);
    gd::RecordingDevice device;
    const std::vector<gt::TileSet> tile_sets = gt::parse_tile_sets(tile_sets_text);
    json outputs = json::array();
    for (const json& step : c["steps"]) {
        const std::string op = step["op"].get<std::string>();
        json out = json::object();
        if (op == "time") {
            host.time = number(step["t"]);
        } else if (op == "layers") {
            std::vector<std::shared_ptr<gt::ImageryLayer>> layers;
            for (const json& name : step["names"]) {
                const gt::TileSet* ts = gt::find_tile_set(tile_sets, name.get<std::string>());
                if (!ts) {
                    throw std::invalid_argument("no tile set " + name.get<std::string>());
                }
                layers.push_back(std::make_shared<gt::ImageryLayer>(
                    name.get<std::string>(), *ts, step.value("root", std::string("tiles"))));
            }
            scene.set_layers(layers);
        } else if (op == "layer_visible") {
            scene.set_layer_visible(step["id"].get<std::string>(), step["on"].get<bool>());
        } else if (op == "layer_opacity") {
            scene.set_layer_opacity(step["id"].get<std::string>(), number(step["opacity"]));
        } else if (op == "feather") {
            scene.set_pole_feather(number(step["degrees"]));
        } else if (op == "user_agent") {
            scene.set_user_agent(step["text"].get<std::string>());
        } else if (op == "resize") {
            scene.resize(number(step["width"]), number(step["height"]), number(step["ratio"]));
        } else if (op == "view") {
            const json& s = step["state"];
            gs::ViewState state;
            auto field = [&](const char* key, std::optional<double>& value) {
                if (s.contains(key)) {
                    value = number(s[key]);
                }
            };
            field("lon", state.lon);
            field("lat", state.lat);
            field("height", state.height);
            field("heading", state.heading);
            field("tilt", state.tilt);
            if (s.contains("lit")) {
                state.lit = s["lit"].get<bool>();
            }
            scene.apply_view_state(state);
        } else if (op == "state") {
            const gs::SavedView v = scene.view_state();
            out["state"] = {{"lon", num(v.camera.lon)},       {"lat", num(v.camera.lat)},
                            {"height", num(v.camera.height)}, {"heading", num(v.camera.heading)},
                            {"tilt", num(v.camera.tilt)},     {"lit", v.lit}};
        } else if (op == "sky") {
            std::optional<double> height_scale;
            if (step.contains("height_scale") && !step["height_scale"].is_null()) {
                height_scale = number(step["height_scale"]);
            }
            scene.set_sky(step["on"].get<bool>(), optional_string(step, "zenith"),
                          optional_string(step, "horizon"), height_scale);
        } else if (op == "depth") {
            scene.set_depth_slicing(step["mode"].get<int>(), number(step["ratio"]));
        } else if (op == "download") {
            scene.set_download_enabled(step["on"].get<bool>());
        } else if (op == "select") {
            const auto nf = scene.camera.near_far(0.0, 0.0);
            scene.frame_no += 1;
            const gt::SelectionContext ctx(scene.camera, mapglobe::globe_depth::MIN_NEAR,
                                           nf.far_plane);
            json tiles = json::array();
            for (const gt::SurfaceTile* t : scene.surface.select(ctx, scene.frame_no)) {
                tiles.push_back(json::array({t->z, t->x, t->y}));
            }
            out["tiles"] = tiles;
        } else if (op == "render") {
            const gd::Frame frame = scene.render(device);
            out["frame"] = frame_summary(device, frame, step.value("full", false));
            const gs::FrameStats& s = scene.stats;
            out["stats"] =
                json::array({s.tiles, s.draws, s.slices, s.max_level, s.textures, s.loading});
            out["loading"] = scene.is_loading();
        } else if (op == "answer") {
            out["answered"] = answer(scene, host, step);
        } else if (op == "delayed_frames") {
            json delays = json::array();
            for (const double d : host.delays) {
                delays.push_back(num(d));
            }
            out["delays"] = delays;
            host.delays.clear();
        } else if (op == "missed") {
            std::vector<std::tuple<std::string, int, int, int, int>> missed;
            for (const auto& m : scene.surface.missed) {
                const auto layer = m->layer.lock();
                missed.emplace_back(layer ? layer->layer_id : std::string(), m->z, m->x, m->y,
                                    m->state);
            }
            std::sort(missed.begin(), missed.end());
            json list = json::array();
            for (const auto& [layer_id, z, x, y, state] : missed) {
                list.push_back(json::array({layer_id, z, x, y, state}));
            }
            out["missed"] = list;
        } else if (op == "lines") {
            std::vector<std::int64_t> starts;
            for (const json& s : step["starts"]) {
                starts.push_back(s.get<std::int64_t>());
            }
            scene.set_lines(step["id"].get<std::string>(), numbers(step["lons"]),
                            numbers(step["lats"]), starts, step["colour"].get<std::string>(),
                            number(step["width"]), step.value("dash", 0.0), step.value("gap", 0.0),
                            step.value("height", 0.0), step.value("densify", 0.1));
        } else if (op == "lines_visible") {
            scene.set_lines_visible(step["id"].get<std::string>(), step["on"].get<bool>());
        } else if (op == "remove_lines") {
            scene.remove_lines(step["id"].get<std::string>());
        } else if (op == "graticule") {
            scene.set_graticule(step["on"].get<bool>());
        } else if (op == "points") {
            const std::vector<double> lons = numbers(step["lons"]);
            std::vector<double> heights(lons.size(), 0.0);
            if (step.contains("heights")) {
                if (step["heights"].is_array()) {
                    heights = numbers(step["heights"]);
                } else {
                    heights.assign(lons.size(), number(step["heights"]));
                }
            }
            scene.set_points(step["id"].get<std::string>(), lons, numbers(step["lats"]), heights,
                             step["colour"].get<std::string>(), number(step["size"]),
                             step.value("outline", std::string("#ffffff")),
                             step.value("outline_width", 1.0));
        } else if (op == "object") {
            scene.add_object(make_item(step["item"]), step["id"].get<std::string>());
        } else if (op == "object_visible") {
            scene.set_object_visible(step["id"].get<std::string>(), step["on"].get<bool>());
        } else if (op == "highlight") {
            scene.set_object_highlighted(step["id"].get<std::string>(), step["on"].get<bool>());
        } else if (op == "object_z") {
            scene.set_object_z(step["id"].get<std::string>(), number(step["z"]));
        } else if (op == "remove_object") {
            scene.remove_object_id(step["id"].get<std::string>());
        } else if (op == "overlay") {
            const int width = step["width"].get<int>();
            const int height = step["height"].get<int>();
            const std::vector<std::uint8_t> pixels(
                static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 200);
            scene.set_overlay(step["name"].get<std::string>(), width, height, pixels,
                              step.value("corner", std::string("bottom-right")),
                              step.value("margin", 8.0));
        } else if (op == "press") {
            const auto [x, y] = step_xy(scene, step);
            out["result"] =
                scene.pointer_press(x, y, step["button"].get<int>(), step.value("modifiers", 0));
        } else if (op == "move") {
            const auto [x, y] = step_xy(scene, step);
            scene.pointer_move(x, y);
        } else if (op == "release") {
            const auto [x, y] = step_xy(scene, step);
            scene.pointer_release(x, y, step["button"].get<int>(), step.value("modifiers", 0));
        } else if (op == "double_click") {
            const auto [x, y] = step_xy(scene, step);
            scene.pointer_double_click(x, y, step["button"].get<int>(), step.value("modifiers", 0));
        } else if (op == "leave") {
            scene.pointer_leave();
        } else if (op == "wheel") {
            const auto [x, y] = step_xy(scene, step);
            scene.wheel(x, y, number(step["delta"]), step.value("modifiers", 0));
        } else if (op == "key") {
            out["result"] = scene.key(step["name"].get<std::string>(), step.value("modifiers", 0));
        } else if (op == "pick") {
            const auto [x, y] = step_xy(scene, step);
            const auto [object_id, index] = scene.object_at(x, y);
            out["object"] = json::array({object_id, index});
        } else if (op == "screen") {
            const mapglobe::globe_camera::ScreenPoint s = scene.camera.project(gm::geodetic_point(
                number(step["lon"]), number(step["lat"]), step.value("height", 0.0)));
            out["screen"] = json::array({num(s.x), num(s.y), s.in_front});
        } else if (op == "cursor") {
            out["cursor"] = json::array({scene.cursor_inside, scene.cursor_on_ground,
                                         num(scene.cursor_lon), num(scene.cursor_lat)});
        } else if (op == "handles") {
            std::vector<std::tuple<std::string, double, double, std::string>> handles;
            for (const json& h : step["handles"]) {
                handles.emplace_back(h[0].get<std::string>(), number(h[1]), number(h[2]),
                                     h[3].get<std::string>());
            }
            scene.set_handles(handles);
        } else if (op == "selected_handle") {
            scene.set_selected_handle(step["id"].get<std::string>());
        } else if (op == "fixed_handles") {
            scene.set_fixed_handles(step["ids"].get<std::vector<std::string>>());
        } else if (op == "guides") {
            std::vector<mapglobe::globe_editing::Guide> guides;
            for (const json& g : step["lines"]) {
                guides.emplace_back(numbers(g[0]), numbers(g[1]));
            }
            scene.set_handle_guides(guides);
        } else if (op == "ruler_enabled") {
            scene.set_ruler_enabled(step["on"].get<bool>());
        } else if (op == "set_ruler") {
            scene.set_ruler(number(step["lon1"]), number(step["lat1"]), number(step["lon2"]),
                            number(step["lat2"]), step.value("measuring", false));
        } else if (op == "ruler") {
            const auto r = scene.ruler();
            out["ruler"] = r ? json::array({num(r->lon1), num(r->lat1), num(r->lon2), num(r->lat2),
                                            num(r->distance), num(r->azimuth)})
                             : json(nullptr);
            out["measuring"] = scene.ruler_measuring();
        } else if (op == "fly_to") {
            scene.fly_to(number(step["lon"]), number(step["lat"]), number(step["range"]),
                         number(step["heading"]), number(step["tilt"]), number(step["duration"]));
        } else if (op == "zoom_to_bbox") {
            scene.zoom_to_bbox(number(step["west"]), number(step["south"]), number(step["east"]),
                               number(step["north"]));
        } else {
            throw std::invalid_argument("unknown scene op " + op);
        }
        out["events"] = log.take();
        out["requests"] = host.take_requests();
        outputs.push_back(out);
    }
    return json{{"outputs", outputs}};
}

} // namespace cases
