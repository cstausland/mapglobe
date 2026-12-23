// GlobeScene: the globe core's top object. It owns
// the camera, the input handling, the surface and the objects, and builds each frame as
// plain data.
//
// The shell feeds it neutral events and calls render(device) when Qt asks for a frame.
// The scene talks back through a SceneListener (signals in the shell) and the Host
// (redraws, file reads).

#pragma once

#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_atmosphere.hpp>
#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_light.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/globe_shadows.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/globe_terrain.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <array>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mapglobe::globe_scene {

/// What the scene tells the shell. The shell turns these into Qt signals.
class SceneListener {
public:
    virtual ~SceneListener() = default;
    virtual void view_changed() {}
    virtual void cursor_changed() {}
    /// object_id: the object under the cursor, or "".
    virtual void context_menu_requested(double /*x*/, double /*y*/, double /*lon*/, double /*lat*/,
                                        bool /*on_ground*/, const std::string& /*object_id*/) {}
    /// A left double click on the globe: the object there ("" for none), the ground
    /// point, and the keyboard modifiers (globe_camera MOD_*).
    virtual void double_clicked(const std::string& /*object_id*/, double /*lon*/, double /*lat*/,
                                int /*modifiers*/) {}
    /// A left click on no object: the ground point (NaN off the globe).
    virtual void empty_clicked(double /*lon*/, double /*lat*/) {}
    /// The cursor came over an object ("" for none); index: the point's number in a point
    /// set, else -1.
    virtual void object_hovered(const std::string& /*object_id*/, long long /*index*/) {}
    /// A left click on an object; lon, lat: where it was hit.
    virtual void object_clicked(const std::string& /*object_id*/, long long /*index*/,
                                double /*lon*/, double /*lat*/) {}
    // Editing: handles and the ruler
    /// A handle is dragged; lon, lat: under the cursor, where it was grabbed.
    virtual void handle_dragged(const std::string& /*handle_id*/, double /*lon*/, double /*lat*/) {}
    virtual void handle_released(const std::string& /*handle_id*/, double /*lon*/, double /*lat*/) {
    }
    /// Pressed and released without dragging.
    virtual void handle_clicked(const std::string& /*handle_id*/) {}
    /// A fixed handle was dragged (once per press).
    virtual void handle_drag_refused(const std::string& /*handle_id*/) {}
    virtual void ruler_changed() {}
    virtual void ruler_enabled_changed(bool /*on*/) {}
    /// The cursor the shell shows: "" (its own), "move", "point" or "cross".
    virtual void pointer_shape(const std::string& /*shape*/) {}
};

struct FrameStats {
    int tiles = 0;
    std::size_t draws = 0;
    int line_segments = 0;
    int points = 0;
    int triangles = 0;
    std::size_t slices = 0;
    double near_plane = 0.0;
    double far_plane = 0.0;
    int max_level = 0;
    int textures = 0;
    int loading = 0;
    double build_ms = 0.0;
};

constexpr const char* OVERLAY_CORNERS[] = {"top-left", "top-right", "bottom-left", "bottom-right"};
constexpr double SKY_GLOW_HEIGHT = 50000.0; // metres of air that glow above the horizon
constexpr double SKY_SCALE_HEIGHT = 8000.0; // metres: the sky darkens as the air thins
constexpr double MAX_SKY_HEIGHT_SCALE = 50.0;
constexpr double MAX_STAR_BRIGHTNESS = 100.0;
// Points put on the terrain drawn in one frame (the rest in the next frames)
constexpr std::size_t POINTS_PLACED_PER_FRAME = 20000;
// Objects above the ground (`relative`) follow better heights at most this often (seconds)
constexpr double OBJECTS_FOLLOW_SECONDS = 0.5;

/// An image in a corner of the view.
struct Overlay {
    globe_atlas::AtlasKey key;
    std::string corner;
    double margin = 8.0;
    long long order = 0;
};

/// An object the application added (GlobeObjects), and the parts it became.
struct SceneObject {
    globe_objects::Item item;
    double z = 0.0;
    bool visible = true;
    bool highlighted = false;
    std::vector<std::pair<globe_chunks::ChunkedSets*, std::shared_ptr<globe_chunks::ChunkedSet>>>
        parts;
    // Its heights count from the ground, or from sea level (globe_objects::follows_ground,
    // follows_sea): made again when they change
    bool follows_ground = false;
    bool follows_sea = false;
    // Where its parts were built, for an object with a pose (set_object_pose moves them
    // from there)
    std::optional<globe_objects::Placement> built;
};

/// A view to apply: what is left out keeps its value.
struct ViewState {
    std::optional<double> lon;
    std::optional<double> lat;
    std::optional<double> height;
    std::optional<double> heading;
    std::optional<double> tilt;
    std::optional<double> roll; // not given: 0, a level camera
    std::optional<bool> lit;
};

/// The view as saved: the camera's state and the lighting.
struct SavedView {
    globe_camera::CameraState camera;
    bool lit = false;
};

/// Owner: the widget shell.
class GlobeScene : public globe_camera::CameraListener, public globe_device::HostListener {
public:
    explicit GlobeScene(globe_device::Host& host);
    GlobeScene(const GlobeScene&) = delete;
    GlobeScene& operator=(const GlobeScene&) = delete;

    globe_device::Host& host;
    globe_terrain::HeightStore heights;
    globe_light::LightSettings light;
    globe_camera::GlobeCamera camera;
    globe_camera::CameraController controller;
    globe_tiles::SurfaceTiles surface;
    globe_lines::LineSets lines;
    globe_atlas::Atlas atlas;
    globe_points::PointSets points;
    globe_meshes::MeshSets meshes;
    globe_images::ImageSets images;
    globe_models::ModelSets models;
    // 3D grids seen as clouds (globe_grids3d), and the depth targets the camera's depth
    // pass draws for them and for the range image, one a depth slice, of the screen's
    // size; made while there are volumes or the range image is on.
    globe_grids3d::VolumeSet grids3d;
    std::vector<int> camera_depth;
    int camera_depth_width = 0;
    int camera_depth_height = 0;
    // The range image (set_range_image): on or off, and the colour target the frame draws
    // it into, of the screen's size, made while it is on.
    bool range_image = false;
    int range_target = 0;
    int range_target_width = 0;
    int range_target_height = 0;
    std::unordered_map<std::string, SceneObject> objects;
    std::vector<std::string> object_order; // the ids in the order first added
    std::map<std::string, Overlay> overlays;
    long long overlay_serial = 0;
    // The line and point sets above the ellipsoid (set_lines, set_points) as given, to make
    // them again for another vertical exaggeration
    struct RaisedLines {
        std::vector<double> lons;
        std::vector<double> lats;
        std::vector<std::int64_t> starts;
        std::string colour;
        double width = 0.0;
        double dash = 0.0;
        double gap = 0.0;
        double height = 0.0;
        double densify_step = 0.0;
    };
    struct RaisedPoints {
        std::vector<double> lons;
        std::vector<double> lats;
        std::vector<double> heights;
        std::string colour;
        double size = 0.0;
        std::string outline_colour;
        double outline_width = 0.0;
    };
    std::map<std::string, RaisedLines> raised_lines;
    std::map<std::string, RaisedPoints> raised_points;
    double next_z = 1.0;
    int double_click_modifiers = 0;
    std::string followed;           // the object the camera follows (with controller.follow)
    globe_editing::Editing editing; // handles, guides and the ruler
    std::string press_handle;       // a handle pressed but not dragged (yet)
    std::string drag_handle;        // the handle being dragged
    bool drag_refused = false;
    double press_x = 0.0;
    double press_y = 0.0;
    double grab_x = 0.0; // the cursor minus the grabbed thing, on the screen
    double grab_y = 0.0;
    double drag_lon = 0.0;
    double drag_lat = 0.0;
    int ruler_end = 0; // 1, 2: the ruler end pressed or dragged
    bool ruler_dragging = false;
    std::string shape; // the pointer shape last told
    SceneListener* listener;
    long long frame_no = 0;
    // Where walls and drop lines end below (globe_objects): 0 without terrain, else below
    // the lowest ground drawn.
    double ground_floor = 0.0;
    bool ground_pending = false; // the last frame left drapes or points on terrain to do
    // The height store's generation and revision the objects were made with, and when
    int objects_generation = 0;
    int objects_revision = 0;
    double objects_placed_at = 0.0;
    bool show_tile_edges = false;
    globe_device::Rgba space_colour = {0.0, 0.0, 0.0, 1.0};
    bool sky_on = true;
    std::optional<Mat3> star_rotation_; // set_star_rotation's
    globe_device::Rgba sky_zenith = {0.20, 0.40, 0.75, 1.0};
    globe_device::Rgba sky_horizon = {0.72, 0.83, 0.94, 1.0};
    double sky_height_scale = 1.0;
    // The stars: off by default. Their catalogue is the shell's to give
    // (set_star_catalogue); star_buffer holds star_data on the device, made when first drawn.
    bool stars_on = false;
    double star_brightness = 1.0;
    std::vector<float> star_data;
    int star_count = 0;
    int star_buffer = 0;
    int star_corner_buffer = 0;
    std::vector<int> retired_star_buffers;
    // The atmosphere's tables (globe_atmosphere): asked for on the
    // Host's worker the first time the lit look is drawn, then on the device as one float
    // texture, given to every pass from then on (RenderPass::atmosphere).
    struct AtmosphereTables {
        std::shared_ptr<const globe_atmosphere::Tables> tables; // when computed
        bool asked = false;
    };
    std::shared_ptr<AtmosphereTables> atmosphere = std::make_shared<AtmosphereTables>();
    int atmosphere_texture = 0;
    // The sun's shadows (globe_shadows): the depth target
    // they are drawn into, made the first time the lit look draws them and kept while it
    // does; the last frame's cascades; what the map holds (its pass's signature), so that a
    // frame that would draw the same leaves it as it is.
    int shadow_map = 0;
    globe_shadows::Plan shadow_plan;
    std::uint64_t shadow_signature = 0;
    double start_time;
    int depth_mode = globe_depth::DEPTH_RANGE;
    double max_depth_ratio = globe_depth::MAX_DEPTH_RATIO;
    double cursor_x = 0.0;
    double cursor_y = 0.0;
    bool cursor_inside = false;
    /// What the fingers on the globe are doing (touch).
    struct Touch {
        enum class Doing { nothing, one, editing, two, over };
        Doing doing = Doing::nothing;
        globe_camera::TouchPoint fingers[2]; // where they were last
        double start_x = 0.0;
        double start_y = 0.0;
        bool moved = false; // the one finger, too far for a tap
        // The last tap
        double tap_time = -1e9;
        double tap_x = 0.0;
        double tap_y = 0.0;
    };
    Touch touching;
    bool cursor_on_ground = false;
    double cursor_lon = 0.0;
    double cursor_lat = 0.0;
    // With terrain: the ground's height under the cursor above sea level; NaN without
    double cursor_height = std::numeric_limits<double>::quiet_NaN();
    std::pair<std::string, long long> hovered = {"", -1};
    FrameStats stats;

    // setup
    void set_listener(SceneListener& scene_listener);
    /// The imagery layers, bottom first. An empty list shows the background colour.
    void set_layers(const std::vector<std::shared_ptr<globe_tiles::ImageryLayer>>& layers);
    std::vector<std::shared_ptr<globe_tiles::ImageryLayer>> layers() const;
    void set_layer_visible(const std::string& layer_id, bool on);
    void set_layer_opacity(const std::string& layer_id, double opacity);
    /// How strongly the terrain's relief shades a layer in the lit look: 1 (the default)
    /// fully, 0 not at all, for maps with relief painted in (throws std::invalid_argument
    /// outside 0..1). Day and night shade it either way.
    void set_layer_shading(const std::string& layer_id, double shading);
    /// Over how many degrees before its limit (85.05) a Web Mercator layer turns into its
    /// cap colour (or fades out, while it has none), and polar layers fade in, the same
    /// width further from the pole; 0 is a hard edge.
    void set_pole_feather(double degrees);
    void set_user_agent(const std::string& user_agent);
    /// Add or replace a set of polylines. starts: the index of each part's first point.
    /// colour: "#rrggbb" or "#aarrggbb"; width, dash and gap in logical pixels (dash 0 =
    /// solid); height in metres above the ellipsoid (exaggerated about sea level, as
    /// objects' are); segments longer than densify_step degrees are cut so they follow the
    /// Earth.
    void set_lines(const std::string& set_id, std::span<const double> lons,
                   std::span<const double> lats, std::span<const std::int64_t> starts,
                   const std::string& colour, double width, double dash, double gap, double height,
                   double densify_step);
    void remove_lines(const std::string& set_id);
    void set_lines_visible(const std::string& set_id, bool on);
    void set_graticule(bool on);
    /// Add or replace a set of points, drawn as circles. heights: one per point or one for
    /// all. size (diameter) and outline_width in logical pixels.
    void set_points(const std::string& set_id, std::span<const double> lons,
                    std::span<const double> lats, std::span<const double> heights,
                    const std::string& colour, double size, const std::string& outline_colour,
                    double outline_width);
    void remove_points(const std::string& set_id);
    void set_points_visible(const std::string& set_id, bool on);
    /// The drawing order of a new set or object: a replaced one keeps its place.
    double take_z(std::optional<double> old_z);

    // objects
    /// Add or replace an object. Objects are drawn in the order they were first added (on
    /// the ground, later is on top); a replaced object keeps its place, visibility and
    /// highlight. Throws std::invalid_argument for an item it cannot show.
    void add_object(const globe_objects::Item& item, const std::string& object_id);
    /// Where an object is drawn among the others: on the ground, a higher z is on top.
    void set_object_z(const std::string& object_id, double z);
    void remove_object_id(const std::string& object_id);
    void set_object_visible(const std::string& object_id, bool on);
    void set_object_highlighted(const std::string& object_id, bool on);
    /// Move an object with a pose (globe_objects::has_pose: a model, a sphere, a cone, a
    /// label) to a new one, without building it again: its parts are moved as a whole (a
    /// model's copy stands somewhere else, the others are drawn moved), and only what
    /// depends on the place is made again (a cone's footprint; a label on the terrain is
    /// placed on it again). Its item takes the pose, so it keeps it when it is made again.
    /// An object whose heights become all 0, or stop being so, is made again. Throws
    /// std::invalid_argument for an unknown id, an object without a pose, or a pose that is
    /// not one (globe_objects::with_pose).
    void set_object_pose(const std::string& object_id, const globe_objects::Pose& pose);
    /// Many objects, poses[i] for object_ids[i]. All are checked first: none moves if one
    /// is refused.
    void set_object_poses(std::span<const std::string> object_ids,
                          std::span<const globe_objects::Pose> poses);
    /// Show a measured shape's measures from `from` to `to` (globe_objects::ShapeItem's
    /// measures and shown; either may be infinite): its line and wall are cut there as they
    /// are drawn, without building anything again. Its item takes the range. Throws
    /// std::invalid_argument for an unknown id, an object without measures, or a range that
    /// is not two numbers.
    void set_object_range(const std::string& object_id, double from, double to);
    /// Many objects, froms[i] to tos[i] for object_ids[i]. All are checked first: none
    /// changes if one is refused.
    void set_object_ranges(std::span<const std::string> object_ids, std::span<const double> froms,
                           std::span<const double> tos);
    /// Move a shape or a mesh wholly in the air as a whole (globe_objects::Transform: a
    /// rotation and a shift in ECEF from its points as given), without building it again;
    /// nothing: back where its points are. Its item takes the transform, so it keeps it when
    /// it is made again. Throws std::invalid_argument for an unknown id, or an object or a
    /// transform that globe_objects::check_transform refuses.
    void set_object_transform(const std::string& object_id,
                              const std::optional<globe_objects::Transform>& transform);
    /// Many objects, transforms[i] for object_ids[i]. All are checked first: none moves if
    /// one is refused.
    void set_object_transforms(std::span<const std::string> object_ids,
                               std::span<const globe_objects::Transform> transforms);
    /// Add or replace an object of straight segments (lines of sight): from starts[i] to
    /// ends[i] (lon, lat and height above the ellipsoid), in colours[i] (or colours[0] for
    /// all), width pixels across. It is a ShapeItem with a ring for each segment
    /// ("straight", "ellipsoid", line_colours), meant to be given again at each tick.
    /// Throws std::invalid_argument for counts that do not match, ends that are not
    /// numbers or a latitude beyond -90 to 90, or a width not above 0.
    void set_segments(const std::string& object_id, std::span<const globe_objects::GeoPoint> starts,
                      std::span<const globe_objects::GeoPoint> ends,
                      std::span<const std::string> colours, double width = 2.0);
    /// A point set's points given anew (a PointSetItem object's; as many as wanted; alts:
    /// one for each point, or none for 0), the rest of the item as it was: made again,
    /// with its drop lines. Throws std::invalid_argument for an unknown id, an object that
    /// is not a point set, counts that do not match, or points that are not numbers or a
    /// latitude beyond -90 to 90.
    void set_object_points(const std::string& object_id, std::span<const double> lons,
                           std::span<const double> lats, std::span<const double> alts = {});
    /// A grid's values given anew (a GridItem object's levels: rows x cols, row by row; NaN:
    /// none), the rest of the item as it was: the levels in its texture are replaced, and
    /// nothing is built again (its mesh, its frame's raster, its colours). Its item takes
    /// the levels, so it keeps them when it is made again. Throws std::invalid_argument for
    /// an unknown id, an object that is not a grid, or a count that is not rows x cols.
    void set_grid_values(const std::string& object_id, std::span<const float> levels);
    std::vector<std::string> object_ids() const;
    void remove_parts(SceneObject& entry);

    // editing: handles
    /// Show draggable handles: (id, lon, lat, symbol); the others are removed.
    void set_handles(const std::vector<std::tuple<std::string, double, double, std::string>>& list);
    void set_selected_handle(const std::string& handle_id);
    void set_fixed_handles(const std::vector<std::string>& handle_ids);
    void move_handle(const std::string& handle_id, double lon, double lat);
    void clear_handles();
    std::vector<std::string> handle_ids() const;
    bool handle_drag_active() const;
    /// Stop a drag (or a press on a handle) without reporting a release or a click.
    void cancel_handle_drag();
    void set_handle_guides(std::vector<globe_editing::Guide> lines);

    // editing: the ruler
    /// Ruler mode. Turning it off removes the ruler.
    void set_ruler_enabled(bool on);
    bool ruler_enabled() const;
    /// Show the ruler; measuring: its end follows the cursor until a click.
    void set_ruler(double lon1, double lat1, double lon2, double lat2, bool measuring = false);
    void start_ruler(double lon, double lat);
    void clear_ruler();
    std::optional<globe_editing::Ruler> ruler() const;
    bool ruler_measuring() const;
    /// Esc in ruler mode: removes the ruler, or with none ends ruler mode.
    void ruler_escape();

    // the ground
    /// The ground under a logical pixel (ECEF), or nothing (sky): the terrain the last
    /// frame drew, where it drew terrain, else the ellipsoid.
    std::optional<Vec3> ground_under(const globe_camera::GlobeCamera& cam, double x,
                                     double y) const;
    /// Points on the ground (ECEF): on the terrain drawn, else at the height store's ground.
    std::vector<Vec3> ground_points(std::span<const double> lons,
                                    std::span<const double> lats) const;
    /// The terrain drawn, for picking: null without terrain.
    const globe_tiles::SurfaceTiles* terrain_drawn() const;

    // editing: the pointer
    std::optional<std::array<double, 2>> ground_lonlat(double x, double y) const;
    struct ScreenPoints {
        std::vector<double> x;
        std::vector<double> y;
        std::vector<bool> seen; // in view and not behind the Earth
    };
    ScreenPoints screen_points(std::span<const double> lons, std::span<const double> lats) const;
    /// The handle under the logical pixel ("" for none): the selected one before the
    /// others, else the last one given.
    std::string handle_at(double x, double y) const;
    /// 1 or 2: the end of a placed ruler under x, y; 0 for none.
    int ruler_end_at(double x, double y) const;
    bool editing_press(double x, double y);
    bool editing_move(double x, double y);
    bool editing_release(double x, double y);
    void drag_handle_to(double x, double y);
    void drag_ruler_end_to(double x, double y);
    void ruler_click(double x, double y);
    void ruler_hover(double x, double y);
    void update_pointer_shape(double x, double y);
    /// Bring the handle, guide and ruler sets up to date (before a frame).
    void update_editing();
    /// Move the floor when terrain comes or goes, or lower ground is drawn (never up while
    /// terrain is on, so objects are seldom rebuilt), and rebuild the objects that reach it.
    void update_floor();
    /// Make again the objects whose heights count from the ground (`relative`) when better
    /// heights arrive (at most every OBJECTS_FOLLOW_SECONDS), and those that count from sea
    /// level too (`msl`) when terrain comes, goes or changes; every object
    /// and set above the ground then, while heights are exaggerated. Returns true while some
    /// wait to follow.
    bool update_object_heights();
    /// The line and point sets above the ellipsoid made again, as the exaggeration and sea
    /// level say now.
    void raise_sets();
    /// Download tiles that are not in a local folder (on by default).
    void set_download_enabled(bool on);

    // overlays
    /// Show an image (device pixels, RGBA, top row first) in a corner of the view, margin
    /// logical pixels from the edges. Throws std::invalid_argument for an unknown corner.
    void set_overlay(const std::string& name, int width, int height,
                     std::span<const std::uint8_t> rgba, const std::string& corner = "bottom-right",
                     double margin = 8.0);
    void remove_overlay(const std::string& name);
    std::pair<std::vector<globe_device::DrawCommand>, std::vector<globe_device::Row>>
    overlay_draws(double device_width, double device_height) const;
    /// The stars' draw row for a slice (globe_stars; the layout is in stars.vert).
    globe_device::Row star_row(const globe_device::DepthSlice& slice) const;
    /// The atmosphere's texture, when the tables are ready and the device has float
    /// textures: asks for the tables the first time (the Host's worker computes them), and
    /// makes the texture once they are here. Called by render() in the lit look.
    void prepare_atmosphere(globe_device::RenderDevice& device);
    /// The tables asked for and not here yet.
    bool atmosphere_pending() const { return atmosphere->asked && !atmosphere->tables; }

    void resize(double width, double height, double pixel_ratio);
    void gpu_lost();

    // input from the shell
    /// Returns true when a handle or a ruler end took the press (the globe does not move).
    bool pointer_press(double x, double y, int button, int modifiers);
    void pointer_move(double x, double y);
    void pointer_release(double x, double y, int button, int modifiers);
    void pointer_double_click(double x, double y, int button, int modifiers);
    void pointer_leave();
    /// The fingers on the globe now, each time one comes down, moves or is lifted; none: the
    /// last was lifted. One finger is the left button (a tap clicks, two taps double click,
    /// a handle is dragged), two zoom, turn, move and tilt (globe_camera::TwoFingers).
    /// when: the time it happened, on Host::now()'s clock (nothing: now). A busy platform
    /// tells of it late, and two taps would seem further apart than they were.
    void touch(std::span<const globe_camera::TouchPoint> fingers,
               std::optional<double> when = std::nullopt);
    /// The platform took the touch for something else: it ends without a click.
    void touch_cancel();
    /// The object under the logical pixel, as drawn in the last frame: (id, point index or
    /// -1), or ("", -1).
    std::pair<std::string, long long> object_at(double x, double y) const;
    void update_hover(double x, double y);
    void set_hovered(const std::string& object_id, long long index);
    void wheel(double x, double y, double delta, int modifiers);
    /// Returns true when the key was used.
    bool key(const std::string& name, int modifiers);

    // view
    /// The sky gradient behind the globe; off shows space. zenith and horizon: colours, or
    /// nothing to keep them. height_scale: how much higher the air reaches than in nature,
    /// or nothing to keep it (throws std::invalid_argument outside 0..50). In the lit look,
    /// once the air's tables are there, the sky is the air's: the colours do not apply,
    /// height_scale makes the air taller.
    void set_sky(bool on, const std::optional<std::string>& zenith = std::nullopt,
                 const std::optional<std::string>& horizon = std::nullopt,
                 std::optional<double> height_scale = std::nullopt);
    /// The lit look: the sun's light and the sky's, in linear colour and
    /// the air's colours, on the ground, on ground fills and on lit meshes, which are seen
    /// through the air in front of them (haze), and the sky through the air. Off (the
    /// default) is the flat look: exact colours, as on the 2D map.
    void set_lighting(bool on);
    /// How bright the night side is in the lit look, as its colours look: 0 black, 1 as by
    /// day (default 0.35; throws std::invalid_argument outside 0..1).
    void set_night_brightness(double brightness);
    /// The sun stands behind the viewer, over the left shoulder, so the side in view is
    /// lit; the time does not matter then (off by default).
    void set_sun_follows_camera(bool on);
    /// The sun's shadows in the lit look (on by default): cast by the terrain and by opaque
    /// meshes in view, on the ground and on lit meshes, out to the shadow distance.
    void set_shadows(bool on);
    /// The view depth where shadows end, in metres; 0 (the default) chooses it from the
    /// height above the ground: 40 times that, from 5 km to 200 km (throws
    /// std::invalid_argument below 0 or not finite).
    void set_shadow_distance(double metres);
    /// Vertical exaggeration: heights are drawn factor times as high
    /// above sea level, the terrain's and the objects' alike: sea level + factor x (height
    /// - sea level). 1 (the default) is the natural height. Only the view changes: the
    /// height layer, the cursor's height and the objects' own heights stay true (throws
    /// std::invalid_argument for 0 or less, or not finite).
    void set_vertical_exaggeration(double factor);
    double vertical_exaggeration() const;
    /// The camera's field of view: the angle from the top of the view to its bottom, in
    /// degrees (40 by default); the width follows from the view's shape. The camera stays
    /// where it is: a smaller angle magnifies, a larger one shows more round the same
    /// middle. It is a setting, not part of the view: view_state and apply_view_state leave
    /// it alone, and ranges (fly_to's, follow_object's) stay distances. Throws
    /// std::invalid_argument outside 0.01 to 120 (globe_camera::MIN_FIELD_OF_VIEW,
    /// MAX_FIELD_OF_VIEW), and keeps the angle it had.
    void set_field_of_view(double degrees);
    double field_of_view() const;
    /// Place the camera from outside: the eye (ECEF metres) looking along forward, with up
    /// the picture's up (ECEF; made square to forward, so it need only not lie along it).
    /// It may roll, look anywhere, and stand anywhere: inside the distance limit or beyond
    /// it, below the ground or not. It jumps, and ends a flight, inertia and following;
    /// the pose is kept as given (not lifted above the ground as terrain comes) until the
    /// mouse, the keys or a call move the camera, and the first such move drops the roll.
    /// Throws std::invalid_argument for values that are not numbers, a forward of no
    /// length, or an up along it, and leaves the camera as it was.
    void set_camera_pose(Vec3 eye, Vec3 forward, Vec3 up);
    /// The camera's pose: the eye, forward and up in ECEF (forward and up unit vectors).
    globe_camera::Pose camera_pose() const;
    /// On (the default), the mouse, the wheel and the keys move the camera; off, they leave
    /// it to the application, and clicks, double clicks, hovering and the context menu still
    /// come.
    void set_camera_input(bool on);
    bool camera_input() const;
    /// How far from the Earth's centre the user may take the camera, in metres: 8 Earth
    /// radii by default, from 2 Earth radii to 1e10 m (globe_camera::MAX_DISTANCE; throws
    /// std::invalid_argument outside). A camera beyond it stays where it is.
    void set_max_distance(double metres);
    double max_distance() const;
    /// The rotation from J2000 directions to ECEF the stars are drawn with: an application's
    /// own for the time (with nutation and the rest; MapGlobe's leaves them out), or
    /// nothing for MapGlobe's own (precession and the sidereal time, globe_stars). Throws
    /// std::invalid_argument for a matrix that is not a rotation (within 1e-6).
    void set_star_rotation(std::optional<Mat3> j2000_to_ecef);
    const std::optional<Mat3>& star_rotation() const { return star_rotation_; }
    /// The sun's direction (ECEF) for the next frame: for the time, or following the
    /// camera.
    Vec3 sun_direction() const;
    /// The stars behind the globe, drawn where the sky is dark,
    /// everywhere when the sky is off. brightness: 1 as their magnitudes say, more or less
    /// to show more or fewer of them; nothing keeps it (throws std::invalid_argument
    /// outside 0..100). Nothing shows until a catalogue is given.
    void set_stars(bool on, std::optional<double> brightness = std::nullopt);
    /// The stars to draw (the shell reads the bundled catalogue).
    void set_star_catalogue(const globe_stars::Catalogue& catalogue);
    /// The time the sun and the stars are placed for: unix seconds, UTC; nothing follows
    /// the Host's clock (the default).
    void set_time(std::optional<double> unix_seconds);
    /// set_time's time, or nothing while the view follows the clock.
    std::optional<double> time() const;
    /// The time the next frame shows: set_time's, or the Host's clock now.
    double view_time() const;
    /// Fly to look at lon/lat from range_m. duration < 0 chooses one; 0 jumps.
    void fly_to(double lon, double lat, double range_m, double heading, double tilt,
                double duration);
    void centre_on(double lon, double lat);
    void zoom_to_bbox(double west, double south, double east, double north);
    /// The camera follows an object with a pose (globe_objects::has_pose: a model, a
    /// sphere, a cone, a label): at each frame it looks at the object's origin as drawn (a
    /// label on the ground: the ground under it) from range_m metres, with heading and tilt
    /// (degrees; tilt 0 looks straight down), from where the object is then, with no lag.
    /// Unset, they are as the camera sees the object now. turn: the heading counts from the
    /// object's own (a cone's azimuth; a label has none), so the view turns as the object
    /// does; else from north. Orbiting and zooming go round the object and change them;
    /// panning, looking around, the arrow keys, a fly-to (a double click and the N, U and R
    /// keys among them), a view state, Escape and removing the object (or making it again
    /// without a pose) end it. duration: of the way there, as fly_to's (< 0 chooses one; 0
    /// jumps). Throws std::invalid_argument, and follows as before, for an unknown id, an
    /// object without a pose, a range not above 0, a heading not a number, or a tilt
    /// outside 0 to 175.
    void follow_object(const std::string& object_id, std::optional<double> range_m = std::nullopt,
                       std::optional<double> heading = std::nullopt,
                       std::optional<double> tilt = std::nullopt, bool turn = false,
                       double duration = -1.0);
    /// Stop following: the camera stays where it is.
    void stop_following();
    /// The object the camera follows, or "".
    std::string followed_object() const;
    /// Where the camera following the item looks: its origin as drawn, and its heading;
    /// nothing for an item without a pose.
    std::optional<globe_camera::FollowTarget> follow_target(const globe_objects::Item& item);
    SavedView view_state() const;
    void apply_view_state(const ViewState& state);
    bool is_loading() const;

    // CameraListener
    void camera_changed() override;
    void context_menu(double x, double y) override;
    void clicked(double x, double y) override;
    void double_clicked(double x, double y) override;
    std::optional<Vec3> ground_point(const globe_camera::GlobeCamera& cam, double x,
                                     double y) override;
    /// With terrain: the higher of the height store's ground and the terrain drawn.
    double ground_height(double lon, double lat) override;

    // HostListener
    void image_ready(globe_device::RequestId request_id, int width, int height,
                     std::span<const std::uint8_t> rgba) override;
    void image_failed(globe_device::RequestId request_id, bool missing,
                      double retry_after) override;
    void tile_missing(globe_device::RequestId request_id) override;

    // frames
    void update_cursor();
    /// The pass's frame block (FRAME_UNIFORM_FLOATS).
    std::vector<float> frame_uniforms(double device_width, double device_height,
                                      const globe_device::DeviceCapabilities& caps) const;
    /// How a frame with a large far / near is drawn: DEPTH_RANGE or DEPTH_CLEAR, and the
    /// largest far / near of a slice with the whole depth range.
    void set_depth_slicing(int mode, double max_ratio);
    /// The range image, off by default: each frame also draws, into a colour target of the
    /// screen's size (range_image_target), each pixel's distance from the eye in metres as
    /// float32 bits (little-endian, red the lowest byte), of the ground and the opaque
    /// meshes and models drawn there, from the camera's depth pass (within its depth
    /// buffer's precision); +infinity where they are not (space, the sky, and what only
    /// lines, points and labels cover). It needs depth and colour targets.
    void set_range_image(bool on);
    /// The colour target the last frame drew the range image into, or 0 (off, or the
    /// device cannot).
    int range_image_target() const { return range_target; }
    /// The frame's depth slices, far first, empty.
    std::vector<globe_device::DepthSlice> make_slices(const globe_device::DeviceCapabilities& caps,
                                                      double near_plane, double ground_near,
                                                      double far_plane) const;
    /// Build the frame (plain data) and manage GPU resources through `device`.
    globe_device::Frame render(globe_device::RenderDevice& device);
    /// The frame's shadow pass (globe_shadows), after the draws of the screen's pass: plans
    /// the cascades over the view depths from near_plane (to the shadow distance, at most
    /// far_plane); nothing when the map holds its draws already, or when there are no
    /// shadows (the map is then given back). ground: the height of the ground under the
    /// camera; max_height: of the highest ground or object.
    std::optional<globe_device::RenderPass> shadow_pass(globe_device::RenderDevice& device,
                                                        double near_plane, double far_plane,
                                                        double ground, double max_height);
    /// The camera's depth targets for this many slices (made or remade at the screen's
    /// size), when wanted and the device has depth targets; else none (those there are
    /// given back).
    std::vector<int> camera_depth_targets(globe_device::RenderDevice& device, std::size_t slices,
                                          bool wanted);
    /// The range image's colour target (made or remade at the screen's size), when wanted
    /// and the device can make one; else 0 (the one there is given back).
    int make_range_target(globe_device::RenderDevice& device, bool wanted);

private:
    SceneListener default_listener_;
    globe_chunks::ChunkedSets& sets_of(globe_objects::PartKind kind);
    void move_object(const std::string& object_id, SceneObject& entry, globe_objects::Item item);
};

} // namespace mapglobe::globe_scene
