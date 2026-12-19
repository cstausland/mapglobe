// The MapGlobe demo window: the globe with
// menus for layers, places, test views, test objects and points, a frame rate
// measurement, and the controls; and a playback bar for the moving aircraft and the
// satellite's camera, whose time is the window's own (a timer and a slider), the camera
// following one of them. The satellite camera's view is drawn off the screen and shown in
// a corner.

#pragma once

#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/qt/globe_widget.hpp>
#include <mapglobe/qt/offscreen_globe.hpp>

#include <QElapsedTimer>
#include <QMainWindow>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QMenu;
class QMessageBox;
class QSlider;
class QTimer;
class QToolBar;

namespace mapglobe::demo {

class DemoWindow : public QMainWindow {
public:
    explicit DemoWindow(const QString& tiles_dir);
    /// Off the screen: add the test objects and points, wait for the tiles, and save the
    /// globe's image (for checks without a display). Returns false if it was not saved.
    bool check(const QString& path);
    /// Terrain on or off, as the View menu turns it.
    void set_terrain(bool on);
    /// The lit look on or off, as the View menu turns it.
    void set_lighting(bool on);
    /// The volume trial's made-up 3D grid in a frame (lonlat, local or polar), and the view
    /// of it.
    void add_test_volume(const std::string& frame = "lonlat");
    /// The moving aircraft, with their trails, sensors and labels, playing (Tests menu).
    void add_test_moving();
    /// The satellite with its camera, its orbit and the ground it has seen, playing; the
    /// camera's view in the top left corner (Tests menu).
    void add_test_sensor();
    /// Fly to a place of the Go to menu, by its name. Returns false for none of that name.
    bool go_to_place(const QString& name);
    /// The frame rate here: the view swings to the sides and back, without moving. The result
    /// is shown in a message box and written to the log (the browser's console).
    void measure_frame_rate_here();

private:
    QString tiles_dir_;
    qt::GlobeWidget* globe_;
    QLabel* status_label_;
    QLabel* object_label_;
    QLabel* attribution_label_;
    QAction* lit_action_ = nullptr;
    QAction* terrain_action_ = nullptr;
    QAction* sky_action_ = nullptr;
    QAction* coastlines_action_ = nullptr;
    std::vector<QAction*> layer_actions_;
    std::vector<std::string> test_object_ids_;
    QString highlighted_;
    QMenu* context_menu_ = nullptr;
    QMessageBox* help_box_ = nullptr;
    double menu_lon_ = 0.0;
    double menu_lat_ = 0.0;
    // The playback of the moving aircraft: the window keeps the time
    QToolBar* playback_ = nullptr;
    QAction* play_action_ = nullptr;
    QSlider* time_slider_ = nullptr;
    QLabel* time_label_ = nullptr;
    QComboBox* speed_box_ = nullptr;
    QCheckBox* follow_box_ = nullptr;
    QTimer* play_timer_ = nullptr;
    QElapsedTimer play_clock_;
    double play_time_ = 0.0; // seconds into the play
    bool moving_on_ = false; // the aircraft are shown
    bool sensor_on_ = false; // the satellite is
    // The satellite camera's view, drawn off the screen
    std::unique_ptr<qt::OffscreenGlobe> camera_;

    qt::GlobeView& view() { return globe_->view(); }
    void build_menus();
    void layers_changed();
    void sync_actions();
    void go_to_test(int index);
    void add_test_objects();
    void add_test_shapes();
    void add_test_models();
    void add_test_volumes();
    /// Adds or replaces objects, keeping their ids for "Remove the test ...".
    void add_tests(const std::vector<std::pair<std::string, globe_objects::Item>>& objects);
    void add_test_points();
    void remove_test_objects();
    void build_playback();
    void set_playing(bool on);
    /// The timer's tick: the time on by the time since the last, times the speed.
    void play_tick();
    /// Everything moving where it is at this time: poses and trails, in two calls; the
    /// satellite's pose, the ground it has seen, and its camera's view.
    void set_play_time(double seconds);
    /// The satellite camera's view at a pose (eye, centre line, up; ECEF), with the angle it
    /// looks to the side, in the top left corner.
    void show_camera_view(Vec3 eye, Vec3 forward, Vec3 up, double look);
    /// The camera follows an aircraft: from behind, turning with it, or north up.
    void follow_aircraft(const std::string& name, bool from_behind);
    void sync_follow();
    QImage legend_image() const;
    void object_clicked(const QString& object_id);
    QString graphics_text();
    QString stores_text();
    /// A message box that does not wait for its answer (in the browser, a box that waits
    /// would stop the page).
    void show_message(const QString& title, const QString& text);
    void measure_frame_rate();
    void save_image();
    void show_controls();
    void show_context_menu(const QString& object_id, double lon, double lat, QPoint position);
};

} // namespace mapglobe::demo
