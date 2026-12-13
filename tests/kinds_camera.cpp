// The "camera" and "gestures" kinds of shared cases, and the "calls" of GlobeCamera (as
// run_camera, run_gestures and CALLS in the first version's case runner).

#include "case_runner.hpp"

#include <mapglobe/core/globe_camera.hpp>

namespace cases {

namespace gc = mapglobe::globe_camera;
namespace gm = mapglobe::globe_math;
using mapglobe::Vec3;

namespace {

gc::LookAt look_at_of(const json& v) {
    return {number(v[0]), number(v[1]), number(v[2]), number(v[3]), number(v[4]), number(v[5])};
}

json look_at_json(const gc::LookAt& l) {
    return json::array({num(l.lon), num(l.lat), num(l.height), num(l.heading), num(l.tilt),
                        num(l.range_m)});
}

json state_json(const gc::CameraState& s) {
    return json{{"lon", num(s.lon)},
                {"lat", num(s.lat)},
                {"height", num(s.height)},
                {"heading", num(s.heading)},
                {"tilt", num(s.tilt)}};
}

/// apply_state with a partial state: missing keys keep the camera's value.
void apply_state_json(gc::GlobeCamera& camera, const json& state) {
    gc::CameraState s = camera.state();
    if (state.contains("lon")) s.lon = number(state["lon"]);
    if (state.contains("lat")) s.lat = number(state["lat"]);
    if (state.contains("height")) s.height = number(state["height"]);
    if (state.contains("heading")) s.heading = number(state["heading"]);
    if (state.contains("tilt")) s.tilt = number(state["tilt"]);
    camera.apply_state(s);
}

void make_camera(gc::GlobeCamera& camera, const json& c) {
    camera.set_viewport(number(c["viewport"][0]), number(c["viewport"][1]),
                        number(c["viewport"][2]));
    apply_state_json(camera, c["state"]);
}

json geodetic_or_null(const std::optional<Vec3>& p) {
    return p ? to_json(gm::point_to_geodetic(*p)) : json(nullptr);
}

json camera_values(const gc::GlobeCamera& c) {
    return json::array({num(c.lon), num(c.lat), num(c.height), num(c.heading), num(c.tilt)});
}

/// The gesture listener: counts camera_changed and lists the other calls.
class GestureListener : public gc::CameraListener {
public:
    int changes = 0;
    json events = json::array();

    void camera_changed() override { ++changes; }
    void context_menu(double x, double y) override {
        events.push_back(json::array({"context_menu", num(x), num(y)}));
    }
    void double_clicked(double x, double y) override {
        events.push_back(json::array({"double_clicked", num(x), num(y)}));
    }
    void clicked(double x, double y) override {
        events.push_back(json::array({"clicked", num(x), num(y)}));
    }
};

} // namespace

json run_camera(const json& c) {
    gc::GlobeCamera camera;
    make_camera(camera, c);
    const gc::Axes axes = camera.axes();
    const gc::NearFar nf = camera.near_far(c.value("ground_height", 0.0), c.value("max_height", 0.0));
    json rays = json::array();
    json grounds = json::array();
    for (const json& p : c["pixels"]) {
        const double x = number(p[0]);
        const double y = number(p[1]);
        rays.push_back(to_json(camera.pixel_ray(x, y).direction));
        grounds.push_back(geodetic_or_null(camera.ground_point(x, y)));
    }
    json projected = json::array();
    for (const json& p : c["points"]) {
        const gc::ScreenPoint s =
            camera.project(gm::geodetic_point(number(p[0]), number(p[1]), number(p[2])));
        projected.push_back(json::array({num(s.x), num(s.y), s.in_front}));
    }
    mapglobe::globe_terrain::HeightStore heights;
    gc::CameraListener listener;
    const gc::CameraController controller(camera, heights, listener);
    return json{{"result",
                 {{"state", state_json(camera.state())},
                  {"eye", to_json(camera.eye())},
                  {"axes",
                   {{"forward", to_json(axes.forward)},
                    {"up", to_json(axes.cam_up)},
                    {"right", to_json(axes.right)}}},
                  {"view_rotation", to_json(camera.view_rotation())},
                  {"near_far", json::array({num(nf.near_plane), num(nf.far_plane)})},
                  {"projection_gl", to_json(camera.projection_gl(nf.near_plane, nf.far_plane))},
                  {"cos_half_diagonal", num(camera.cos_half_diagonal())},
                  {"ray_directions", rays},
                  {"ground", grounds},
                  {"projected", projected},
                  {"centre_ground", geodetic_or_null(camera.centre_ground_point())},
                  {"look_at", look_at_json(controller.current_look_at())}}}};
}

json run_gestures(const json& c) {
    gc::GlobeCamera camera;
    make_camera(camera, c);
    mapglobe::globe_terrain::HeightStore heights;
    GestureListener listener;
    gc::CameraController controller(camera, heights, listener);
    const json options = c.value("options", json::object());
    controller.keep_north = options.value("keep_north", false);
    controller.double_click_zoom = options.value("double_click_zoom", true);
    controller.inertia_enabled = options.value("inertia", true);
    json outputs = json::array();
    for (const json& e : c["events"]) {
        const std::string op = e[0].get<std::string>();
        listener.changes = 0;
        json result = nullptr;
        if (op == "press") {
            controller.press(number(e[1]), number(e[2]), e[3].get<int>(), e[4].get<int>(),
                             number(e[5]));
        } else if (op == "move") {
            result = controller.move(number(e[1]), number(e[2]), number(e[3]));
        } else if (op == "release") {
            controller.release(number(e[1]), number(e[2]), e[3].get<int>(), number(e[4]));
        } else if (op == "double_click") {
            controller.double_click(number(e[1]), number(e[2]), e[3].get<int>(), number(e[4]));
        } else if (op == "wheel") {
            controller.wheel(number(e[1]), number(e[2]), number(e[3]), e[4].get<int>(),
                             number(e[5]));
        } else if (op == "key") {
            result = controller.key(e[1].get<std::string>(), e[2].get<int>(), number(e[3]));
        } else if (op == "tick") {
            result = controller.tick(number(e[1]));
        } else if (op == "run") {
            const double start = number(e[1]);
            double t = start;
            int ticks = 0;
            while (controller.is_animating() && t < start + number(e[2])) {
                t += 1.0 / 60.0;
                controller.tick(t);
                ++ticks;
            }
            result = ticks;
        } else {
            throw std::runtime_error("unknown gesture event " + op);
        }
        outputs.push_back(json{{"camera", camera_values(camera)},
                               {"result", result},
                               {"changed", listener.changes},
                               {"events", listener.events},
                               {"animating", controller.is_animating()}});
        listener.events = json::array();
    }
    return json{{"outputs", outputs}};
}

void register_globe_camera() {
    auto& t = calls();
    t["GlobeCamera.polar_weight"] = [](const json& a) { return num(gc::polar_weight(number(a[0]))); };
    t["GlobeCamera.heading_tilt_in_frame"] = [](const json& a) {
        const gc::HeadingTilt ht = gc::heading_tilt_in_frame(vec3(a[0]), vec3(a[1]), vec3(a[2]),
                                                             vec3(a[3]), vec3(a[4]), number(a[5]));
        return json::array({num(ht.heading), num(ht.tilt)});
    };
    t["GlobeCamera.pose_from_look_at"] = [](const json& a) {
        const gc::Pose p = gc::pose_from_look_at(look_at_of(a[0]));
        return json::array({to_json(p.eye), to_json(p.forward), to_json(p.cam_up)});
    };
    t["GlobeCamera.interpolate_look_at"] = [](const json& a) {
        return look_at_json(
            gc::interpolate_look_at(look_at_of(a[0]), look_at_of(a[1]), number(a[2]), number(a[3])));
    };
}

} // namespace cases
