// GlobeView: a globe without a toolkit or a GPU library: the scene, the tile sets and layers,
// the terrain, the globe's own data, the status, and the widget-level API, named as a 2D map
// widget's often is.
//
// A platform derives from it: it makes the Host, draws the frames on its RenderDevice, turns
// its events into calls, and gives what the protected functions ask for.
// mapglobe::qt::GlobeView is Qt's.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace mapglobe::globe_view {

/// The globe's data files (data/): Natural Earth 1:50m coastlines, and the Yale Bright Star
/// Catalogue. The geoid's grid is globe_geoid::GEOID_FILE.
inline constexpr const char* COASTLINE_FILE = "ne_50m_coastline.bin";
inline constexpr const char* STARS_FILE = "bsc5_stars.csv";

/// What GlobeView tells its shell: the signals a 2D map widget often has, with their
/// arguments, and what the widget needs.
class GlobeViewListener {
public:
    virtual ~GlobeViewListener() = default;
    /// Ask for a frame (QWidget::update).
    virtual void update_requested() {}
    virtual void status_changed(const std::string& /*text*/) {}
    virtual void view_changed() {}
    /// object_id "" for none; lon, lat NaN off the globe; x, y in logical pixels.
    virtual void context_menu_requested(const std::string& /*object_id*/, double /*lon*/,
                                        double /*lat*/, double /*x*/, double /*y*/) {}
    /// modifiers: globe_camera MOD_* bits.
    virtual void double_clicked(const std::string& /*object_id*/, double /*lon*/, double /*lat*/,
                                int /*modifiers*/) {}
    virtual void empty_clicked(double /*lon*/, double /*lat*/) {}
    virtual void object_hovered(const std::string& /*object_id*/) {}
    virtual void object_clicked(const std::string& /*object_id*/) {}
    /// A point of a point set: object id ("" for none) and point number.
    virtual void point_hovered(const std::string& /*object_id*/, long long /*index*/) {}
    virtual void point_clicked(const std::string& /*object_id*/, long long /*index*/,
                               double /*lon*/, double /*lat*/) {}
    virtual void handle_dragged(const std::string& /*handle_id*/, double /*lon*/, double /*lat*/) {}
    virtual void handle_released(const std::string& /*handle_id*/, double /*lon*/, double /*lat*/) {
    }
    virtual void handle_clicked(const std::string& /*handle_id*/) {}
    virtual void handle_drag_refused(const std::string& /*handle_id*/) {}
    virtual void ruler_changed() {}
    virtual void ruler_enabled_changed(bool /*on*/) {}
    /// "" (the widget's own), "move", "point" or "cross".
    virtual void pointer_shape(const std::string& /*shape*/) {}
};

/// What draws the globe.
struct GraphicsInfo {
    std::string backend;     // D3D11, D3D12, Vulkan, OpenGL, Metal
    std::string device;      // the GPU's name
    std::string device_type; // "software" when the CPU draws
    int max_texture_size = 0;
    long long frames = 0;  // frames drawn so far
    double frame_ms = 0.0; // CPU time of the last one (core and submission)
};

/// "69.30000°N  16.00000°E".
std::string format_lon_lat(double lon, double lat);
/// "12 345 km", "123.45 km", "12.3 m".
std::string format_distance(double metres);

/// An image: RGBA, top row first.
struct LabelImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

/// Owner: the platform's shell. One thread, the Host's, uses it.
class GlobeView {
public:
    /// A globe over this Host, which must hand its answers to scene(). It shows nothing until
    /// it is given layers.
    explicit GlobeView(std::shared_ptr<globe_device::Host> host);
    virtual ~GlobeView();
    GlobeView(const GlobeView&) = delete;
    GlobeView& operator=(const GlobeView&) = delete;

    void set_listener(GlobeViewListener* listener);
    globe_scene::GlobeScene& scene() { return *scene_; }
    const globe_scene::GlobeScene& scene() const { return *scene_; }
    globe_device::Host& host() { return *host_; }
    /// A message about the tiles (no basemaps.json, nothing the globe can show), or "".
    const std::string& notice() const { return notice_; }

    // input, in logical pixels (globe_camera BUTTON_* and MOD_*)
    /// True when a handle or a ruler end took the press (the globe does not move).
    bool press(double x, double y, int button, int modifiers);
    void move(double x, double y);
    void release(double x, double y, int button, int modifiers);
    void double_click(double x, double y, int button, int modifiers);
    void wheel(double x, double y, double delta, int modifiers);
    /// Key names as GlobeScene::key ("Left", "Plus", "N", ...). True when used.
    bool key(const std::string& name, int modifiers);
    void leave();
    /// The fingers on the globe now (GlobeScene::touch), and a touch taken away from it.
    void touch(std::span<const globe_camera::TouchPoint> fingers,
               std::optional<double> when = std::nullopt) {
        scene_->touch(fingers, when);
    }
    void touch_cancel() { scene_->touch_cancel(); }
    /// The scene's pointer shape now ("", "move", "point", "cross").
    const std::string& pointer_shape() const { return scene_->shape; }

    // the globe's data
    /// Where the data that is not in the program is fetched from (COASTLINE_FILE,
    /// STARS_FILE, and the geoid's grid unless set_geoid_url says otherwise): an address that
    /// a file's name is put after, so ending in "/". Each is fetched when it is first shown,
    /// and shows when it has come (is_busy meanwhile); the globe does not wait for it.
    /// mapglobe::qt::GlobeView has them in the program and fetches none of them.
    virtual void set_data_url(const std::string& url) { data_url_ = url; }
    const std::string& data_url() const { return data_url_; }
    /// Such a file's bytes, from the application, in place of the one fetched or bundled.
    /// Set it before what it is for is first shown. Not for the geoid's grid.
    void set_data(const std::string& file, std::vector<std::uint8_t> bytes);
    /// The files that could not be had, with why, or "". Showing one again tries again.
    std::string data_error() const;

    // tile sets and layers
    /// Make these tile sets available: an application's own list, downloaded and kept
    /// nowhere by the view. Returns the names of those the globe can show (Web Mercator and
    /// EPSG:4326). The list replaces the one the last call gave: a tile set of that one that
    /// is not in this one is no longer offered. root: where the Host finds tiles that are
    /// looked for before the download, as <root>/<folder>/z/y/x.<extension>; "", or an entry
    /// with the folder "": nowhere.
    std::vector<std::string> load_basemap_entries(const std::vector<globe_tiles::TileSet>& entries,
                                                  const std::string& root = "");
    /// Names of the loaded tile sets the globe can show over the whole globe (Web Mercator
    /// and EPSG:4326).
    std::vector<std::string> available_tile_sets() const;
    /// Names of the loaded polar tile sets (EPSG:3413, 3031, 3575, ...). The globe draws
    /// them at their pole's cap only, poleward of 82.05 (the default feather), over the
    /// layers below: put them over a Web Mercator layer to fill its hole at the pole.
    std::vector<std::string> polar_tile_sets() const;
    std::string tile_set_title(const std::string& name) const;
    /// The imagery layers by tile set name, bottom first. Layers already shown keep their
    /// loaded tiles, unless their store files, folder or address changed (load_basemaps()
    /// again, with new packages): set_layers(layer_names()) then gives them the new ones.
    void set_layers(const std::vector<std::string>& names);
    std::vector<std::string> layer_names() const;
    void set_layer_visible(const std::string& name, bool on);
    void set_layer_opacity(const std::string& name, double opacity);
    /// How strongly the terrain's relief shades a layer in the lit look: 1 (the default)
    /// fully, 0 not at all, for maps with relief painted in (throws std::invalid_argument
    /// outside 0..1). Day and night shade it either way.
    void set_layer_shading(const std::string& name, double shading);
    /// Over how many degrees before 85.05 a Web Mercator layer turns into its cap colour
    /// (or fades out, while it has none), and polar layers fade in before that (default 1.5).
    void set_pole_feather(double degrees);
    /// The User-Agent sent with tile downloads (default "MapGlobe/0.1").
    void set_user_agent(const std::string& user_agent);
    /// The attributions of the visible layers, top layer first.
    std::string attribution() const;

    // terrain
    /// An application's own height sources, in their order (the most detailed first), with
    /// the folder of their store files (root; "" for none). Throws std::invalid_argument
    /// for two of one name.
    void set_height_sources(std::vector<globe_heights::HeightSource> sources,
                            const std::string& root);
    std::vector<std::string> height_sources() const;
    /// The folder of the height sources' store files, or "".
    const std::string& heights_root() const { return heights_root_; }
    /// The height layer over this view's Host, for other users in the program (a tool's
    /// prepare and sample): made the first time it is asked for, with the bundled geoid
    /// (decoded then, about 0.3 s), and anew when the sources change. In the browser, or
    /// with a geoid URL, it has no geoid until the grid has been fetched (has_geoid; turning
    /// terrain on fetches it), and requests that need one are refused until then.
    /// Valid while the view lives and its sources stay; prepare() from the GUI thread with a
    /// callback (never prepare_and_wait there), or prepare_and_wait() from another thread.
    globe_heights::Heights& heights();
    /// Terrain (off by default): the height store prepares the heights of the surface
    /// tiles drawn, and the ground is theirs (the surface's meshes, fly_to's target). Lines,
    /// fills and points on the ground lie on the meshes drawn, and walls and drop lines reach
    /// down to them. Objects' heights count from the ground or from sea level as their
    /// altitude_mode says. The cursor, clicks, picking and handles are on the terrain drawn;
    /// the camera stays above it, zooms towards the point under the cursor, and its near
    /// plane sees slopes close by. In the browser, or with a geoid URL, the geoid's grid is
    /// fetched first, and the terrain shows once it has come (is_busy meanwhile).
    void set_terrain(bool on);
    bool terrain() const { return terrain_; }
    /// Where the geoid's grid (globe_geoid::GEOID_FILE, 8.9 MB) is fetched from, the first
    /// time terrain is turned on: "" (the default) is the file under data_url();
    /// mapglobe::qt::GlobeView has the grid bundled on the desktop and, in the browser, takes
    /// the file beside the page. Another site's must allow the page to fetch it (CORS). Set it
    /// before terrain is turned on.
    void set_geoid_url(const std::string& url) { geoid_url_ = url; }
    const std::string& geoid_url() const { return geoid_url_; }
    /// The geoid's grid is being fetched; why it could not be, or "".
    bool geoid_loading() const { return geoid_loading_; }
    const std::string& geoid_error() const { return geoid_error_; }

    // lines and points
    /// Add or replace polylines. starts: each line's first point (empty: one line).
    void add_lines(const std::string& name, std::span<const double> lons,
                   std::span<const double> lats, std::span<const std::int64_t> starts = {},
                   const std::string& colour = "#000000", double width = 1.0, double dash = 0.0,
                   double gap = 0.0, double height = 0.0, double densify = 0.1);
    void remove_lines(const std::string& name);
    void set_lines_visible(const std::string& name, bool on);
    /// Add or replace points drawn as circles of `size` pixels. heights: one per point or
    /// one for all.
    void add_points(const std::string& name, std::span<const double> lons,
                    std::span<const double> lats, std::span<const double> heights,
                    const std::string& colour = "#ff0000", double size = 6.0,
                    const std::string& outline_colour = "#ffffff", double outline_width = 1.0);
    void remove_points(const std::string& name);
    void set_points_visible(const std::string& name, bool on);
    /// Natural Earth 1:50m coastlines (bundled).
    void set_coastlines(bool on, const std::string& colour = "#c0304050", double width = 1.0);
    /// Meridians and parallels, dashed, every 30 to 1 degrees depending on the zoom.
    /// Whether the coastlines are on.
    bool coastlines() const { return coastlines_on_; }
    void set_graticule(bool on);

    // objects
    /// Add or replace an object, as MapWidget.add_object. Throws std::invalid_argument for
    /// an item that cannot be shown.
    void add_object(const globe_objects::Item& item, const std::string& object_id);
    void remove_object_id(const std::string& object_id);
    void set_object_visible(const std::string& object_id, bool on);
    void set_object_z(const std::string& object_id, double z);
    /// A halo under the object's lines and points, like the 2D selection halo.
    void set_object_highlighted(const std::string& object_id, bool on);
    /// Move a model, a sphere, a cone or a label without building it again
    /// (GlobeScene::set_object_pose). Throws std::invalid_argument as it does.
    void set_object_pose(const std::string& object_id, const globe_objects::Pose& pose);
    /// Many at once, poses[i] for object_ids[i]; none moves if one is refused.
    void set_object_poses(std::span<const std::string> object_ids,
                          std::span<const globe_objects::Pose> poses);
    /// Show a measured shape's measures from `from` to `to`, without building it again
    /// (GlobeScene::set_object_range). Throws std::invalid_argument as it does.
    void set_object_range(const std::string& object_id, double from, double to);
    /// Many at once, froms[i] to tos[i] for object_ids[i]; none changes if one is refused.
    void set_object_ranges(std::span<const std::string> object_ids, std::span<const double> froms,
                           std::span<const double> tos);
    /// Move a shape or a mesh wholly in the air as a whole, without building it again
    /// (GlobeScene::set_object_transform); nothing: back where its points are. Throws
    /// std::invalid_argument as it does.
    void set_object_transform(const std::string& object_id,
                              const std::optional<globe_objects::Transform>& transform);
    /// Many at once, transforms[i] for object_ids[i]; none moves if one is refused.
    void set_object_transforms(std::span<const std::string> object_ids,
                               std::span<const globe_objects::Transform> transforms);
    /// Add or replace an object of straight segments, a colour each (or one for all)
    /// (GlobeScene::set_segments). Throws std::invalid_argument as it does.
    void set_segments(const std::string& object_id, std::span<const globe_objects::GeoPoint> starts,
                      std::span<const globe_objects::GeoPoint> ends,
                      std::span<const std::string> colours, double width = 2.0);
    /// A point set's points given anew (GlobeScene::set_object_points). Throws
    /// std::invalid_argument as it does.
    void set_object_points(const std::string& object_id, std::span<const double> lons,
                           std::span<const double> lats, std::span<const double> alts = {});
    /// A grid's values given anew (GlobeScene::set_grid_values). Throws
    /// std::invalid_argument as it does.
    void set_grid_values(const std::string& object_id, std::span<const float> levels);
    std::vector<std::string> object_ids() const;
    /// The object under a point (logical pixels), as last drawn: (id, point number or -1).
    std::pair<std::string, long long> object_at(double x, double y) const;
    void set_tile_download_enabled(bool on);
    bool tile_download_enabled() const;

    // editing: handles, guides and the ruler
    void
    set_handles(const std::vector<std::tuple<std::string, double, double, std::string>>& handles);
    void set_selected_handle(const std::string& handle_id);
    void set_fixed_handles(const std::vector<std::string>& handle_ids);
    void move_handle(const std::string& handle_id, double lon, double lat);
    void clear_handles();
    std::vector<std::string> handle_ids() const;
    bool handle_drag_active() const;
    void cancel_handle_drag();
    void set_handle_guides(std::vector<globe_editing::Guide> lines);
    void set_ruler_enabled(bool enabled);
    bool ruler_enabled() const;
    void set_ruler(double lon1, double lat1, double lon2, double lat2, bool measuring = false);
    void start_ruler(double lon, double lat);
    void clear_ruler();
    std::optional<globe_editing::Ruler> ruler() const;
    bool ruler_measuring() const;
    void ruler_escape();

    // overlays
    /// Show an image, RGBA bytes (device pixels, top row first), in a corner of the view
    /// (top-left, top-right, bottom-left, bottom-right), at its own size. Setting a name
    /// again replaces it.
    void set_overlay_rgba(const std::string& name, int width, int height,
                          std::span<const std::uint8_t> rgba,
                          const std::string& corner = "bottom-right", double margin = 8.0);
    void remove_overlay(const std::string& name);
    /// Show the layers' attribution in the bottom right corner (off by default).
    void set_attribution_overlay(bool on);
    /// The widget's device pixel ratio (QWidget::devicePixelRatioF), for the images
    /// GlobeView draws itself (the attribution). The shells set it when they are made and
    /// in each initialize().
    void set_device_pixel_ratio(double ratio);

    // the view
    void center_on(double lon, double lat);
    /// The sky gradient (on by default); off shows black space. In the lit look the sky is
    /// the air's: the colours do not apply there, height_scale makes the air taller.
    void set_sky(bool on, const std::optional<std::string>& zenith = std::nullopt,
                 const std::optional<std::string>& horizon = std::nullopt,
                 std::optional<double> height_scale = std::nullopt);
    void fly_to(double lon, double lat, double range_m, double heading = 0.0, double tilt = 0.0,
                double duration = -1.0);
    void zoom_to_bbox(double west, double south, double east, double north);
    /// The camera follows a model, a sphere, a cone or a label as it moves, keeping its
    /// range, heading and tilt to it (GlobeScene::follow_object, which says what ends it).
    /// Throws std::invalid_argument as it does.
    void follow_object(const std::string& object_id, std::optional<double> range_m = std::nullopt,
                       std::optional<double> heading = std::nullopt,
                       std::optional<double> tilt = std::nullopt, bool turn = false,
                       double duration = -1.0);
    /// Stop following: the camera stays where it is.
    void stop_following();
    /// The object the camera follows, or "".
    std::string followed_object() const;
    globe_scene::SavedView view_state() const;
    void apply_view_state(const globe_scene::ViewState& state);
    /// The lit look (off by default: the flat look, exact colours as on the 2D map): the
    /// sun's light and the sky's on the ground and on lit meshes, in the air's colours, day
    /// and night, the hills shaded; the sky through the air, from the ground and from space,
    /// with the sun's disc; far ground and objects hazed by the air in front of them; at
    /// night the stars come out. Lines, points and labels keep their colours.
    void set_lighting(bool on);
    bool lighting() const;
    /// How bright the night side is in the lit look, as its colours look: 0 black, 1 as by
    /// day (default 0.35; throws std::invalid_argument outside 0..1).
    void set_night_brightness(double brightness);
    double night_brightness() const;
    /// The sun stands behind the viewer, over the left shoulder, so the side in view is
    /// lit, whatever the time (off by default).
    void set_sun_follows_camera(bool on);
    bool sun_follows_camera() const;
    /// The sun's shadows in the lit look (on by default): cast by the terrain and by opaque
    /// meshes in view, on the ground and on lit meshes, out to the shadow distance.
    void set_shadows(bool on);
    bool shadows() const;
    /// The view depth where shadows end, in metres; 0 (the default) chooses it from the
    /// height above the ground: 40 times that, from 5 km to 200 km (throws
    /// std::invalid_argument below 0 or not finite).
    void set_shadow_distance(double metres);
    double shadow_distance() const;
    /// Vertical exaggeration: heights drawn factor times as high above sea level, the
    /// terrain's and the objects' alike; 1 (the default) is the natural height. Only the
    /// view changes: the height layer, the cursor's height and the objects' own heights stay
    /// true (throws std::invalid_argument for 0 or less, or not finite).
    void set_vertical_exaggeration(double factor);
    double vertical_exaggeration() const;
    /// The camera's field of view: the angle from the top of the view to its bottom, in
    /// degrees (40 by default); the width follows from the view's shape. The camera stays
    /// where it is: a smaller angle magnifies, a larger one shows more round the same
    /// middle. A setting for the application to keep, not part of the view state (throws
    /// std::invalid_argument outside 0.01 to 120).
    void set_field_of_view(double degrees);
    double field_of_view() const;
    /// The camera placed from outside, with a roll, anywhere (GlobeScene::set_camera_pose):
    /// the eye, forward and up in ECEF.
    void set_camera_pose(Vec3 eye, Vec3 forward, Vec3 up);
    globe_camera::Pose camera_pose() const;
    /// Off: the mouse, the wheel and the keys leave the camera to the application
    /// (GlobeScene::set_camera_input).
    void set_camera_input(bool on);
    bool camera_input() const;
    /// How far from the Earth's centre the user may take the camera (GlobeScene).
    void set_max_distance(double metres);
    double max_distance() const;
    /// The stars' J2000 -> ECEF rotation, the application's, or nothing for MapGlobe's own
    /// (GlobeScene::set_star_rotation).
    void set_star_rotation(std::optional<Mat3> j2000_to_ecef);
    /// The stars behind the globe, off by default: the bundled catalogue (or the one given
    /// to set_star_catalogue), drawn where the sky is dark, everywhere with the sky off.
    /// brightness: 1 as their magnitudes say, more to show fainter ones; nothing keeps it
    /// (throws std::invalid_argument outside 0..100).
    void set_stars(bool on, std::optional<double> brightness = std::nullopt);
    bool stars() const;
    double star_brightness() const;
    /// Draw these stars in place of the bundled ones.
    void set_star_catalogue(const globe_stars::Catalogue& catalogue);
    /// The time the sun and the stars are placed for: unix seconds, UTC. Nothing (the
    /// default) follows the clock.
    void set_time(std::optional<double> unix_seconds);
    std::optional<double> time() const;
    void set_double_click_zoom(bool on);
    void set_inertia(bool on);
    /// False (default): panning turns the globe like a trackball. True: north stays up.
    void set_keep_north(bool on);
    bool keep_north() const;
    /// How a frame with a large far / near is drawn (GlobeDepth DEPTH_RANGE, DEPTH_CLEAR).
    void set_depth_slicing(int mode, double max_ratio);
    void set_tile_edges(bool on);
    bool is_loading() const;
    /// Tiles, or symbol, label and icon images, or (with terrain) heights, or (lit) the
    /// atmosphere's tables, still on their way, or what lies on the terrain still to be put
    /// on it.
    bool is_busy() const;
    GraphicsInfo graphics_info() const;
    /// The status bar text: the cursor's position, the eye, the tiles, the graphics.
    std::string status_text() const;

protected:
    using Bytes = std::span<const std::uint8_t>;
    /// A data file's bytes (valid during the call), or why there are none.
    using DataDone = std::function<void(Bytes, const std::string& error)>;
    /// A tile set and where its tiles are.
    struct TileSource {
        globe_tiles::TileSet tile_set;
        std::string root;                  // the folder its paths are under
        std::vector<std::string> packages; // its offline packages (paths)
        std::string cache;                 // its cache file; "" without a store
    };

    // What a platform gives. None is called by the constructor.
    /// The capabilities of the device that draws.
    virtual const globe_device::DeviceCapabilities& capabilities() const;
    /// Read one of the globe's data files and call `done` once, now or later on the Host's
    /// thread. This one fetches it from data_url().
    virtual void load_data(const std::string& file, DataDone done);
    /// The geoid the platform has at hand, or nothing (this one): then it is fetched.
    virtual std::shared_ptr<const globe_geoid::Geoid> platform_geoid() { return nullptr; }
    /// Where the geoid's grid is fetched from while geoid_url() is "".
    virtual std::string default_geoid_url() const;
    /// The height layer of these sources. This one makes it over the Host.
    virtual std::shared_ptr<globe_heights::Heights>
    make_height_layer(const std::vector<globe_heights::HeightSource>& sources,
                      const std::string& root, std::shared_ptr<const globe_geoid::Geoid> geoid);
    /// The attribution's text as an image, in device pixels at this ratio; nothing (this
    /// one) shows none.
    virtual std::optional<LabelImage> attribution_image(const std::string& text, double ratio);

    // For the platform.
    GlobeViewListener& listener() { return *listener_; }
    void set_notice(std::string notice) { notice_ = std::move(notice); }
    /// A frame has been drawn, in this much CPU time.
    void frame_drawn(double ms);
    /// Make tile sets available (replace: as load_basemap_entries). Returns the names of
    /// those the globe can show.
    std::vector<std::string> add_tile_sources(std::vector<TileSource> sources, bool replace);
    /// A shown layer, or nothing.
    std::shared_ptr<globe_tiles::ImageryLayer> layer(const std::string& name) const;

private:
    class SceneEvents;

    GlobeViewListener default_listener_;
    GlobeViewListener* listener_;
    std::shared_ptr<globe_device::Host> host_; // before what uses it: it goes last
    // terrain
    std::vector<globe_heights::HeightSource> height_sources_;
    std::string heights_root_;
    std::shared_ptr<globe_heights::Heights> heights_; // made when first asked for
    bool terrain_ = false;
    std::string geoid_url_;
    std::shared_ptr<const globe_geoid::Geoid> geoid_; // fetched (set_geoid_url)
    bool geoid_loading_ = false;
    std::string geoid_error_;
    std::string user_agent_ = "MapGlobe/0.1";
    std::vector<std::string> entry_sets_; // the tile sets the last load_basemap_entries() gave
    std::unique_ptr<globe_scene::GlobeScene> scene_;
    std::unique_ptr<SceneEvents> events_;
    /// name -> where its tiles are, in the order first loaded.
    std::vector<std::pair<std::string, TileSource>> tile_sets_;
    std::map<std::string, std::shared_ptr<globe_tiles::ImageryLayer>> layer_objects_;
    std::string notice_;
    bool attribution_overlay_ = false;
    bool stars_given_ = false; // a star catalogue is with the scene
    double device_pixel_ratio_ = 1.0;
    double frame_ms_ = 0.0;
    long long frame_count_ = 0;
    // the globe's data
    std::string data_url_;
    std::map<std::string, std::vector<std::uint8_t>> given_data_;
    std::set<std::string> data_loading_;
    std::map<std::string, std::string> data_errors_; // file -> why
    bool coastlines_on_ = false;
    std::string coastline_colour_;
    double coastline_width_ = 1.0;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0); // gone with the view

    const TileSource* find_tile_set(const std::string& name) const;
    const std::shared_ptr<globe_heights::Heights>& height_layer();
    /// The geoid a new height layer gets: fetched, else bundled, else none (to fetch).
    std::shared_ptr<const globe_geoid::Geoid> view_geoid();
    /// Have a data file read (given, or load_data) and used, unless it is on its way.
    void read_data(const std::string& file, std::function<void(Bytes)> use);
    /// The scene's height layer as terrain_ says, once the layer has its geoid.
    void apply_terrain();
    /// Fetch the geoid's grid, then give it to the layer (geoid_done).
    void fetch_geoid();
    void geoid_done(std::shared_ptr<const globe_geoid::Geoid> geoid, const std::string& error);
    void update_attribution_overlay();
    void emit_status();
};

} // namespace mapglobe::globe_view
