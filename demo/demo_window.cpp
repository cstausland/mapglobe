#include "demo_window.hpp"

#include "demo_camera_view.hpp"
#include "demo_model.hpp"
#include "demo_moving.hpp"
#include "demo_objects.hpp"
#include "demo_picture.hpp"
#include "demo_sensor.hpp"
#include "demo_volume.hpp"

#include <mapglobe/core/globe_math.hpp>

#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QGuiApplication>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QRhiWidget>
#include <QSlider>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <random>
#include <stdexcept>

namespace mapglobe::demo {

namespace {

const char* CONTROLS_HELP = R"(Mouse (as in Google Earth)
  Left drag: pan (the grabbed point follows the cursor), with inertia. The globe
    turns like a trackball, so north drifts on long drags: press N
    (View menu: "Keep north up while panning" holds it instead)
  Wheel: zoom towards the cursor
  Right drag up/down: zoom
  Right click: context menu
  Middle drag, or Shift + left drag: tilt (up/down) and turn (left/right)
  Ctrl + left drag: look around from where you are
  Shift + wheel: tilt
  Double click: zoom in on that point; double right click: zoom out

Following an aircraft (Tests: Moving; or right click one) or the satellite
  Orbiting and zooming go round it; panning, looking around, the arrows,
  a double click, N, U, R or Esc stop it

Keys
  Arrows: pan; with Shift: tilt and turn; with Ctrl: look around
  + / -, PgUp / PgDn: zoom
  N: north up    U: look straight down    R: both
  L: lighting (the sun at the current time, or following the camera)
  T: show surface tile edges
  Esc: stop)";

struct Place {
    const char* name;
    double lon, lat, range_m, tilt;
};

const Place PLACES[] = {
    {"Whole Earth", 15.0, 50.0, 18000000.0, 0.0},
    {"Northern Europe", 15.0, 63.0, 3500000.0, 0.0},
    {"Andøya", 16.0, 69.2, 150000.0, 0.0},
    {"Lofoten, low and tilted", 13.9, 68.15, 25000.0, 78.0},
    {"Svalbard", 17.0, 78.6, 900000.0, 0.0},
    {"North Pole", 0.0, 90.0, 3000000.0, 0.0},
    {"North Pole, edge of Web Mercator, tilted", 20.0, 83.0, 900000.0, 60.0},
    {"Bering Strait (antimeridian)", -172.0, 65.5, 1500000.0, 0.0},
};

/// Views for checking depth and precision: a camera state, and a line to add first.
struct TestView {
    const char* name;
    double lon, lat, height, heading, tilt;
    bool line;
};

const TestView TESTS[] = {
    {"Depth: 3 km up, a flight path 10 m below the camera", 15.0, 68.5, 3000.0, 30.0, 85.0, true},
    {"Precision: 10 m above a coastline point, looking down", 14.6289, 68.19849, 10.0, 0.0, 0.0,
     false},
};

constexpr int TEST_POINTS = 100000;
constexpr double MEASURE_SECONDS = 6.0;

globe_scene::ViewState view_of(double lon, double lat, double height, double heading, double tilt) {
    globe_scene::ViewState state;
    state.lon = lon;
    state.lat = lat;
    state.height = height;
    state.heading = heading;
    state.tilt = tilt;
    return state;
}

} // namespace

DemoWindow::DemoWindow(const QString& tiles_dir) : tiles_dir_(tiles_dir) {
    setWindowTitle(QStringLiteral("MapGlobe demo (C++)"));
    globe_ = new qt::GlobeWidget(tiles_dir, {}, this);
    setCentralWidget(globe_);
    status_label_ = new QLabel(this);
    statusBar()->addWidget(status_label_, 1);
    object_label_ = new QLabel(this);
    statusBar()->addPermanentWidget(object_label_);
    attribution_label_ = new QLabel(QString::fromStdString(view().attribution()), this);
    statusBar()->addPermanentWidget(attribution_label_);
    connect(globe_, &qt::GlobeWidget::statusChanged, status_label_, &QLabel::setText);
    connect(globe_, &qt::GlobeWidget::objectHovered, object_label_, &QLabel::setText);
    // A point's, a grid's cell's or a model's node's index after the object's name
    connect(globe_, &qt::GlobeWidget::pointHovered, this,
            [this](const QString& object_id, int index) {
                if (!object_id.isEmpty()) {
                    object_label_->setText(QStringLiteral("%1 [%2]").arg(object_id).arg(index));
                }
            });
    connect(globe_, &qt::GlobeWidget::objectClicked, this,
            [this](const QString& object_id) { object_clicked(object_id); });
    connect(globe_, &qt::GlobeWidget::contextMenuRequested, this,
            [this](const QString& object_id, double lon, double lat, QPoint position) {
                show_context_menu(object_id, lon, lat, position);
            });
    connect(globe_, &qt::GlobeWidget::viewChanged, this, [this]() { sync_actions(); });
    build_menus();
    build_playback();
    view().apply_view_state(view_of(15.0, 58.0, 16000000.0, 0.0, 0.0));
    globe_->rhi_widget()->setFocus();
}

void DemoWindow::build_menus() {
    QMenu* file_menu = menuBar()->addMenu(QStringLiteral("&File"));
    QAction* save = file_menu->addAction(QStringLiteral("Save image..."));
    save->setShortcut(QKeySequence::Save);
    connect(save, &QAction::triggered, this, [this]() { save_image(); });
    QAction* quit = file_menu->addAction(QStringLiteral("Quit"));
    quit->setShortcut(QKeySequence::Quit);
    connect(quit, &QAction::triggered, this, &QWidget::close);

    QMenu* view_menu = menuBar()->addMenu(QStringLiteral("&View"));
    lit_action_ = view_menu->addAction(QStringLiteral("Lighting (L)"));
    lit_action_->setCheckable(true);
    connect(lit_action_, &QAction::toggled, this, [this](bool on) { view().set_lighting(on); });
    QAction* follow = view_menu->addAction(QStringLiteral("Sun follows the camera"));
    follow->setCheckable(true);
    connect(follow, &QAction::toggled, this,
            [this](bool on) { view().set_sun_follows_camera(on); });
    QAction* shadows = view_menu->addAction(QStringLiteral("Shadows"));
    shadows->setCheckable(true);
    shadows->setChecked(true);
    connect(shadows, &QAction::toggled, this, [this](bool on) { view().set_shadows(on); });
    QAction* keep_north = view_menu->addAction(QStringLiteral("Keep north up while panning"));
    keep_north->setCheckable(true);
    connect(keep_north, &QAction::toggled, this, [this](bool on) { view().set_keep_north(on); });
    coastlines_action_ = view_menu->addAction(QStringLiteral("Coastlines"));
    coastlines_action_->setCheckable(true);
    connect(coastlines_action_, &QAction::toggled, this,
            [this](bool on) { view().set_coastlines(on); });
    coastlines_action_->setChecked(true);
    sky_action_ = view_menu->addAction(QStringLiteral("Sky"));
    sky_action_->setCheckable(true);
    sky_action_->setChecked(true);
    connect(sky_action_, &QAction::toggled, this, [this](bool on) { view().set_sky(on); });
    QAction* stars = view_menu->addAction(QStringLiteral("Stars"));
    stars->setCheckable(true);
    connect(stars, &QAction::toggled, this, [this](bool on) { view().set_stars(on); });
    stars->setChecked(true); // off in the library by default; the demo shows them
    // The ground's heights (off by default): heights.json's sources, downloaded
    terrain_action_ = view_menu->addAction(QStringLiteral("Terrain"));
    terrain_action_->setCheckable(true);
    connect(terrain_action_, &QAction::toggled, this, [this](bool on) { view().set_terrain(on); });
    QMenu* exaggeration = view_menu->addMenu(QStringLiteral("Vertical exaggeration"));
    auto* factors = new QActionGroup(this);
    for (double factor : {1.0, 1.5, 2.0, 3.0, 5.0}) {
        QAction* action = exaggeration->addAction(QStringLiteral("x%1%2").arg(factor).arg(
            factor == 1.0 ? QStringLiteral(" (natural)") : QString()));
        action->setCheckable(true);
        action->setChecked(factor == 1.0);
        factors->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, factor]() { view().set_vertical_exaggeration(factor); });
    }
    // The camera's angle from the top of the view to its bottom: an application's
    // setting, here in a menu to try it
    QMenu* field_of_view = view_menu->addMenu(QStringLiteral("Field of view"));
    auto* angles = new QActionGroup(this);
    for (int degrees : {10, 20, 30, 40, 60, 90}) {
        QAction* action = field_of_view->addAction(QStringLiteral("%1°%2").arg(degrees).arg(
            degrees == 40 ? QStringLiteral(" (default)") : QString()));
        action->setCheckable(true);
        action->setChecked(degrees == 40);
        angles->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, degrees]() { view().set_field_of_view(degrees); });
    }
    QMenu* sky_height = view_menu->addMenu(QStringLiteral("Sky height"));
    auto* heights = new QActionGroup(this);
    for (int scale : {1, 2, 4, 8}) {
        QAction* action = sky_height->addAction(QStringLiteral("%1 x%2").arg(scale).arg(
            scale == 1 ? QStringLiteral(" (natural)") : QString()));
        action->setCheckable(true);
        action->setChecked(scale == 1);
        heights->addAction(action);
        connect(action, &QAction::triggered, this, [this, scale]() {
            view().set_sky(sky_action_->isChecked(), std::nullopt, std::nullopt,
                           static_cast<double>(scale));
        });
    }
    QAction* graticule = view_menu->addAction(QStringLiteral("Graticule"));
    graticule->setCheckable(true);
    connect(graticule, &QAction::toggled, this, [this](bool on) { view().set_graticule(on); });
    graticule->setChecked(true);
    QAction* edges = view_menu->addAction(QStringLiteral("Tile edges (T)"));
    connect(edges, &QAction::triggered, this, [this]() { view().key("T", 0); });
    QAction* north = view_menu->addAction(QStringLiteral("North up (N)"));
    connect(north, &QAction::triggered, this, [this]() { view().key("N", 0); });
    QAction* down = view_menu->addAction(QStringLiteral("Look straight down (U)"));
    connect(down, &QAction::triggered, this, [this]() { view().key("U", 0); });

    QMenu* layers_menu = menuBar()->addMenu(QStringLiteral("&Layers"));
    const std::vector<std::string> shown = view().layer_names();
    for (const std::string& name : view().available_tile_sets()) {
        QAction* action =
            layers_menu->addAction(QString::fromStdString(view().tile_set_title(name)));
        action->setCheckable(true);
        action->setChecked(std::find(shown.begin(), shown.end(), name) != shown.end());
        action->setData(QString::fromStdString(name));
        connect(action, &QAction::toggled, this, [this]() { layers_changed(); });
        layer_actions_.push_back(action);
    }
    layers_menu->addSeparator();
    QAction* fade = layers_menu->addAction(
        QStringLiteral("Fade Web Mercator out towards 85° (else a hard edge)"));
    fade->setCheckable(true);
    fade->setChecked(true);
    connect(fade, &QAction::toggled, this,
            [this](bool on) { view().set_pole_feather(on ? 1.5 : 0.0); });
    layers_menu->addSeparator();
    QAction* stores = layers_menu->addAction(QStringLiteral("Tile stores..."));
    connect(stores, &QAction::triggered, this,
            [this]() { show_message(QStringLiteral("Tile stores"), stores_text()); });

    QMenu* go_menu = menuBar()->addMenu(QStringLiteral("&Go to"));
    for (const Place& place : PLACES) {
        QAction* action = go_menu->addAction(QString::fromUtf8(place.name));
        connect(action, &QAction::triggered, this,
                [this, place]() { go_to_place(QString::fromUtf8(place.name)); });
    }

    QMenu* tests_menu = menuBar()->addMenu(QStringLiteral("&Tests"));
    for (int k = 0; k < static_cast<int>(std::size(TESTS)); ++k) {
        QAction* action = tests_menu->addAction(QString::fromUtf8(TESTS[k].name));
        connect(action, &QAction::triggered, this, [this, k]() { go_to_test(k); });
    }
    QAction* objects = tests_menu->addAction(QStringLiteral(
        "Objects: lines, walls, fills, a prism, a mesh, symbols and labels (hover, click)"));
    connect(objects, &QAction::triggered, this, [this]() { add_test_objects(); });
    QAction* shapes = tests_menu->addAction(
        QStringLiteral("Shapes: corridors, outlines, volumes, images and grids"));
    connect(shapes, &QAction::triggered, this, [this]() { add_test_shapes(); });
    QAction* models = tests_menu->addAction(QStringLiteral(
        "Models: glTF copies with moving parts, a minimum size, seen through, in the air"));
    connect(models, &QAction::triggered, this, [this]() { add_test_models(); });
    QAction* grids3d = tests_menu->addAction(QStringLiteral(
        "3D grids: a radar's volume scan and an ash cloud (hover: the cell's index)"));
    connect(grids3d, &QAction::triggered, this, [this]() { add_test_volumes(); });
    QMenu* volumes = tests_menu->addMenu(QStringLiteral("Volume trial: a made-up storm over "
                                                        "Lofoten (a 3D grid)"));
    const std::pair<const char*, const char*> frames[] = {
        {"lonlat", "In a lon/lat frame (4.8 million cells)"},
        {"local", "In a local frame, turned 30 degrees (3 million cells)"},
        {"polar", "As a radar sees it: a polar frame of 11 sweeps (1.6 million cells)"}};
    for (const auto& [frame, text] : frames) {
        const std::string name = frame;
        connect(volumes->addAction(QString::fromUtf8(text)), &QAction::triggered, this,
                [this, name]() { add_test_volume(name); });
    }
    QAction* moving = tests_menu->addAction(QStringLiteral(
        "Moving: aircraft on loops with trails, sensors and labels (play; follow one)"));
    connect(moving, &QAction::triggered, this, [this]() { add_test_moving(); });
    QAction* sensor = tests_menu->addAction(QStringLiteral(
        "Sensor: a satellite's camera swung from side to side, its view drawn off the screen "
        "(play)"));
    connect(sensor, &QAction::triggered, this, [this]() { add_test_sensor(); });
    QAction* points =
        tests_menu->addAction(QStringLiteral("Points: 100 000 random points on the ground"));
    connect(points, &QAction::triggered, this, [this]() { add_test_points(); });
    QAction* remove =
        tests_menu->addAction(QStringLiteral("Remove the test lines, points and objects"));
    connect(remove, &QAction::triggered, this, [this]() { remove_test_objects(); });
    tests_menu->addSeparator();
    QAction* measure = tests_menu->addAction(
        QStringLiteral("Measure the frame rate (flies for %1 s)").arg(MEASURE_SECONDS));
    connect(measure, &QAction::triggered, this, [this]() { measure_frame_rate(); });
    QAction* measure_here = tests_menu->addAction(
        QStringLiteral("Measure the frame rate here (swings to the sides for %1 s)")
            .arg(MEASURE_SECONDS));
    connect(measure_here, &QAction::triggered, this, [this]() { measure_frame_rate_here(); });

    QMenu* help_menu = menuBar()->addMenu(QStringLiteral("&Help"));
    QAction* controls = help_menu->addAction(QStringLiteral("Controls"));
    controls->setShortcut(QKeySequence::HelpContents);
    connect(controls, &QAction::triggered, this, [this]() { show_controls(); });
    QAction* graphics = help_menu->addAction(QStringLiteral("Graphics"));
    connect(graphics, &QAction::triggered, this,
            [this]() { show_message(QStringLiteral("Graphics"), graphics_text()); });
}

void DemoWindow::layers_changed() {
    std::vector<std::string> names;
    for (QAction* action : layer_actions_) {
        if (action->isChecked()) {
            names.push_back(action->data().toString().toStdString());
        }
    }
    view().set_layers(names);
    if (camera_) {
        camera_->view().set_layers(names);
    }
}

void DemoWindow::sync_actions() {
    attribution_label_->setText(QString::fromStdString(view().attribution()));
    sync_follow();
    if (lit_action_->isChecked() != view().lighting()) {
        const QSignalBlocker blocker(lit_action_);
        lit_action_->setChecked(view().lighting());
    }
}

void DemoWindow::go_to_test(int index) {
    const TestView& test = TESTS[index];
    if (test.line) {
        const double lons[] = {15.0, 16.5};
        const double lats[] = {68.5, 69.3};
        view().add_lines("test flight path", lons, lats, {}, "#ffff3030", 3.0, 0.0, 0.0, 2990.0,
                         0.01);
    }
    coastlines_action_->setChecked(true);
    view().apply_view_state(view_of(test.lon, test.lat, test.height, test.heading, test.tilt));
}

void DemoWindow::add_test_objects() {
    add_tests(demo_objects());
    view().set_overlay("legend", legend_image(), "top-right");
    coastlines_action_->setChecked(true);
    view().apply_view_state(view_of(OBJECTS_VIEW[0], OBJECTS_VIEW[1], OBJECTS_VIEW[2],
                                    OBJECTS_VIEW[3], OBJECTS_VIEW[4]));
}

void DemoWindow::add_test_shapes() {
    std::vector<std::pair<std::string, globe_objects::Item>> objects = shape_objects();
    for (auto& image : image_objects(demo_picture_file())) {
        objects.push_back(std::move(image));
    }
    for (auto& grid : grid_objects()) {
        objects.push_back(std::move(grid));
    }
    add_tests(objects);
    view().apply_view_state(
        view_of(SHAPES_VIEW[0], SHAPES_VIEW[1], SHAPES_VIEW[2], SHAPES_VIEW[3], SHAPES_VIEW[4]));
}

void DemoWindow::add_test_models() {
    add_tests(model_objects(demo_model_file()));
    view().apply_view_state(
        view_of(MODELS_VIEW[0], MODELS_VIEW[1], MODELS_VIEW[2], MODELS_VIEW[3], MODELS_VIEW[4]));
}

void DemoWindow::add_test_volumes() {
    add_tests(volume_objects());
    coastlines_action_->setChecked(true);
    view().apply_view_state(view_of(VOLUMES_VIEW[0], VOLUMES_VIEW[1], VOLUMES_VIEW[2],
                                    VOLUMES_VIEW[3], VOLUMES_VIEW[4]));
}

void DemoWindow::add_test_volume(const std::string& frame) {
    add_tests({{"volume trial", trial_volume(frame)}});
    view().apply_view_state(
        view_of(VOLUME_VIEW[0], VOLUME_VIEW[1], VOLUME_VIEW[2], VOLUME_VIEW[3], VOLUME_VIEW[4]));
}

void DemoWindow::add_test_moving() {
    add_tests(moving_objects(demo_aircraft_file(), play_time_));
    moving_on_ = true;
    view().apply_view_state(
        view_of(MOVING_VIEW[0], MOVING_VIEW[1], MOVING_VIEW[2], MOVING_VIEW[3], MOVING_VIEW[4]));
    playback_->show();
    set_play_time(play_time_);
    set_playing(true);
}

void DemoWindow::add_test_sensor() {
    static_assert(PASS_SECONDS == PLAY_SECONDS, "the pass is played on the same bar");
    add_tests(sensor_objects(demo_satellite_file(), play_time_));
    sensor_on_ = true;
    if (!camera_) {
        // Its frame in the window's device pixels, at the window's ratio
        const double ratio = devicePixelRatioF();
        camera_ = std::make_unique<qt::OffscreenGlobe>(
            static_cast<int>(std::lround(CAMERA_WIDTH * ratio)),
            static_cast<int>(std::lround(CAMERA_HEIGHT * ratio)), ratio, tiles_dir_);
        if (!camera_->is_valid()) {
            show_message(QStringLiteral("Sensor"),
                         QStringLiteral("The camera's view cannot be drawn off the screen: %1")
                             .arg(QString::fromStdString(camera_->error())));
        }
        camera_->view().set_field_of_view(CAMERA_FIELD);
    }
    camera_->view().set_layers(view().layer_names());
    camera_->view().set_terrain(view().terrain());
    view().apply_view_state(
        view_of(SENSOR_VIEW[0], SENSOR_VIEW[1], SENSOR_VIEW[2], SENSOR_VIEW[3], SENSOR_VIEW[4]));
    playback_->show();
    set_play_time(play_time_);
    set_playing(true);
}

void DemoWindow::show_camera_view(Vec3 eye, Vec3 forward, Vec3 up, double look) {
    if (!camera_ || !camera_->is_valid()) {
        return;
    }
    camera_->view().set_camera_pose(eye, forward, up);
    const QImage image =
        camera_overlay(camera_->render(false).image(), look, camera_->pixel_ratio());
    if (!image.isNull()) {
        view().set_overlay("camera", image, "top-left");
    }
}

void DemoWindow::build_playback() {
    playback_ = new QToolBar(QStringLiteral("Playback"), this);
    playback_->setMovable(false);
    addToolBar(Qt::BottomToolBarArea, playback_);
    play_action_ = playback_->addAction(QStringLiteral("Play"));
    connect(play_action_, &QAction::triggered, this,
            [this]() { set_playing(!play_timer_->isActive()); });
    time_slider_ = new QSlider(Qt::Horizontal, playback_);
    time_slider_->setRange(0, static_cast<int>(PLAY_SECONDS * 10.0));
    connect(time_slider_, &QSlider::valueChanged, this,
            [this](int tenths) { set_play_time(tenths / 10.0); });
    playback_->addWidget(time_slider_);
    time_label_ = new QLabel(playback_);
    time_label_->setMinimumWidth(
        time_label_->fontMetrics().horizontalAdvance(QStringLiteral(" 10:00 / 10:00 ")));
    time_label_->setAlignment(Qt::AlignCenter);
    playback_->addWidget(time_label_);
    speed_box_ = new QComboBox(playback_);
    for (const int factor : {1, 2, 5, 10, 30}) {
        speed_box_->addItem(QStringLiteral("%1x").arg(factor), factor);
    }
    speed_box_->setCurrentIndex(2);
    playback_->addWidget(speed_box_);
    follow_box_ = new QCheckBox(QStringLiteral("Follow"), playback_);
    follow_box_->setToolTip(QStringLiteral("The camera follows the aircraft last clicked (or the "
                                           "first, or the satellite) from behind"));
    connect(follow_box_, &QCheckBox::toggled, this, [this](bool on) {
        if (!on) {
            view().stop_following();
            return;
        }
        const std::string chosen = moving_aircraft(highlighted_.toStdString());
        if (!chosen.empty() || (moving_on_ && !sensor_on_)) {
            follow_aircraft(chosen.empty() ? std::string(LOOPS[0].name) : chosen, true);
        } else if (sensor_on_) {
            view().follow_object("satellite", 30000.0, 30.0, 70.0, true);
            sync_follow();
        }
    });
    playback_->addWidget(follow_box_);
    playback_->hide();
    play_timer_ = new QTimer(this);
    play_timer_->setInterval(16);
    connect(play_timer_, &QTimer::timeout, this, [this]() { play_tick(); });
}

void DemoWindow::set_playing(bool on) {
    if (on) {
        play_clock_.start();
        play_timer_->start();
    } else {
        play_timer_->stop();
    }
    play_action_->setText(on ? QStringLiteral("Pause") : QStringLiteral("Play"));
}

void DemoWindow::play_tick() {
    const double elapsed = static_cast<double>(play_clock_.restart()) / 1000.0;
    double t = play_time_ + elapsed * speed_box_->currentData().toDouble();
    if (t >= PLAY_SECONDS) {
        t = std::fmod(t, PLAY_SECONDS); // round again, the trails from the start
    }
    set_play_time(t);
}

void DemoWindow::set_play_time(double seconds) {
    play_time_ = seconds;
    if (moving_on_) {
        const MovingState state = moving_state(seconds);
        try {
            view().set_object_poses(state.ids, state.poses);
            view().set_object_ranges(state.trails, state.froms, state.tos);
        } catch (const std::invalid_argument&) {
            moving_on_ = false; // the aircraft were removed
        }
    }
    if (sensor_on_) {
        const SensorState state = sensor_state(seconds);
        try {
            view().set_object_poses(state.ids, state.poses);
            view().set_grid_values("seen", state.seen);
            show_camera_view(state.eye, state.forward, state.up, state.look);
        } catch (const std::invalid_argument&) {
            sensor_on_ = false; // the satellite was removed
            view().remove_overlay("camera");
        }
    }
    if (!moving_on_ && !sensor_on_) {
        set_playing(false);
    }
    const QSignalBlocker blocker(time_slider_);
    time_slider_->setValue(static_cast<int>(std::lround(seconds * 10.0)));
    time_label_->setText(
        QStringLiteral("%1 / %2").arg(QString::fromStdString(play_clock(seconds)),
                                      QString::fromStdString(play_clock(PLAY_SECONDS))));
}

void DemoWindow::follow_aircraft(const std::string& name, bool from_behind) {
    if (from_behind) {
        view().follow_object(name, FOLLOW_RANGE, FOLLOW_HEADING, FOLLOW_TILT, true);
    } else {
        view().follow_object(name, 6000.0, 0.0, 55.0, false);
    }
    sync_follow();
}

void DemoWindow::sync_follow() {
    if (follow_box_ != nullptr) {
        const QSignalBlocker blocker(follow_box_);
        follow_box_->setChecked(!view().followed_object().empty());
    }
}

void DemoWindow::add_tests(
    const std::vector<std::pair<std::string, globe_objects::Item>>& objects) {
    for (const auto& [object_id, item] : objects) {
        view().add_object(item, object_id);
        if (std::find(test_object_ids_.begin(), test_object_ids_.end(), object_id) ==
            test_object_ids_.end()) {
            test_object_ids_.push_back(object_id);
        }
    }
}

QImage DemoWindow::legend_image() const {
    const double ratio = devicePixelRatioF();
    QImage image(static_cast<int>(170 * ratio), static_cast<int>(84 * ratio),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(255, 255, 255, 220));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(ratio, ratio);
    painter.setFont(QFont(font().family(), 9));
    const std::pair<const char*, const char*> entries[] = {
        {"#ff4020", "Route"}, {"#20c0ff", "Line of sight"}, {"#ffee00", "Aircraft"}};
    for (int k = 0; k < 3; ++k) {
        painter.fillRect(10, 12 + 24 * k, 24, 12, QColor(QString::fromLatin1(entries[k].first)));
        painter.setPen(QColor(0, 0, 0));
        painter.drawText(44, 23 + 24 * k, QString::fromLatin1(entries[k].second));
    }
    painter.end();
    return image;
}

void DemoWindow::object_clicked(const QString& object_id) {
    if (!highlighted_.isEmpty()) {
        view().set_object_highlighted(highlighted_.toStdString(), false);
    }
    highlighted_ = highlighted_ == object_id ? QString() : object_id;
    if (!highlighted_.isEmpty()) {
        view().set_object_highlighted(highlighted_.toStdString(), true);
    }
}

void DemoWindow::add_test_points() {
    // Evenly over the globe (not the same points as the Python demo's).
    std::mt19937_64 random(1);
    std::uniform_real_distribution<double> unit(-1.0, 1.0);
    std::vector<double> lons(TEST_POINTS);
    std::vector<double> lats(TEST_POINTS);
    for (int i = 0; i < TEST_POINTS; ++i) {
        lons[static_cast<std::size_t>(i)] = 180.0 * unit(random);
        lats[static_cast<std::size_t>(i)] = std::asin(unit(random)) * 180.0 / std::numbers::pi;
    }
    const double heights[1] = {0.0};
    view().add_points("test points", lons, lats, heights, "#ffffcc00", 6.0, "#ff202020", 1.0);
}

void DemoWindow::remove_test_objects() {
    set_playing(false);
    playback_->hide();
    moving_on_ = false;
    sensor_on_ = false;
    view().remove_overlay("camera");
    camera_.reset();
    view().remove_lines("test flight path");
    view().remove_points("test points");
    for (const std::string& object_id : test_object_ids_) {
        view().remove_object_id(object_id);
    }
    test_object_ids_.clear();
    highlighted_.clear();
    view().remove_overlay("legend");
    sync_follow();
}

QString DemoWindow::stores_text() {
    // The shown layers' store files (docs/tile-store.md), top layer first.
    const auto megabytes = [](std::int64_t bytes) {
        return QString::number(static_cast<double>(bytes) / 1048576.0, 'f', 1);
    };
    QStringList lines;
    std::vector<std::string> names = view().layer_names();
    std::reverse(names.begin(), names.end());
    for (const std::string& name : names) {
        lines << QStringLiteral("<b>%1</b>").arg(
                     QString::fromStdString(view().tile_set_title(name)).toHtmlEscaped());
        const std::vector<qt::StoreFileInfo> stores = view().layer_stores(name);
        if (stores.empty()) {
            lines << QStringLiteral("No store: its tiles are bundled, or in a folder.");
        }
        for (const qt::StoreFileInfo& info : stores) {
            const QString path = QString::fromStdString(info.path).toHtmlEscaped();
            if (!info.exists) {
                lines << QStringLiteral("Cache %1: not made yet (made by the first download)")
                             .arg(path);
            } else {
                lines << QStringLiteral("%1 %2: %3 tiles, %4 MB of tiles, %5 MB on disk, %6 "
                                        "recorded missing")
                             .arg(info.kind == "cache"     ? QStringLiteral("Cache")
                                  : info.kind == "package" ? QStringLiteral("Package")
                                                           : QStringLiteral("File"),
                                  path)
                             .arg(info.tiles)
                             .arg(megabytes(info.tile_bytes), megabytes(info.file_bytes))
                             .arg(info.missing);
            }
            if (!info.note.empty()) {
                lines << QStringLiteral("<i>%1</i>").arg(
                    QString::fromStdString(info.note).toHtmlEscaped());
            }
        }
        lines << QString();
    }
    return lines.join(QStringLiteral("<br>"));
}

QString DemoWindow::graphics_text() {
    const qt::GraphicsInfo info = view().graphics_info();
    return QStringLiteral("Backend: %1\nDevice: %2 (%3)\nLargest texture: %4 px\n"
                          "CPU time of the last frame: %5 ms (core and submission)")
        .arg(QString::fromStdString(info.backend),
             info.device.empty() ? QStringLiteral("unknown") : QString::fromStdString(info.device),
             info.device_type.empty() ? QStringLiteral("unknown")
                                      : QString::fromStdString(info.device_type))
        .arg(info.max_texture_size)
        .arg(info.frame_ms, 0, 'f', 1);
}

void DemoWindow::measure_frame_rate() {
    // Fly for a while and count the frames actually drawn: the frame rate with the GPU
    // and the way to the screen included.
    const globe_scene::SavedView state = view().view_state();
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    const long long first_frame = view().graphics_info().frames;
    auto cpu = std::make_shared<std::vector<double>>();
    const QMetaObject::Connection sampling =
        connect(globe_, &qt::GlobeWidget::statusChanged, this,
                [this, cpu]() { cpu->push_back(view().graphics_info().frame_ms); });
    view().fly_to(state.camera.lon + 40.0, std::max(-60.0, std::min(60.0, state.camera.lat)),
                  4000000.0, 0.0, 30.0, MEASURE_SECONDS);
    QTimer::singleShot(static_cast<int>(MEASURE_SECONDS * 1000.0), this,
                       [this, clock, first_frame, cpu, sampling]() {
                           disconnect(sampling);
                           const double seconds = static_cast<double>(clock->elapsed()) / 1000.0;
                           const long long drawn = view().graphics_info().frames - first_frame;
                           std::vector<double> times = *cpu;
                           if (times.empty()) {
                               times.push_back(0.0);
                           }
                           std::sort(times.begin(), times.end());
                           const QString text =
                               QStringLiteral("%1 frames in %2 s: %3 frames per second\n"
                                              "CPU per frame: median %4 ms, slowest %5 ms\n\n%6")
                                   .arg(drawn)
                                   .arg(seconds, 0, 'f', 1)
                                   .arg(static_cast<double>(drawn) / std::max(seconds, 1e-6), 0,
                                        'f', 1)
                                   .arg(times[times.size() / 2], 0, 'f', 1)
                                   .arg(times.back(), 0, 'f', 1)
                                   .arg(graphics_text());
                           show_message(QStringLiteral("Frame rate"), text);
                       });
}

void DemoWindow::measure_frame_rate_here() {
    // Swing the view 15 degrees to each side and back, twice, from where it is: every frame
    // is drawn anew, of what is in view now.
    const globe_scene::SavedView state = view().view_state();
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    const long long first_frame = view().graphics_info().frames;
    auto* timer = new QTimer(this);
    timer->setInterval(0);
    connect(timer, &QTimer::timeout, this, [this, clock, state, timer, first_frame]() {
        const double seconds = static_cast<double>(clock->elapsed()) / 1000.0;
        if (seconds < MEASURE_SECONDS) {
            globe_scene::ViewState swing;
            swing.heading = state.camera.heading +
                            15.0 * std::sin(4.0 * std::numbers::pi * seconds / MEASURE_SECONDS);
            view().apply_view_state(swing);
            return;
        }
        timer->stop();
        timer->deleteLater();
        globe_scene::ViewState back;
        back.heading = state.camera.heading;
        view().apply_view_state(back);
        const long long drawn = view().graphics_info().frames - first_frame;
        const QString text =
            QStringLiteral("%1 frames in %2 s: %3 frames per second at %4 x %5 device pixels\n\n%6")
                .arg(drawn)
                .arg(seconds, 0, 'f', 1)
                .arg(static_cast<double>(drawn) / seconds, 0, 'f', 1)
                .arg(static_cast<int>(std::lround(globe_->width() * devicePixelRatioF())))
                .arg(static_cast<int>(std::lround(globe_->height() * devicePixelRatioF())))
                .arg(graphics_text());
        qInfo("%s", qPrintable(text));
        show_message(QStringLiteral("Frame rate here"), text);
    });
    timer->start();
}

void DemoWindow::set_terrain(bool on) {
    terrain_action_->setChecked(on); // the action turns it
}

void DemoWindow::set_lighting(bool on) {
    lit_action_->setChecked(on); // the action turns it
}

bool DemoWindow::go_to_place(const QString& name) {
    for (const Place& place : PLACES) {
        if (QString::fromUtf8(place.name) == name) {
            view().fly_to(place.lon, place.lat, place.range_m, 0.0, place.tilt);
            return true;
        }
    }
    return false;
}

bool DemoWindow::check(const QString& path) {
    add_test_objects();
    add_test_points();
    QImage image = globe_->render_image();
    for (int rounds = 0; view().is_loading() && rounds < 100; ++rounds) {
        QElapsedTimer waited;
        waited.start();
        while (view().is_loading() && waited.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        image = globe_->render_image();
    }
    image = globe_->render_image();
    std::printf("%s\n%s\n", view().status_text().c_str(), qPrintable(graphics_text()));
    return image.save(path);
}

void DemoWindow::save_image() {
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Save image"),
                                                      QStringLiteral("globe.png"),
                                                      QStringLiteral("PNG images (*.png)"));
    if (!path.isEmpty()) {
        globe_->save_image(path);
    }
}

void DemoWindow::show_message(const QString& title, const QString& text) {
    auto* box = new QMessageBox(QMessageBox::Information, title, text, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

void DemoWindow::show_controls() {
    if (!help_box_) {
        help_box_ = new QMessageBox(QMessageBox::Information, QStringLiteral("Controls"),
                                    QString::fromUtf8(CONTROLS_HELP), QMessageBox::Close, this);
        help_box_->setModal(false);
    }
    help_box_->show();
}

void DemoWindow::show_context_menu(const QString& object_id, double lon, double lat,
                                   QPoint position) {
    if (std::isnan(lon) && object_id.isEmpty()) { // the sky, and nothing there
        return;
    }
    menu_lon_ = lon;
    menu_lat_ = lat;
    delete context_menu_;
    context_menu_ = new QMenu(this);
    if (!object_id.isEmpty()) {
        context_menu_->addAction(object_id)->setEnabled(false);
    }
    const std::string aircraft = moving_aircraft(object_id.toStdString());
    if (!aircraft.empty()) {
        const QString name = QString::fromStdString(aircraft);
        connect(context_menu_->addAction(QStringLiteral("Follow %1 from behind").arg(name)),
                &QAction::triggered, this, [this, aircraft]() { follow_aircraft(aircraft, true); });
        connect(context_menu_->addAction(QStringLiteral("Follow %1, north up").arg(name)),
                &QAction::triggered, this,
                [this, aircraft]() { follow_aircraft(aircraft, false); });
    }
    context_menu_->addAction(QString::fromStdString(qt::format_lon_lat(lon, lat)))
        ->setEnabled(false);
    context_menu_->addSeparator();
    connect(context_menu_->addAction(QStringLiteral("Centre here")), &QAction::triggered, this,
            [this]() { view().center_on(menu_lon_, menu_lat_); });
    connect(context_menu_->addAction(QStringLiteral("Copy position")), &QAction::triggered, this,
            [this]() {
                QGuiApplication::clipboard()->setText(
                    QStringLiteral("%1, %2").arg(menu_lat_, 0, 'f', 6).arg(menu_lon_, 0, 'f', 6));
            });
    context_menu_->popup(position);
}

} // namespace mapglobe::demo
