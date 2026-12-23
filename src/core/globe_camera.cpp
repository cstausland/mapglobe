#include <mapglobe/core/globe_camera.hpp>

#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace mapglobe::globe_camera {

namespace gm = globe_math;

double polar_weight(double latitude) {
    double s = (latitude - POLAR_START) / (POLAR_FULL - POLAR_START);
    s = std::max(0.0, std::min(1.0, s));
    return s * s * (3.0 - 2.0 * s);
}

HeadingTilt heading_tilt_in_frame(Vec3 forward, Vec3 cam_up, Vec3 east, Vec3 north, Vec3 up,
                                  double fallback_heading) {
    const double fu = dot(forward, up);
    const double tilt = py::degrees(std::acos(std::max(-1.0, std::min(1.0, -fu))));
    const double t = py::radians(tilt);
    const Vec3 horizontal = std::sin(t) * forward + std::cos(t) * cam_up;
    const double he = dot(horizontal, east);
    const double hn = dot(horizontal, north);
    if (he * he + hn * hn < 1e-20) {
        return {fallback_heading, tilt};
    }
    return {py::mod(py::degrees(std::atan2(he, hn)), 360.0), tilt};
}

HeadingTiltRoll heading_tilt_roll_in_frame(Vec3 forward, Vec3 cam_up, Vec3 east, Vec3 north,
                                           Vec3 up, double fallback_heading) {
    // The level camera's up: square to forward, in the upright plane through it
    Vec3 level_up = up - forward * dot(forward, up);
    const double s = norm(level_up);
    // The tilt from the sine too: near straight down or up, acos alone loses it
    const double tilt = py::degrees(std::atan2(s, -dot(forward, up)));
    if (s < 1e-9) {
        // Straight down or up: the heading from the camera's up, no roll
        const HeadingTilt ht =
            heading_tilt_in_frame(forward, cam_up, east, north, up, fallback_heading);
        return {ht.heading, tilt, 0.0};
    }
    level_up = level_up / s;
    const Vec3 level_right = cross(forward, level_up);
    const HeadingTilt ht =
        heading_tilt_in_frame(forward, level_up, east, north, up, fallback_heading);
    const double roll = py::degrees(std::atan2(dot(cam_up, level_right), dot(cam_up, level_up)));
    return {ht.heading, tilt, roll};
}

Pose pose_from_look_at(const LookAt& look) {
    const Vec3 target = gm::geodetic_point(look.lon, look.lat, look.height);
    const gm::Enu enu = gm::enu_axes(look.lon, look.lat);
    const double h = py::radians(look.heading);
    const double t = py::radians(look.tilt);
    const Vec3 horizontal = std::sin(h) * enu.east + std::cos(h) * enu.north;
    const Vec3 forward = std::sin(t) * horizontal - std::cos(t) * enu.up;
    const Vec3 cam_up = std::cos(t) * horizontal + std::sin(t) * enu.up;
    return {target - forward * look.range_m, forward, cam_up};
}

LookAt interpolate_look_at(const LookAt& a, const LookAt& b, double s, double hop_range) {
    const double lon = a.lon + gm::wrap_180(b.lon - a.lon) * s;
    const double lat = a.lat + (b.lat - a.lat) * s;
    const double height = a.height + (b.height - a.height) * s;
    const double heading = py::mod(a.heading + gm::wrap_180(b.heading - a.heading) * s, 360.0);
    const double tilt = a.tilt + (b.tilt - a.tilt) * s;
    double log_range = std::log(a.range_m) * (1.0 - s) + std::log(b.range_m) * s;
    if (hop_range > 0.0) {
        const double middle = 0.5 * (std::log(a.range_m) + std::log(b.range_m));
        const double lift = std::log(hop_range) - middle;
        if (lift > 0.0) {
            log_range += lift * std::sin(std::numbers::pi * s);
        }
    }
    return {gm::wrap_lon(lon), lat, height, heading, tilt, std::exp(log_range)};
}

// ----------------------------------------------------------------- GlobeCamera

void GlobeCamera::set_viewport(double width, double height_px, double ratio) {
    view_width = std::max(width, 1.0);
    view_height = std::max(height_px, 1.0);
    pixel_ratio = std::max(ratio, 0.1);
}

double GlobeCamera::aspect() const {
    return view_width / view_height;
}

double GlobeCamera::tan_half_fov() const {
    return std::tan(py::radians(fov_y) * 0.5);
}

Vec3 GlobeCamera::eye() const {
    return gm::geodetic_point(lon, lat, height);
}

Axes GlobeCamera::axes() const {
    const gm::Enu enu = gm::enu_axes(lon, lat);
    const double h = py::radians(heading);
    const double t = py::radians(tilt);
    const Vec3 horizontal = std::sin(h) * enu.east + std::cos(h) * enu.north;
    const Vec3 forward = std::sin(t) * horizontal - std::cos(t) * enu.up;
    const Vec3 cam_up = std::cos(t) * horizontal + std::sin(t) * enu.up;
    const Vec3 right = cross(forward, cam_up);
    if (roll == 0.0) {
        return {forward, cam_up, right};
    }
    // Turned about forward: the right side lowered
    const double r = py::radians(roll);
    return {forward, std::cos(r) * cam_up + std::sin(r) * right,
            std::cos(r) * right - std::sin(r) * cam_up};
}

void GlobeCamera::set_pose(Vec3 eye_point, Vec3 forward, Vec3 cam_up, bool keep_height) {
    const gm::Geodetic g = gm::point_to_geodetic(eye_point);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const HeadingTilt ht =
        heading_tilt_in_frame(forward, cam_up, enu.east, enu.north, enu.up, heading);
    lon = gm::wrap_lon(g.lon);
    lat = g.lat;
    if (!keep_height) {
        height = g.height;
    }
    heading = ht.heading;
    tilt = ht.tilt;
    roll = 0.0;
}

void GlobeCamera::set_pose_with_roll(Vec3 eye_point, Vec3 forward, Vec3 cam_up) {
    const gm::Geodetic g = gm::point_to_geodetic(eye_point);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const HeadingTiltRoll htr =
        heading_tilt_roll_in_frame(forward, cam_up, enu.east, enu.north, enu.up, heading);
    lon = gm::wrap_lon(g.lon);
    lat = g.lat;
    height = g.height;
    heading = htr.heading;
    tilt = htr.tilt;
    roll = htr.roll;
}

Pose GlobeCamera::pose() const {
    const Axes a = axes();
    return {eye(), a.forward, a.cam_up};
}

Mat3 GlobeCamera::view_rotation() const {
    const Axes a = axes();
    return Mat3::rows(a.right, a.cam_up, -a.forward);
}

NearFar GlobeCamera::near_far(double ground_height, double max_height,
                              double nearest_ground) const {
    const Vec3 e = eye();
    const double distance = norm(e);
    const double above_ground = std::max(height - ground_height, 0.01);
    const double near_plane = std::max(0.5 * std::min(above_ground, nearest_ground), 0.1);
    const double surface = norm(gm::geodetic_point(lon, lat, 0.0));
    const double horizon = std::sqrt(std::max(distance * distance - surface * surface, 1.0));
    const double reach = std::sqrt(max_height * (2.0 * gm::WGS84_A + max_height));
    const double far_plane = (horizon + reach) * 1.1 + 100.0;
    return {near_plane, std::max(far_plane, near_plane * 2.0)};
}

double GlobeCamera::cos_half_diagonal() const {
    const double th = tan_half_fov();
    const double tan_diagonal = th * std::sqrt(1.0 + aspect() * aspect());
    return 1.0 / std::sqrt(1.0 + tan_diagonal * tan_diagonal);
}

Mat4 GlobeCamera::projection_gl(double z_near, double z_far) const {
    return gm::perspective_gl(fov_y, aspect(), z_near, z_far);
}

Ray GlobeCamera::pixel_ray(double x, double y) const {
    const Axes a = axes();
    const double th = tan_half_fov();
    const double nx = 2.0 * x / view_width - 1.0;
    const double ny = 1.0 - 2.0 * y / view_height;
    const Vec3 d = a.forward + a.right * (nx * th * aspect()) + a.cam_up * (ny * th);
    return {eye(), d / norm(d)};
}

std::optional<Vec3> GlobeCamera::ground_point(double x, double y) const {
    const Ray ray = pixel_ray(x, y);
    const double t = gm::ray_ellipsoid(ray.origin, ray.direction, 0.0);
    if (t < 0.0) {
        return std::nullopt;
    }
    return ray.origin + ray.direction * t;
}

std::optional<Vec3> GlobeCamera::centre_ground_point() const {
    return ground_point(view_width * 0.5, view_height * 0.5);
}

ScreenPoint GlobeCamera::project(Vec3 point) const {
    const Vec3 v = view_rotation() * (point - eye());
    if (v.z >= -1e-9) {
        return {0.0, 0.0, false};
    }
    const double th = tan_half_fov();
    const double nx = (v.x / -v.z) / (th * aspect());
    const double ny = (v.y / -v.z) / th;
    return {(nx + 1.0) * 0.5 * view_width, (1.0 - ny) * 0.5 * view_height, true};
}

LookAt GlobeCamera::look_at(Vec3 target) const {
    const gm::Geodetic g = gm::point_to_geodetic(target);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const Axes a = axes();
    const HeadingTilt ht =
        heading_tilt_in_frame(a.forward, a.cam_up, enu.east, enu.north, enu.up, heading);
    const double range_m = norm(eye() - target);
    return {g.lon, g.lat, g.height, ht.heading, ht.tilt, std::max(range_m, 0.01)};
}

CameraState GlobeCamera::state() const {
    return {lon, lat, height, heading, tilt, roll};
}

void GlobeCamera::apply_state(const CameraState& s) {
    lon = gm::wrap_lon(s.lon);
    lat = std::max(-90.0, std::min(90.0, s.lat));
    height = s.height;
    heading = py::mod(s.heading, 360.0);
    tilt = std::max(0.0, std::min(175.0, s.tilt));
    roll = s.roll == 0.0 ? 0.0 : py::mod(s.roll + 180.0, 360.0) - 180.0;
}

// ----------------------------------------------------------------- CameraController

CameraController::CameraController(GlobeCamera& camera_, const globe_terrain::HeightStore& heights_,
                                   CameraListener& listener_)
    : camera(camera_), heights(heights_), listener(&listener_) {}

bool CameraController::is_animating() const {
    return flight.has_value() || inertia_axis.has_value() || std::abs(wheel_remaining) > 1e-4 ||
           (follow && follow->arrival);
}

bool CameraController::is_dragging() const {
    return mode != MODE_NONE;
}

void CameraController::stop_animations() {
    flight.reset();
    inertia_axis.reset();
    wheel_remaining = 0.0;
    last_tick = -1.0;
}

void CameraController::cancel() {
    stop_animations();
    follow.reset();
    end_drag();
}

std::optional<Vec3> CameraController::ground_point(double x, double y) const {
    return listener->ground_point(camera, x, y);
}

std::optional<Vec3> CameraController::centre_ground_point() const {
    return ground_point(camera.view_width * 0.5, camera.view_height * 0.5);
}

double CameraController::ground_height(double lon, double lat) const {
    const double h = listener->ground_height(lon, lat);
    return std::isnan(h) ? heights.ground_height(lon, lat) : h;
}

void CameraController::take_camera() {
    camera.roll = 0.0;
    placed = false;
}

bool CameraController::keep_above_ground() {
    if (placed || !heights.layer()) {
        return false;
    }
    const double lowest = ground_height(camera.lon, camera.lat) + camera.min_height;
    if (!(camera.height < lowest)) {
        return false;
    }
    camera.height = lowest;
    return true;
}

void CameraController::press(double x, double y, int button, int modifiers, double /*now*/) {
    if (input_enabled) {
        stop_animations();
    }
    press_button = button;
    press_x = x;
    press_y = y;
    last_x = x;
    last_y = y;
    moved = false;
    mode = MODE_NONE;
    if (!input_enabled) {
        return; // clicks and the context menu only
    }
    if (button == BUTTON_LEFT) {
        if (modifiers & MOD_CTRL) {
            mode = MODE_LOOK;
        } else if (modifiers & MOD_SHIFT) {
            begin_orbit();
        } else {
            begin_pan(x, y);
        }
    } else if (button == BUTTON_MIDDLE) {
        begin_orbit();
    } else if (button == BUTTON_RIGHT) {
        mode = MODE_ZOOM;
        zoom_anchor = ground_point(x, y);
    }
}

bool CameraController::move(double x, double y, double now) {
    if (press_button != 0 && std::abs(x - press_x) + std::abs(y - press_y) > 3.0) {
        moved = true; // not a click (with the camera input off too)
    }
    if (mode == MODE_NONE) {
        return false;
    }
    const double dx = x - last_x;
    const double dy = y - last_y;
    last_x = x;
    last_y = y;
    if (follow && (mode == MODE_PAN || mode == MODE_LOOK)) {
        // A click keeps the following; a drag ends it
        if (!moved) {
            return false;
        }
        stop_following();
    }
    if (mode == MODE_ZOOM && !moved) {
        return false;
    }
    if (camera.roll != 0.0) {
        // The first move levels the camera, its line of sight kept; a pan or a zoom takes
        // hold of the ground again where the cursor is in the level view
        take_camera();
        if (mode == MODE_PAN) {
            begin_pan(x, y);
            listener->camera_changed();
            return true;
        }
        if (mode == MODE_ZOOM) {
            zoom_anchor = ground_point(press_x, press_y);
        }
    }
    take_camera();
    if (mode == MODE_PAN) {
        drag_pan(x, y, now);
    } else if (mode == MODE_ORBIT && follow) {
        orbit_following(-dx * std::numbers::pi / camera.view_width,
                        -dy * 0.5 * std::numbers::pi / camera.view_height);
    } else if (mode == MODE_ORBIT) {
        orbit(*pivot, -dx * std::numbers::pi / camera.view_width,
              -dy * 0.5 * std::numbers::pi / camera.view_height);
    } else if (mode == MODE_LOOK) {
        drag_look(dx, dy);
    } else if (mode == MODE_ZOOM) {
        if (follow) {
            zoom_following(-dy * 0.01);
        } else {
            zoom_toward(zoom_anchor, -dy * 0.01, press_x, press_y); // up = zoom in
        }
    }
    keep_above_ground();
    listener->camera_changed();
    return true;
}

void CameraController::release(double x, double y, int button, double now) {
    if (button != press_button) {
        return;
    }
    const int was = mode;
    mode = MODE_NONE;
    press_button = 0;
    if (was == MODE_PAN && inertia_enabled) {
        start_inertia(now);
    }
    if (button == BUTTON_RIGHT && !moved) {
        listener->context_menu(x, y);
    } else if (button == BUTTON_LEFT && !moved) {
        listener->clicked(x, y);
    }
}

void CameraController::double_click(double x, double y, int button, double now) {
    if (input_enabled) {
        stop_animations();
    }
    mode = MODE_NONE;
    press_button = button; // the release that follows is ignored
    moved = true;
    if (button == BUTTON_LEFT) {
        const std::optional<Vec3> point = ground_point(x, y);
        if (!point) {
            return;
        }
        listener->double_clicked(x, y);
        if (double_click_zoom && input_enabled) {
            fly_to_point(*point, 0.5, now);
        }
    } else if (button == BUTTON_RIGHT && input_enabled) {
        if (follow) {
            wheel_remaining -= std::log(2.0); // twice as far from the followed point
            listener->camera_changed();
            return;
        }
        const LookAt start = current_look_at();
        LookAt end = start;
        end.range_m = std::min(start.range_m * 2.0, camera.max_distance * 0.5);
        start_flight(start, end, now, 0.6, 0.0);
    }
}

void CameraController::wheel(double x, double y, double delta, int modifiers, double /*now*/) {
    if (!input_enabled) {
        return;
    }
    take_camera();
    flight.reset();
    inertia_axis.reset();
    const double notches = delta / 120.0;
    if (modifiers & MOD_SHIFT) {
        const std::optional<Vec3> centre = centre_ground_point();
        if (follow) {
            orbit_following(0.0, notches * py::radians(5.0));
            listener->camera_changed();
        } else if (centre) {
            orbit(*centre, 0.0, notches * py::radians(5.0));
            keep_above_ground();
            listener->camera_changed();
        }
        return;
    }
    wheel_anchor = ground_point(x, y);
    wheel_x = x;
    wheel_y = y;
    wheel_remaining += notches * 0.30;
    listener->camera_changed();
}

namespace {

// How far fingers move (pixels) before it is decided what they do, and how far they turn
// before the globe turns with them: nobody pinches without turning a little
constexpr double FINGERS_DECIDE = 8.0;
constexpr double FINGERS_TURN = 10.0; // degrees

double finger_distance(const TouchPoint& a, const TouchPoint& b) {
    return std::max(std::hypot(b.x - a.x, b.y - a.y), 1.0);
}

double finger_angle(const TouchPoint& a, const TouchPoint& b) {
    return std::atan2(b.y - a.y, b.x - a.x);
}

/// What two fingers do, from how each has moved since they came down.
TwoFingers::Doing fingers_doing(const TwoFingers& f, const TouchPoint& a, const TouchPoint& b) {
    const double ax = a.x - f.start[0].x;
    const double ay = a.y - f.start[0].y;
    const double bx = b.x - f.start[1].x;
    const double by = b.y - f.start[1].y;
    const double more = std::max(std::hypot(ax, ay), std::hypot(bx, by));
    const double less = std::min(std::hypot(ax, ay), std::hypot(bx, by));
    if (more < FINGERS_DECIDE || (less < 0.3 * more && more < 2.0 * FINGERS_DECIDE)) {
        return TwoFingers::Doing::undecided; // the other one may still follow
    }
    const bool together = ay * by > 0.0 && less > 0.4 * more;
    const bool upright = std::abs(ay) > 1.5 * std::abs(ax) && std::abs(by) > 1.5 * std::abs(bx);
    return together && upright ? TwoFingers::Doing::tilting : TwoFingers::Doing::holding;
}

} // namespace

void CameraController::begin_two_fingers(const TouchPoint& a, const TouchPoint& b) {
    end_drag();
    if (!input_enabled) {
        return;
    }
    stop_animations();
    mode = MODE_TWO_FINGERS;
    two_fingers = TwoFingers{};
    two_fingers->start[0] = two_fingers->last[0] = a;
    two_fingers->start[1] = two_fingers->last[1] = b;
}

bool CameraController::move_two_fingers(const TouchPoint& a, const TouchPoint& b) {
    if (mode != MODE_TWO_FINGERS || !two_fingers) {
        return false;
    }
    TwoFingers& f = *two_fingers;
    if (f.doing == TwoFingers::Doing::undecided) {
        f.doing = fingers_doing(f, a, b);
        if (f.doing == TwoFingers::Doing::undecided) {
            return false;
        }
        take_camera();
        if (f.doing == TwoFingers::Doing::holding) {
            // The ground that was between them when they came down
            f.anchor = ground_point((f.start[0].x + f.start[1].x) * 0.5,
                                    (f.start[0].y + f.start[1].y) * 0.5);
        } else {
            f.anchor = centre_ground_point();
            f.last[0] = a;
            f.last[1] = b;
        }
    }
    take_camera();
    if (f.doing == TwoFingers::Doing::tilting) {
        // As the middle button, but twice as fast (a phone is small): up tilts towards the
        // horizon
        const double dy = (a.y + b.y - f.last[0].y - f.last[1].y) * 0.5;
        const double angle = -dy * std::numbers::pi / camera.view_height;
        if (follow) {
            orbit_following(0.0, angle);
        } else if (f.anchor) {
            orbit(*f.anchor, 0.0, angle);
        } else {
            camera.tilt = std::max(0.0, std::min(175.0, camera.tilt + py::degrees(angle)));
        }
    } else {
        const double log_factor =
            std::log(finger_distance(a, b) / finger_distance(f.last[0], f.last[1]));
        double turn = std::remainder(finger_angle(a, b) - finger_angle(f.last[0], f.last[1]),
                                     2.0 * std::numbers::pi);
        f.turned += turn;
        if (!f.turning) {
            f.turning = std::abs(f.turned) > py::radians(FINGERS_TURN);
            turn = 0.0;
        }
        if (follow) {
            if (turn != 0.0) {
                orbit_following(turn, 0.0);
            }
            zoom_following(log_factor);
        } else {
            if (turn != 0.0 && f.anchor) {
                orbit(*f.anchor, turn, 0.0);
            }
            zoom_toward(f.anchor, log_factor, (a.x + b.x) * 0.5, (a.y + b.y) * 0.5);
        }
    }
    f.last[0] = a;
    f.last[1] = b;
    keep_above_ground();
    listener->camera_changed();
    return true;
}

void CameraController::end_drag() {
    mode = MODE_NONE;
    press_button = 0;
    two_fingers.reset();
}

bool CameraController::key(const std::string& name, int modifiers, double now) {
    if (!input_enabled) {
        return false;
    }
    if (name == "Escape") {
        cancel();
        return true;
    }
    double dx = 0.0;
    double dy = 0.0;
    if (name == "Left") {
        dx = -1.0;
    } else if (name == "Right") {
        dx = 1.0;
    } else if (name == "Up") {
        dy = 1.0;
    } else if (name == "Down") {
        dy = -1.0;
    }
    if (dx != 0.0 || dy != 0.0) {
        stop_animations();
        take_camera();
        if (modifiers & MOD_SHIFT) {
            const std::optional<Vec3> centre = centre_ground_point();
            if (follow) {
                orbit_following(-dx * py::radians(10.0), dy * py::radians(5.0));
            } else if (centre) {
                orbit(*centre, -dx * py::radians(10.0), dy * py::radians(5.0));
            }
        } else if (modifiers & MOD_CTRL) {
            stop_following();
            camera.heading = py::mod(camera.heading + dx * 5.0, 360.0);
            camera.tilt = std::max(0.0, std::min(175.0, camera.tilt + dy * 5.0));
        } else {
            stop_following();
            key_pan(dx, dy);
        }
        keep_above_ground();
        listener->camera_changed();
        return true;
    }
    if (name == "Plus" || name == "PageUp" || name == "Minus" || name == "PageDown") {
        take_camera();
        wheel_anchor = centre_ground_point();
        wheel_x = camera.view_width * 0.5;
        wheel_y = camera.view_height * 0.5;
        if (name == "Plus" || name == "PageUp") {
            wheel_remaining += 0.5;
        } else {
            wheel_remaining -= 0.5;
        }
        listener->camera_changed();
        return true;
    }
    if (name == "N") {
        reset_view(true, false, now);
        return true;
    }
    if (name == "U") {
        reset_view(false, true, now);
        return true;
    }
    if (name == "R") {
        reset_view(true, true, now);
        return true;
    }
    return false;
}

// ----------------------------------------------------------------- animation

namespace {

bool same_state(const CameraState& a, const CameraState& b) {
    return a.lon == b.lon && a.lat == b.lat && a.height == b.height && a.heading == b.heading &&
           a.tilt == b.tilt && a.roll == b.roll;
}

/// How long a flight over an arc of this many metres takes, when nothing says; and how
/// high it hops.
double flight_duration(double arc) {
    return 0.8 + 1.4 * std::min(1.0, arc / 4.0e6);
}

double hop_of(double arc) {
    return std::min(arc * 0.8, 2.0e7);
}

} // namespace

bool CameraController::tick(double now) {
    if (!is_animating()) {
        last_tick = -1.0;
        if (!follow) {
            return false;
        }
        // Where the followed point is now
        const CameraState before = camera.state();
        place_following();
        return !same_state(before, camera.state());
    }
    double dt = 1.0 / 60.0;
    if (last_tick >= 0.0) {
        dt = std::max(0.0, std::min(0.1, now - last_tick));
    }
    last_tick = now;
    if (follow) {
        if (std::abs(wheel_remaining) > 1e-4) {
            double step = wheel_remaining * (1.0 - std::exp(-dt / 0.06));
            if (std::abs(wheel_remaining - step) < 2e-3) {
                step = wheel_remaining;
            }
            wheel_remaining -= step;
            zoom_following(step);
        }
        LookAt look = followed_look_at();
        if (follow->arrival) {
            const Flight& f = *follow->arrival;
            double s = 1.0;
            if (f.duration > 0.0) {
                s = std::max(0.0, std::min(1.0, (now - f.start_time) / f.duration));
            }
            look = interpolate_look_at(f.start, look, s * s * (3.0 - 2.0 * s), f.hop_range);
            if (s >= 1.0) {
                follow->arrival.reset();
            }
        }
        place_looking_at(look);
        if (!is_animating()) {
            last_tick = -1.0;
        }
        return true;
    }
    if (flight) {
        const Flight& f = *flight;
        double s = 1.0;
        if (f.duration > 0.0) {
            s = std::max(0.0, std::min(1.0, (now - f.start_time) / f.duration));
        }
        const double eased = s * s * (3.0 - 2.0 * s);
        const LookAt look = interpolate_look_at(f.start, f.end, eased, f.hop_range);
        const Pose pose = pose_from_look_at(look);
        camera.set_pose(pose.eye, pose.forward, pose.cam_up, false);
        if (s >= 1.0) {
            flight.reset();
        }
    }
    if (inertia_axis) {
        shift_view(*inertia_axis, inertia_speed * dt);
        inertia_speed *= std::exp(-dt / 0.35);
        if (inertia_speed < inertia_min_speed) {
            inertia_axis.reset();
        }
    }
    if (std::abs(wheel_remaining) > 1e-4) {
        double step = wheel_remaining * (1.0 - std::exp(-dt / 0.06));
        if (std::abs(wheel_remaining - step) < 2e-3) {
            step = wheel_remaining;
        }
        zoom_toward(wheel_anchor, step, wheel_x, wheel_y);
        wheel_remaining -= step;
    }
    keep_above_ground();
    if (!is_animating()) {
        last_tick = -1.0;
    }
    return true;
}

void CameraController::start_flight(const LookAt& start, const LookAt& end, double now,
                                    double duration, double hop_range) {
    take_camera(); // a flight is level
    follow.reset();
    inertia_axis.reset();
    wheel_remaining = 0.0;
    last_tick = -1.0;
    if (duration <= 0.0) {
        const Pose pose = pose_from_look_at(end);
        camera.set_pose(pose.eye, pose.forward, pose.cam_up, false);
        listener->camera_changed();
        return;
    }
    flight = Flight{start, end, now, duration, hop_range};
    listener->camera_changed();
}

void CameraController::fly_to_look_at(const LookAt& end, double now, double duration) {
    const LookAt start = current_look_at();
    const double arc = gm::geodesic_angle(start.lon, start.lat, end.lon, end.lat) * gm::WGS84_A;
    if (duration < 0.0) {
        duration = flight_duration(arc);
    }
    start_flight(start, end, now, duration, hop_of(arc));
}

void CameraController::fly_to_point(Vec3 point, double range_factor, double now) {
    const LookAt start = current_look_at();
    const gm::Geodetic g = gm::point_to_geodetic(point);
    const double range_m = norm(camera.eye() - point) * range_factor;
    const LookAt end{g.lon, g.lat, g.height, start.heading, start.tilt,
                     std::max(range_m, camera.min_height * 2.0)};
    start_flight(start, end, now, 0.7, 0.0);
}

void CameraController::reset_view(bool north_up, bool look_down, double now) {
    const LookAt start = current_look_at();
    LookAt end = start;
    if (north_up) {
        end.heading = 0.0;
    }
    if (look_down) {
        end.tilt = 0.0;
    }
    start_flight(start, end, now, 0.6, 0.0);
}

LookAt CameraController::current_look_at() const {
    const std::optional<Vec3> target = centre_ground_point();
    if (target) {
        return camera.look_at(*target);
    }
    const double ground = ground_height(camera.lon, camera.lat);
    return {camera.lon, camera.lat, ground, camera.heading, 0.0,
            std::max(camera.height - ground, 1.0)};
}

// ----------------------------------------------------------------- following

void CameraController::start_following(const FollowTarget& target, std::optional<double> heading,
                                       std::optional<double> tilt, std::optional<double> range_m,
                                       bool turning, double now, double duration) {
    const LookAt start = current_look_at();
    stop_animations();
    take_camera();    // following is level
    mode = MODE_NONE; // a drag ends
    const Vec3 point = gm::geodetic_point(target.lon, target.lat, target.height);
    const LookAt seen = camera.look_at(point);
    Follow f;
    f.target = target;
    f.turning = turning;
    f.heading =
        py::mod(heading ? *heading : seen.heading - (turning ? target.heading : 0.0), 360.0);
    f.tilt = tilt ? *tilt : std::max(0.0, std::min(max_orbit_tilt, seen.tilt));
    f.range_m = std::min(range_m ? *range_m : seen.range_m,
                         std::max(camera.min_height, camera.max_distance - norm(point)));
    follow = f;
    const LookAt end = followed_look_at();
    const double arc = gm::geodesic_angle(start.lon, start.lat, end.lon, end.lat) * gm::WGS84_A;
    if (duration < 0.0) {
        duration = flight_duration(arc);
    }
    if (duration > 0.0) {
        follow->arrival = Flight{start, end, now, duration, hop_of(arc)};
    } else {
        place_following();
    }
    listener->camera_changed();
}

void CameraController::stop_following() {
    follow.reset();
}

LookAt CameraController::followed_look_at() const {
    const Follow& f = *follow;
    const double heading = f.turning ? py::mod(f.heading + f.target.heading, 360.0) : f.heading;
    return {f.target.lon, f.target.lat, f.target.height, heading, f.tilt, f.range_m};
}

void CameraController::place_following() {
    if (follow->arrival) {
        return; // the tick places it on the way there
    }
    place_looking_at(followed_look_at());
}

void CameraController::place_looking_at(const LookAt& look) {
    const Pose pose = pose_from_look_at(look);
    camera.set_pose(pose.eye, pose.forward, pose.cam_up, false);
    // Aimed at the target from the eye: the heading from the forward's own horizontal
    // part, unless it looks (almost) straight down or up, where the eye's up is the
    // target's and set_pose's heading stands
    const gm::Enu enu = gm::enu_axes(camera.lon, camera.lat);
    const double fu = dot(pose.forward, enu.up);
    const double he = dot(pose.forward, enu.east);
    const double hn = dot(pose.forward, enu.north);
    if (he * he + hn * hn > 1e-12) {
        camera.heading = py::mod(py::degrees(std::atan2(he, hn)), 360.0);
    }
    camera.tilt = py::degrees(std::acos(std::max(-1.0, std::min(1.0, -fu))));
    keep_above_ground();
}

void CameraController::orbit_following(double heading_angle, double tilt_angle) {
    Follow& f = *follow;
    f.heading = py::mod(f.heading - py::degrees(heading_angle), 360.0);
    if (tilt_angle != 0.0) {
        // As orbit: up to max_orbit_tilt (a tilt beyond it stays until it comes down), and
        // not where the eye would be under the ground
        double wanted = f.tilt + py::degrees(tilt_angle);
        if (tilt_angle > 0.0) {
            wanted = std::min(wanted, std::max(max_orbit_tilt, f.tilt));
        } else {
            wanted = std::max(wanted, 0.0);
        }
        const double was = f.tilt;
        f.tilt = wanted;
        if (!eye_allowed(pose_from_look_at(followed_look_at()).eye)) {
            f.tilt = was;
        }
    }
    place_following();
}

void CameraController::zoom_following(double log_factor) {
    Follow& f = *follow;
    double wanted = f.range_m * std::exp(-log_factor);
    if (log_factor > 0.0) {
        wanted = std::max(wanted, std::min(f.range_m, camera.min_height));
    }
    const Vec3 point = gm::geodetic_point(f.target.lon, f.target.lat, f.target.height);
    f.range_m = std::min(wanted, std::max(camera.min_height, camera.max_distance - norm(point)));
    place_following();
}

// ----------------------------------------------------------------- moves

void CameraController::begin_pan(double x, double y) {
    const std::optional<Vec3> point = ground_point(x, y);
    if (!point) {
        mode = MODE_NONE;
        return;
    }
    mode = MODE_PAN;
    grab_point = point;
    grab_radius = norm(*point);
    pan_samples.clear();
}

void CameraController::shift_view(Vec3 axis, double angle) {
    if (keep_north) {
        turn_eye(axis, angle);
    } else {
        rotate_about_centre(axis, angle);
    }
}

bool CameraController::pin_point(Vec3 point, double x, double y, bool allow_turn) {
    if (keep_north) {
        return place_point(point, x, y, allow_turn);
    }
    return place_point_rigid(point, x, y);
}

void CameraController::rotate_about_centre(Vec3 axis, double angle) {
    const Mat3 rot = gm::rotation_matrix(axis, angle);
    const double tilt = camera.tilt;
    const Axes a = camera.axes();
    camera.set_pose(rot * camera.eye(), rot * a.forward, rot * a.cam_up, true);
    camera.tilt = tilt;
}

bool CameraController::place_point_rigid(Vec3 point, double x, double y) {
    const double radius = norm(point);
    for (int i = 0; i < 4; ++i) {
        const Ray ray = camera.pixel_ray(x, y);
        const double t = gm::ray_sphere(ray.origin, ray.direction, radius);
        if (t < 0.0) {
            return i > 0;
        }
        const Vec3 current = ray.origin + ray.direction * t;
        const Vec3 axis = cross(current, point);
        const double sin_part = norm(axis);
        const double angle = std::atan2(sin_part, dot(current, point));
        if (sin_part < 1e-12 || angle < 1e-11) {
            return true;
        }
        rotate_about_centre(axis / sin_part, angle);
    }
    return true;
}

void CameraController::turn_eye(Vec3 axis, double angle) {
    const Mat3 rot = gm::rotation_matrix(axis, angle);
    const Vec3 e = camera.eye();
    const Axes a = camera.axes();
    const Vec3 new_eye = rot * e;
    const gm::Geodetic g = gm::point_to_geodetic(new_eye);
    const gm::Geodetic mid = gm::point_to_geodetic(gm::rotation_matrix(axis, angle * 0.5) * e);
    const double nearest_pole =
        std::max({std::abs(camera.lat), std::abs(g.lat), std::abs(mid.lat)});
    const double weight = polar_weight(nearest_pole);
    if (weight > 0.0) {
        const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
        const HeadingTilt carried = heading_tilt_in_frame(rot * a.forward, rot * a.cam_up, enu.east,
                                                          enu.north, enu.up, camera.heading);
        camera.heading = py::mod(
            camera.heading + weight * gm::wrap_180(carried.heading - camera.heading), 360.0);
    }
    camera.lon = gm::wrap_lon(g.lon);
    camera.lat = g.lat;
}

void CameraController::move_eye(double east_angle, double north_angle) {
    const gm::Enu enu = gm::enu_axes(camera.lon, camera.lat);
    const Vec3 motion = enu.east * east_angle + enu.north * north_angle;
    const double angle = norm(motion);
    if (angle < 1e-15) {
        return;
    }
    turn_eye(gm::normalize(cross(enu.up, motion)), angle);
}

std::optional<CameraController::Offset> CameraController::point_offset(double x, double y,
                                                                       double radius, Vec3 east,
                                                                       Vec3 north) const {
    const Ray ray = camera.pixel_ray(x, y);
    const double t = gm::ray_sphere(ray.origin, ray.direction, radius);
    if (t < 0.0) {
        return std::nullopt;
    }
    const Vec3 p = ray.origin + ray.direction * t;
    return Offset{dot(p, east), dot(p, north)};
}

bool CameraController::place_point(Vec3 point, double x, double y, bool allow_turn) {
    if (place_point_keeping_heading(point, x, y)) {
        return true;
    }
    if (!allow_turn) {
        return false;
    }
    const double radius = norm(point);
    for (int attempt = 0; attempt < 3; ++attempt) {
        // Turn the whole view; that drops a roll, so solve again with the new heading.
        const Ray ray = camera.pixel_ray(x, y);
        const double t = gm::ray_sphere(ray.origin, ray.direction, radius);
        if (t < 0.0) {
            return false;
        }
        const Vec3 current = ray.origin + ray.direction * t;
        const Vec3 axis = cross(current, point);
        const double sin_part = norm(axis);
        if (sin_part < 1e-9) {
            return true;
        }
        const Mat3 rot =
            gm::rotation_matrix(axis / sin_part, std::atan2(sin_part, dot(current, point)));
        const Axes a = camera.axes();
        camera.set_pose(rot * camera.eye(), rot * a.forward, rot * a.cam_up, true);
        if (place_point_keeping_heading(point, x, y)) {
            return true;
        }
    }
    return true;
}

namespace {

/// Solves the 2x2 system j * x = b as LAPACK's gesv does (LU with partial pivoting).
/// j[row][column].
void solve2(const double j[2][2], const double b[2], double x[2]) {
    double a00 = j[0][0];
    double a01 = j[0][1];
    double a10 = j[1][0];
    double a11 = j[1][1];
    double b0 = b[0];
    double b1 = b[1];
    if (std::abs(a10) > std::abs(a00)) {
        std::swap(a00, a10);
        std::swap(a01, a11);
        std::swap(b0, b1);
    }
    const double l = a10 / a00;
    const double u11 = a11 - l * a01;
    const double y1 = b1 - l * b0;
    x[1] = y1 / u11;
    x[0] = (b0 - a01 * x[1]) / a00;
}

/// The determinant as numpy computes it (from the LU factors).
double det2(const double j[2][2]) {
    double a00 = j[0][0];
    double a01 = j[0][1];
    double a10 = j[1][0];
    double a11 = j[1][1];
    double sign = 1.0;
    if (std::abs(a10) > std::abs(a00)) {
        std::swap(a00, a10);
        std::swap(a01, a11);
        sign = -1.0;
    }
    if (a00 == 0.0) {
        return 0.0;
    }
    return sign * a00 * (a11 - (a10 / a00) * a01);
}

} // namespace

bool CameraController::place_point_keeping_heading(Vec3 point, double x, double y) {
    const double focal = camera.view_height / (2.0 * camera.tan_half_fov()); // px per radian
    const double tolerance = 0.01 * norm(point - camera.eye()) / focal;          // 0.01 px
    const double radius = norm(point);
    const gm::Geodetic g = gm::point_to_geodetic(point);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    const double target[2] = {dot(point, enu.east), dot(point, enu.north)};
    std::optional<Offset> current = point_offset(x, y, radius, enu.east, enu.north);
    if (!current) {
        return false;
    }
    double residual[2] = {current->east - target[0], current->north - target[1]};
    // numpy's norm: sqrt of the sum of squares (not hypot)
    double error = std::sqrt(residual[0] * residual[0] + residual[1] * residual[1]);
    for (int iteration = 0; iteration < 10; ++iteration) {
        if (error < tolerance) {
            return true;
        }
        const CameraState saved = camera.state();
        const double h = std::min(std::max(error / radius * 1e-3, 1e-10), 1e-4);
        move_eye(h, 0.0);
        const std::optional<Offset> col_east = point_offset(x, y, radius, enu.east, enu.north);
        camera.apply_state(saved);
        move_eye(0.0, h);
        const std::optional<Offset> col_north = point_offset(x, y, radius, enu.east, enu.north);
        camera.apply_state(saved);
        if (!col_east || !col_north) {
            return false;
        }
        const double jacobian[2][2] = {
            {(col_east->east - current->east) / h, (col_north->east - current->east) / h},
            {(col_east->north - current->north) / h, (col_north->north - current->north) / h}};
        if (std::abs(det2(jacobian)) < 1e-6) {
            return false;
        }
        double delta[2];
        solve2(jacobian, residual, delta);
        delta[0] = -delta[0];
        delta[1] = -delta[1];
        double step = 1.0;
        bool improved = false;
        for (int k = 0; k < 8; ++k) {
            move_eye(delta[0] * step, delta[1] * step);
            const std::optional<Offset> trial = point_offset(x, y, radius, enu.east, enu.north);
            const double te = trial ? trial->east - target[0] : 0.0;
            const double tn = trial ? trial->north - target[1] : 0.0;
            if (trial && std::sqrt(te * te + tn * tn) < error) {
                current = trial;
                residual[0] = trial->east - target[0];
                residual[1] = trial->north - target[1];
                error = std::sqrt(residual[0] * residual[0] + residual[1] * residual[1]);
                improved = true;
                break;
            }
            camera.apply_state(saved);
            step *= 0.5;
        }
        if (!improved) {
            return error < tolerance;
        }
    }
    return error < tolerance;
}

void CameraController::drag_pan(double x, double y, double now) {
    const Vec3 before = camera.eye();
    if (!pin_point(*grab_point, x, y, true)) {
        return;
    }
    const Vec3 after = camera.eye();
    const Vec3 axis = cross(before, after);
    const double sin_part = norm(axis);
    if (sin_part < 1e-9) {
        return;
    }
    const double angle = std::atan2(sin_part, dot(before, after));
    pan_samples.push_back({now, axis / sin_part, angle});
    std::vector<PanSample> kept;
    for (const PanSample& sample : pan_samples) {
        if (now - sample.time < 0.15) {
            kept.push_back(sample);
        }
    }
    pan_samples = kept;
}

void CameraController::start_inertia(double now) {
    std::vector<PanSample> recent;
    for (const PanSample& sample : pan_samples) {
        if (now - sample.time < 0.1) {
            recent.push_back(sample);
        }
    }
    if (recent.empty() || now - recent.back().time > 0.05) {
        return;
    }
    const double span = std::max(now - recent.front().time, 1.0 / 120.0);
    double total = 0.0;
    for (const PanSample& sample : recent) {
        total += sample.angle;
    }
    const double speed = total / span;
    if (speed < 1e-9) {
        return;
    }
    inertia_axis = recent.back().axis;
    inertia_speed = speed;
    inertia_min_speed = speed * 0.02;
    last_tick = -1.0;
}

void CameraController::key_pan(double dx, double dy) {
    const std::optional<Vec3> target = centre_ground_point();
    const double distance = target ? norm(camera.eye() - *target) : camera.height;
    double angle = 0.1 * 2.0 * distance * camera.tan_half_fov() / gm::WGS84_A;
    angle = std::min(angle, py::radians(10.0));
    const gm::Enu enu = gm::enu_axes(camera.lon, camera.lat);
    const double h = py::radians(camera.heading);
    const Vec3 ahead = std::sin(h) * enu.east + std::cos(h) * enu.north;
    const Vec3 right = std::cos(h) * enu.east - std::sin(h) * enu.north;
    const Vec3 direction = gm::normalize(ahead * dy + right * dx);
    const Vec3 axis = gm::normalize(cross(camera.eye(), direction));
    shift_view(axis, angle);
}

void CameraController::begin_orbit() {
    if (follow) {
        // Round the followed point (orbit_following); round where it was, should the
        // following end during the drag
        mode = MODE_ORBIT;
        pivot = gm::geodetic_point(follow->target.lon, follow->target.lat, follow->target.height);
        return;
    }
    const std::optional<Vec3> centre = centre_ground_point();
    if (!centre) {
        mode = MODE_LOOK; // nothing to turn around: look around instead
        return;
    }
    mode = MODE_ORBIT;
    pivot = centre;
}

void CameraController::orbit(Vec3 pivot_point, double heading_angle, double tilt_angle) {
    const gm::Geodetic g = gm::point_to_geodetic(pivot_point);
    const gm::Enu enu = gm::enu_axes(g.lon, g.lat);
    Vec3 e = camera.eye();
    Axes a = camera.axes();
    if (heading_angle != 0.0) {
        const Mat3 rot = gm::rotation_matrix(enu.up, heading_angle);
        e = pivot_point + rot * (e - pivot_point);
        a.forward = rot * a.forward;
        a.cam_up = rot * a.cam_up;
        a.right = rot * a.right;
    }
    if (tilt_angle != 0.0) {
        const Vec3 v = e - pivot_point;
        const double range_m = norm(v);
        const double theta = std::acos(std::max(-1.0, std::min(1.0, dot(v, enu.up) / range_m)));
        const double wanted =
            std::max(0.0, std::min(py::radians(max_orbit_tilt), theta + tilt_angle));
        const double delta = wanted - theta;
        if (std::abs(delta) > 1e-12) {
            const Mat3 rot = gm::rotation_matrix(a.right, delta);
            const Vec3 new_eye = pivot_point + rot * v;
            if (eye_allowed(new_eye)) {
                e = new_eye;
                a.forward = rot * a.forward;
                a.cam_up = rot * a.cam_up;
            }
        }
    }
    camera.set_pose(e, a.forward, a.cam_up, false);
}

void CameraController::drag_look(double dx, double dy) {
    const double degrees_per_pixel = camera.fov_y / camera.view_height;
    camera.heading = py::mod(camera.heading - dx * degrees_per_pixel, 360.0);
    camera.tilt = std::max(0.0, std::min(175.0, camera.tilt + dy * degrees_per_pixel));
}

bool CameraController::eye_allowed(Vec3 e) const {
    const gm::Geodetic g = gm::point_to_geodetic(e);
    const double ground = ground_height(g.lon, g.lat);
    if (g.height - ground < camera.min_height - 1e-6) {
        return false;
    }
    // Beyond the largest distance (a camera placed there): no farther out
    return norm(e) <= std::max(camera.max_distance, norm(camera.eye()) + 1e-6);
}

void CameraController::keep_globe_in_view() {
    const double radius = norm(gm::geodetic_point(camera.lon, camera.lat, 0.0));
    const double distance = norm(camera.eye());
    const double limb = py::degrees(std::asin(std::min(1.0, radius / distance)));
    if (limb < 80.0 && limb - 3.0 < camera.tilt && camera.tilt < 90.0) {
        camera.tilt = std::max(0.0, limb - 3.0);
    }
}

void CameraController::zoom_toward(std::optional<Vec3> anchor, double log_factor, double x,
                                   double y) {
    if (heights.layer() && anchor && x >= 0.0) {
        // On terrain: along the ray to the point under the cursor, which stays there, so
        // that a slope ahead comes nearer (not only the ground below); no nearer to it than
        // min_height
        const Vec3 e = camera.eye();
        const double distance = norm(e - *anchor);
        double wanted = distance * std::exp(-log_factor);
        if (log_factor > 0.0) {
            wanted = std::max(wanted, std::min(distance, camera.min_height));
        }
        const Vec3 nearer = *anchor + (e - *anchor) * (wanted / std::max(distance, 1e-9));
        if (distance > 1e-9 && norm(nearer) <= std::max(camera.max_distance, norm(e))) {
            const Axes a = camera.axes();
            camera.set_pose(nearer, a.forward, a.cam_up, false);
            keep_above_ground();
            if (log_factor < 0.0) {
                keep_globe_in_view();
            }
            pin_point(*anchor, x, y, false);
            return;
        }
    }
    const double ground = ground_height(camera.lon, camera.lat);
    const double above = std::max(camera.height - ground, camera.min_height);
    // Beyond the largest distance (a camera placed there): no farther out
    const double highest = std::max(camera.max_distance - gm::WGS84_A - ground, above);
    const double new_above =
        std::max(camera.min_height, std::min(highest, above * std::exp(-log_factor)));
    camera.height = ground + new_above;
    if (log_factor < 0.0) {
        keep_globe_in_view();
    }
    if (!anchor || x < 0.0) {
        return;
    }
    if (pin_point(*anchor, x, y, false)) {
        return;
    }
    // The pixel shows sky now (zooming in towards the horizon): move part of the way
    // towards the anchor instead, in proportion to the zoom.
    const Vec3 e = camera.eye();
    const Vec3 axis = cross(e, *anchor);
    const double sin_part = norm(axis);
    if (sin_part > 1e-12) {
        const double angle = std::atan2(sin_part, dot(e, *anchor));
        shift_view(axis / sin_part, angle * (1.0 - new_above / above));
    }
}

} // namespace mapglobe::globe_camera
