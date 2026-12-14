// The MapGlobe demo window: the globe with
// menus for layers, places, test views, test objects and points, a frame rate
// measurement, and the controls.

#pragma once

#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/qt/globe_widget.hpp>

#include <QMainWindow>
#include <string>
#include <utility>
#include <vector>

class QAction;
class QLabel;
class QMenu;
class QMessageBox;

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
    /// Fly to a place of the Go to menu, by its name. Returns false for none of that name.
    bool go_to_place(const QString& name);
    /// The frame rate here: the view swings to the sides and back, without moving. The result
    /// is shown in a message box and written to the log (the browser's console).
    void measure_frame_rate_here();

private:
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
