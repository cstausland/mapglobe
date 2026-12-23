// GlobeCamera: the camera and the Google Earth-style input.
//
// The camera is the eye form: lon, lat, height, heading (clockwise from north), tilt
// (0 = straight down, 90 = horizontal) and roll (0 for a level camera; only a pose given
// from outside has one). The controller turns neutral input events (pixels, buttons,
// modifiers, time in seconds) into camera changes.

#pragma once

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_terrain.hpp>
#include <mapglobe/core/vec.hpp>

#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace mapglobe::globe_camera {

constexpr int BUTTON_LEFT = 1;
constexpr int BUTTON_RIGHT = 2;
constexpr int BUTTON_MIDDLE = 4;

constexpr int MOD_SHIFT = 1;
constexpr int MOD_CTRL = 2;
constexpr int MOD_ALT = 4;

constexpr int MODE_NONE = 0;
constexpr int MODE_PAN = 1;
constexpr int MODE_ORBIT = 2;
constexpr int MODE_LOOK = 3;
constexpr int MODE_ZOOM = 4;
constexpr int MODE_TWO_FINGERS = 5;

/// The camera's field of view: the angle from the top of the view to its bottom, in degrees
/// (the width follows from the view's shape). 40 by default; a scene takes 0.01 to 120
/// (GlobeScene::set_field_of_view).
constexpr double DEFAULT_FIELD_OF_VIEW = 40.0;
constexpr double MIN_FIELD_OF_VIEW = 0.01;
constexpr double MAX_FIELD_OF_VIEW = 120.0;

/// How far from the Earth's centre the user may take the camera: 8 Earth radii by default,
/// at most MAX_DISTANCE (GlobeScene::set_max_distance).
constexpr double DEFAULT_MAX_DISTANCE = 8.0 * globe_math::WGS84_A;
constexpr double MIN_MAX_DISTANCE = 2.0 * globe_math::WGS84_A;
constexpr double MAX_DISTANCE = 1.0e10;

constexpr double POLAR_START = 80.0; // latitude where panning lets the heading follow
constexpr double POLAR_FULL = 88.0;  // latitude from where the heading follows fully

/// 0 away from the poles (north stays put on the screen), 1 close to them.
double polar_weight(double latitude);

struct HeadingTilt {
    double heading = 0.0;
    double tilt = 0.0;
};
/// Heading and tilt (degrees) of a camera with axes forward/cam_up in a local frame. A
/// roll, if any, is dropped.
HeadingTilt heading_tilt_in_frame(Vec3 forward, Vec3 cam_up, Vec3 east, Vec3 north, Vec3 up,
                                  double fallback_heading);

struct HeadingTiltRoll {
    double heading = 0.0;
    double tilt = 0.0;
    double roll = 0.0;
};
/// Heading, tilt and roll (degrees; the roll lowers the right side) of a camera with unit
/// axes forward/cam_up in a local frame, so that GlobeCamera::axes gives them back. Looking
/// straight down or up, heading and roll are one turn: it is all heading.
HeadingTiltRoll heading_tilt_roll_in_frame(Vec3 forward, Vec3 cam_up, Vec3 east, Vec3 north,
                                           Vec3 up, double fallback_heading);

/// The "LookAt" form: a target point, heading and tilt seen from it, and a range.
struct LookAt {
    double lon = 0.0;
    double lat = 0.0;
    double height = 0.0;
    double heading = 0.0;
    double tilt = 0.0;
    double range_m = 0.0;
};

struct Pose {
    Vec3 eye;
    Vec3 forward;
    Vec3 cam_up;
};
/// LookAt -> eye, forward, cam_up in ECEF.
Pose pose_from_look_at(const LookAt& look);
/// Interpolated LookAt at s in [0, 1]. hop_range > 0 lifts the middle of the flight.
LookAt interpolate_look_at(const LookAt& a, const LookAt& b, double s, double hop_range);

/// What the camera's state is saved and restored as.
struct CameraState {
    double lon = 0.0;
    double lat = 0.0;
    double height = 0.0;
    double heading = 0.0;
    double tilt = 0.0;
    double roll = 0.0;
};

struct Axes {
    Vec3 forward;
    Vec3 cam_up;
    Vec3 right;
};

struct Ray {
    Vec3 origin;
    Vec3 direction; // unit
};

struct ScreenPoint {
    double x = 0.0;
    double y = 0.0;
    bool in_front = false;
};

struct NearFar {
    double near_plane = 0.0;
    double far_plane = 0.0;
};

class GlobeCamera {
public:
    double lon = 15.0;
    double lat = 62.0;
    double height = 16000000.0;
    double heading = 0.0;
    double tilt = 0.0;
    double roll = 0.0;                    // degrees, the right side lowered
    double fov_y = DEFAULT_FIELD_OF_VIEW; // vertical, degrees
    double view_width = 800.0; // logical pixels
    double view_height = 600.0;
    double pixel_ratio = 1.0;
    double min_height = 3.0;                                 // metres above the ground
    double max_distance = DEFAULT_MAX_DISTANCE;              // from the Earth's centre

    void set_viewport(double width, double height_px, double ratio);
    double aspect() const;
    double tan_half_fov() const;
    Vec3 eye() const;
    /// forward, cam_up, right unit vectors in ECEF (turned by the roll).
    Axes axes() const;
    /// Set the camera from ECEF vectors. Roll is dropped (Google Earth has none).
    void set_pose(Vec3 eye_point, Vec3 forward, Vec3 cam_up, bool keep_height);
    /// Set the camera to a pose given from outside, with its roll: the eye in ECEF, forward
    /// and cam_up unit ECEF vectors square to each other.
    void set_pose_with_roll(Vec3 eye_point, Vec3 forward, Vec3 cam_up);
    /// The camera's pose: the eye, forward and cam_up in ECEF.
    Pose pose() const;
    /// world -> view rotation (rows: right, up, back). The eye is the origin.
    Mat3 view_rotation() const;
    /// Near and far planes for the ground. nearest_ground: how near the
    /// terrain comes, where a slope is nearer than the ground below.
    NearFar near_far(double ground_height, double max_height,
                     double nearest_ground = std::numeric_limits<double>::infinity()) const;
    /// The cosine of the angle between the view direction and a corner of the view.
    double cos_half_diagonal() const;
    Mat4 projection_gl(double z_near, double z_far) const;
    /// Ray through a point in logical pixels (0, 0 = top left).
    Ray pixel_ray(double x, double y) const;
    /// ECEF point of the ellipsoid under a pixel, or nothing (sky).
    std::optional<Vec3> ground_point(double x, double y) const;
    std::optional<Vec3> centre_ground_point() const;
    /// ECEF point -> logical pixels.
    ScreenPoint project(Vec3 point) const;
    /// The LookAt form of this camera around an ECEF target it looks at.
    LookAt look_at(Vec3 target) const;
    CameraState state() const;
    /// Applies a state, normalised: lon wrapped, lat and tilt clamped, heading in 0..360,
    /// roll in -180..180.
    void apply_state(const CameraState& s);
};

struct Flight {
    LookAt start;
    LookAt end;
    double start_time = 0.0;
    double duration = 0.0;
    double hop_range = 0.0;
};

/// A point the camera follows: where it is (degrees, and metres above the ellipsoid) and
/// its heading (degrees clockwise from north).
struct FollowTarget {
    double lon = 0.0;
    double lat = 0.0;
    double height = 0.0;
    double heading = 0.0;
};

/// The camera following a point that moves: at each tick it looks at the point from
/// range_m, with heading and tilt (degrees). The heading counts from north, or from the
/// point's own heading when turning. Orbiting and zooming change them; panning, looking
/// around and a flight end the following.
struct Follow {
    FollowTarget target;
    double heading = 0.0;
    double tilt = 0.0;
    double range_m = 1.0;
    bool turning = false;
    /// The way there: from the view as it was (start) to the followed view, which moves
    /// (end is taken anew at each tick).
    std::optional<Flight> arrival;
};

/// What the controller tells its owner (GlobeScene implements it).
class CameraListener {
public:
    virtual ~CameraListener() = default;
    virtual void camera_changed() {}
    virtual void context_menu(double /*x*/, double /*y*/) {}
    virtual void double_clicked(double /*x*/, double /*y*/) {}
    /// A left click: pressed and released without moving more than 3 pixels.
    virtual void clicked(double /*x*/, double /*y*/) {}
    /// The ground under a pixel (ECEF), or nothing (sky): the terrain drawn, where there is
    /// terrain. By default the ellipsoid's.
    virtual std::optional<Vec3> ground_point(const GlobeCamera& camera, double x, double y) {
        return camera.ground_point(x, y);
    }
    /// The ground the camera keeps above at (lon, lat), above the ellipsoid; NaN (the
    /// default): the height store's.
    virtual double ground_height(double /*lon*/, double /*lat*/) {
        return std::numeric_limits<double>::quiet_NaN();
    }
};

/// A finger on the globe: its number while it is down, and where (logical pixels).
struct TouchPoint {
    long long id = 0;
    double x = 0.0;
    double y = 0.0;
};

/// Two fingers on the globe. What they do is decided once they have moved a little: moving
/// up or down together tilts; anything else holds the ground between them, zooming as they
/// part, turning as they turn, and moving as they move.
struct TwoFingers {
    enum class Doing { undecided, holding, tilting };
    Doing doing = Doing::undecided;
    TouchPoint start[2];
    TouchPoint last[2];
    std::optional<Vec3> anchor; // the ground held
    double turned = 0.0;        // radians, clockwise on the screen
    bool turning = false;       // turned enough to mean it
};

struct PanSample {
    double time = 0.0;
    Vec3 axis;
    double angle = 0.0;
};

/// Mouse, wheel and keys -> camera. Owner: GlobeScene.
class CameraController {
public:
    CameraController(GlobeCamera& camera, const globe_terrain::HeightStore& heights,
                     CameraListener& listener);

    GlobeCamera& camera;
    const globe_terrain::HeightStore& heights;
    CameraListener* listener;
    bool double_click_zoom = true;
    bool inertia_enabled = true;
    /// Off: the mouse, the wheel and the keys leave the camera to the application (clicks,
    /// double clicks and the context menu still come).
    bool input_enabled = true;
    /// The camera stands where a pose from outside put it (GlobeScene::set_camera_pose): it
    /// is not lifted above the ground until the user or a call moves it.
    bool placed = false;
    bool keep_north = false; // see shift_view: trackball (false) or north-up
    double max_orbit_tilt = 88.0;
    int mode = MODE_NONE;
    int press_button = 0;
    double press_x = 0.0;
    double press_y = 0.0;
    double last_x = 0.0;
    double last_y = 0.0;
    bool moved = false;
    std::optional<Vec3> grab_point;
    double grab_radius = 0.0;
    std::optional<Vec3> pivot;
    std::optional<Vec3> zoom_anchor;
    std::vector<PanSample> pan_samples; // recent pan steps
    std::optional<Vec3> inertia_axis;
    double inertia_speed = 0.0; // radians per second
    double inertia_min_speed = 0.0;
    double wheel_remaining = 0.0; // log zoom factor still to apply
    std::optional<Vec3> wheel_anchor;
    double wheel_x = -1.0;
    double wheel_y = -1.0;
    std::optional<Flight> flight;
    std::optional<Follow> follow;
    std::optional<TwoFingers> two_fingers;
    double last_tick = -1.0;

    // state
    bool is_animating() const;
    bool is_dragging() const;
    void stop_animations();
    void cancel();

    // events
    void press(double x, double y, int button, int modifiers, double now);
    /// Returns true when the camera changed.
    bool move(double x, double y, double now);
    void release(double x, double y, int button, double now);
    void double_click(double x, double y, int button, double now);
    /// delta: 120 per notch, positive = away from the user = zoom in.
    void wheel(double x, double y, double delta, int modifiers, double now);
    /// Two fingers take over from what the first one did; it is no click.
    void begin_two_fingers(const TouchPoint& a, const TouchPoint& b);
    /// Returns true when the camera changed.
    bool move_two_fingers(const TouchPoint& a, const TouchPoint& b);
    /// End a drag, of the mouse or of fingers, without a click and without gliding on.
    void end_drag();
    /// Returns true when the key was used.
    bool key(const std::string& name, int modifiers, double now);

    // animation
    /// Advance animations to time `now` (seconds). Returns true if the camera changed.
    bool tick(double now);
    void start_flight(const LookAt& start, const LookAt& end, double now, double duration,
                      double hop_range);
    /// Fly to a LookAt. duration < 0 picks one from the distance; 0 jumps.
    void fly_to_look_at(const LookAt& end, double now, double duration);
    void fly_to_point(Vec3 point, double range_factor, double now);
    void reset_view(bool north_up, bool look_down, double now);
    /// LookAt around the ground point at the centre of the view (or straight below).
    LookAt current_look_at() const;

    // following
    /// Follow a point: unset heading, tilt and range_m are as the camera sees the point now
    /// (its heading counted from the target's when turning). duration: of the way there, as
    /// fly_to_look_at's (< 0 picks one from the distance; 0 jumps). Ends a flight, inertia
    /// and a drag.
    void start_following(const FollowTarget& target, std::optional<double> heading,
                         std::optional<double> tilt, std::optional<double> range_m, bool turning,
                         double now, double duration);
    /// Stop following; the camera stays where it is.
    void stop_following();
    /// The view of the followed point: the LookAt from its offsets, as the target is now.
    LookAt followed_look_at() const;
    /// Place the camera at the followed view (keeping above the ground).
    void place_following();
    /// Place the camera at a LookAt, its target at the middle of the view (set_pose alone
    /// turns the view off it a little, more the further it is: the target's up is not the
    /// eye's, and the roll that gives is dropped); keeping above the ground.
    void place_looking_at(const LookAt& look);
    /// Orbit round the followed point: the heading turns by heading_angle (radians,
    /// counterclockwise as orbit's), the tilt by tilt_angle, up to max_orbit_tilt.
    void orbit_following(double heading_angle, double tilt_angle);
    /// Zoom toward the followed point: the range shrinks by exp(log_factor).
    void zoom_following(double log_factor);

    // moves
    void begin_pan(double x, double y);
    void shift_view(Vec3 axis, double angle);
    bool pin_point(Vec3 point, double x, double y, bool allow_turn);
    void rotate_about_centre(Vec3 axis, double angle);
    bool place_point_rigid(Vec3 point, double x, double y);
    void turn_eye(Vec3 axis, double angle);
    void move_eye(double east_angle, double north_angle);
    struct Offset {
        double east = 0.0;
        double north = 0.0;
    };
    std::optional<Offset> point_offset(double x, double y, double radius, Vec3 east,
                                       Vec3 north) const;
    bool place_point(Vec3 point, double x, double y, bool allow_turn);
    bool place_point_keeping_heading(Vec3 point, double x, double y);
    void drag_pan(double x, double y, double now);
    void start_inertia(double now);
    void key_pan(double dx, double dy);
    void begin_orbit();
    void orbit(Vec3 pivot_point, double heading_angle, double tilt_angle);
    void drag_look(double dx, double dy);
    bool eye_allowed(Vec3 eye) const;
    void keep_globe_in_view();
    void zoom_toward(std::optional<Vec3> anchor, double log_factor, double x, double y);
    /// With terrain: keeps the eye min_height above the ground under it, lifting it, unless
    /// it is placed. Returns true when it moved.
    bool keep_above_ground();
    /// The user moves the camera: a roll is dropped (the view keeps its direction), and it
    /// is no longer placed.
    void take_camera();

    /// The listener's ground under a pixel, and at the centre of the view.
    std::optional<Vec3> ground_point(double x, double y) const;
    std::optional<Vec3> centre_ground_point() const;
    /// The ground the camera keeps above (the listener's, else the height store's).
    double ground_height(double lon, double lat) const;
};

} // namespace mapglobe::globe_camera
