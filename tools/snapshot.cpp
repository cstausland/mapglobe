// mapglobe_snapshot: render the globe offscreen to a PNG without showing a window (with
// the arguments of the first version's snapshot tool; tools/check_flat_look.py compares
// its images with the ones that tool drew).
//
//   mapglobe_snapshot out.png --lon 16 --lat 69.3 --height 400000 [--heading 0] [--tilt 0]
//       [--roll 0] [--size 1200x800] [--lit] [--edges]
//       [--api OpenGL|Direct3D11|Direct3D12|Vulkan]
//       [--tiles folder] [--layers natural_earth,osm] [--feather 1.5] [--coastlines]
//       [--graticule] [--sky-height 3] [--line 16,69,16.5,69.2@2990] [--line-colour #ff..]
//       [--line-width 3] [--depth-mode range|clear] [--depth-ratio 10000]
//       [--points 100000 --points-height 0] [--objects] [--shapes]
//       [--stars] [--star-brightness 1] [--time 2026-12-09T23:36:00Z|unix seconds] [--no-sky]
//       [--terrain] [--heights folder] [--sun-follows-camera] [--night 0.35] [--shading 1]
//       [--no-shadows] [--shadow-distance 0] [--exaggeration 1] [--volumes] [--volume-trial]
//       [--volume-frame lonlat|local|polar] [--moving 120] [--follow] [--time-frames 0]
//       [--field-of-view 40] [--sensor 300]
//
// Waits until every tile the view asks for is loaded, then saves the frame. With
// QSG_RHI_PREFER_SOFTWARE_RENDERER=1 it draws on WARP (Direct3D 11 in software).
// --points draws pseudo-random points that differ from the first version's. --stars,
// --time, --no-sky, --terrain, --heights, --sun-follows-camera, --night, --shading,
// --no-shadows, --shadow-distance, --exaggeration and --shapes are new. --shapes adds the
// shapes, images, grids and models
// (demo_objects.hpp, SHAPES_VIEW; the images show a picture, and the models a model, written
// into the temporary folder). --night and
// --shading are the lit look's night brightness and every shown layer's shading (0 to 1);
// --exaggeration the vertical exaggeration (1: natural heights).
// --volumes adds the radar volume and the ash cloud (demo_volume.hpp, VOLUMES_VIEW).
// --volume-trial adds the made-up 3D grid (demo_volume.hpp) in the frame --volume-frame
// says (lonlat, local, or polar: as a radar sees it). --moving S adds the moving aircraft
// with their trails, sensors and labels as they are S seconds into the play
// (demo_moving.hpp, MOVING_VIEW), and --follow has the camera follow the first from behind.
// --sensor S adds the satellite with its camera's cone, its orbit and the ground its camera
// has seen, as they are S seconds into the pass (demo_sensor.hpp, SENSOR_VIEW), and the
// camera's view, drawn off the screen, in the top left corner.
// --field-of-view the camera's angle from the top of the view to its bottom, in degrees.
// --roll turns the picture about the line of sight (degrees, the right side lowered); a
// height beyond 8 Earth radii is kept as given.
// --time-frames N draws N more
// frames once everything is loaded and prints the mean time of one, read back (so the GPU's
// time is in it).
// --terrain: on the ground of the height sources, those of --heights'
// heights.json with their store files in its heights/ (else the tiles folder's, or the
// bundled ones, downloaded).

#include "demo_camera_view.hpp"
#include "demo_model.hpp"
#include "demo_moving.hpp"
#include "demo_objects.hpp"
#include "demo_picture.hpp"
#include "demo_sensor.hpp"
#include "demo_volume.hpp"

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/qt/globe_widget.hpp>
#include <mapglobe/qt/offscreen_globe.hpp>

#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QElapsedTimer>
#include <QThread>
#include <QTimeZone>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>
#include <vector>

using mapglobe::qt::GlobeWidget;

namespace {

void wait_until_idle(QApplication& app, GlobeWidget& globe, int limit_ms) {
    int waited = 0;
    while (globe.view().is_busy() && waited < limit_ms) {
        app.processEvents();
        QThread::msleep(5);
        waited += 5;
    }
}

QRhiWidget::Api api_of(const QString& name) {
    if (name == QLatin1String("OpenGL")) {
        return QRhiWidget::Api::OpenGL;
    }
    if (name == QLatin1String("Direct3D11")) {
        return QRhiWidget::Api::Direct3D11;
    }
    if (name == QLatin1String("Direct3D12")) {
        return QRhiWidget::Api::Direct3D12;
    }
    if (name == QLatin1String("Vulkan")) {
        return QRhiWidget::Api::Vulkan;
    }
    if (name == QLatin1String("Metal")) {
        return QRhiWidget::Api::Metal;
    }
    return QRhiWidget::Api::Null;
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Render the globe offscreen to a PNG.");
    parser.addHelpOption();
    parser.addPositionalArgument("output", "the PNG to write");
    auto value = [&](const char* name, const char* fallback) {
        QCommandLineOption option(QString::fromLatin1(name), QString(), QStringLiteral("value"),
                                  QString::fromLatin1(fallback));
        parser.addOption(option);
        return option;
    };
    auto flag = [&](const char* name) {
        QCommandLineOption option(QString::fromLatin1(name));
        parser.addOption(option);
        return option;
    };
    const auto lon = value("lon", "15");
    const auto lat = value("lat", "60");
    const auto height = value("height", "16000000");
    const auto heading = value("heading", "0");
    const auto tilt = value("tilt", "0");
    const auto roll = value("roll", "0");
    const auto size = value("size", "1200x800");
    const auto lit = flag("lit");
    const auto edges = flag("edges");
    const auto api = value("api", "");
    const auto layers = value("layers", "");
    const auto coastlines = flag("coastlines");
    const auto graticule = flag("graticule");
    const auto sky_height = value("sky-height", "1");
    const auto line = value("line", "");
    const auto line_colour = value("line-colour", "#ffff3030");
    const auto line_width = value("line-width", "3");
    const auto points = value("points", "0");
    const auto points_height = value("points-height", "0");
    const auto depth_mode = value("depth-mode", "range");
    const auto depth_ratio = value("depth-ratio", "5000");
    const auto feather = value("feather", "-1");
    const auto tiles = value("tiles", "");
    const auto objects = flag("objects");
    const auto shapes = flag("shapes");
    const auto stars = flag("stars");
    const auto star_brightness = value("star-brightness", "1");
    const auto when = value("time", "");
    const auto no_sky = flag("no-sky");
    const auto terrain = flag("terrain");
    const auto heights_dir = value("heights", "");
    const auto follow = flag("sun-follows-camera");
    const auto no_shadows = flag("no-shadows");
    const auto shadow_distance = value("shadow-distance", "0");
    const auto exaggeration = value("exaggeration", "1");
    const auto field_of_view = value("field-of-view", "40");
    const auto night = value("night", "");
    const auto shading = value("shading", "");
    const auto volumes = flag("volumes");
    const auto volume_trial = flag("volume-trial");
    const auto volume_frame = value("volume-frame", "lonlat");
    const auto moving = value("moving", "");
    const auto follow_first = flag("follow");
    const auto time_frames = value("time-frames", "0");
    const auto sensor = value("sensor", "");
    parser.process(app);
    if (parser.positionalArguments().size() != 1) {
        parser.showHelp(1);
    }
    const QString output = parser.positionalArguments().first();
    const QStringList dims = parser.value(size).toLower().split(QLatin1Char('x'));
    const int width = dims.value(0).toInt();
    const int view_height = dims.value(1).toInt();

    GlobeWidget globe(parser.value(tiles), {}, nullptr, api_of(parser.value(api)));
    mapglobe::qt::GlobeView& view = globe.view();
    if (!parser.value(heights_dir).isEmpty()) {
        view.load_heights(parser.value(heights_dir));
    }
    view.set_terrain(parser.isSet(terrain));
    if (!parser.value(layers).isEmpty()) {
        std::vector<std::string> names;
        for (const QString& name : parser.value(layers).split(QLatin1Char(','))) {
            names.push_back(name.toStdString());
        }
        view.set_layers(names);
    }
    if (!parser.value(shading).isEmpty()) {
        for (const std::string& name : view.layer_names()) {
            view.set_layer_shading(name, parser.value(shading).toDouble());
        }
    }
    if (!parser.value(night).isEmpty()) {
        view.set_night_brightness(parser.value(night).toDouble());
    }
    view.set_sun_follows_camera(parser.isSet(follow));
    view.set_shadows(!parser.isSet(no_shadows));
    view.set_shadow_distance(parser.value(shadow_distance).toDouble());
    view.set_vertical_exaggeration(parser.value(exaggeration).toDouble());
    view.set_field_of_view(parser.value(field_of_view).toDouble());
    if (parser.value(feather).toDouble() >= 0.0) {
        view.set_pole_feather(parser.value(feather).toDouble());
    }
    view.set_coastlines(parser.isSet(coastlines));
    view.set_graticule(parser.isSet(graticule));
    view.set_sky(!parser.isSet(no_sky), std::nullopt, std::nullopt,
                 parser.value(sky_height).toDouble());
    if (parser.isSet(stars)) {
        view.set_stars(true, parser.value(star_brightness).toDouble());
    }
    if (!parser.value(when).isEmpty()) {
        bool number = false;
        double seconds = parser.value(when).toDouble(&number);
        if (!number) {
            QDateTime date = QDateTime::fromString(parser.value(when), Qt::ISODate);
            if (!date.isValid()) {
                std::fprintf(stderr, "--time: not a time: %s\n", qPrintable(parser.value(when)));
                return 2;
            }
            if (date.timeSpec() == Qt::LocalTime) {
                date.setTimeZone(QTimeZone::UTC); // no zone given: UTC
            }
            seconds = static_cast<double>(date.toMSecsSinceEpoch()) / 1000.0;
        }
        view.set_time(seconds);
    }
    const QStringList lines = parser.values(line);
    for (qsizetype k = 0; k < lines.size(); ++k) {
        const QStringList parts = lines[k].split(QLatin1Char('@'));
        const QStringList numbers = parts[0].split(QLatin1Char(','));
        std::vector<double> lons;
        std::vector<double> lats;
        for (qsizetype i = 0; i + 1 < numbers.size(); i += 2) {
            lons.push_back(numbers[i].toDouble());
            lats.push_back(numbers[i + 1].toDouble());
        }
        view.add_lines("line" + std::to_string(k), lons, lats, {},
                       parser.value(line_colour).toStdString(), parser.value(line_width).toDouble(),
                       0.0, 0.0, parts.size() > 1 ? parts[1].toDouble() : 0.0, 0.01);
    }
    const int point_count = parser.value(points).toInt();
    if (point_count > 0) {
        std::mt19937_64 random(1);
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        std::vector<double> lons(static_cast<std::size_t>(point_count));
        std::vector<double> lats(static_cast<std::size_t>(point_count));
        for (int i = 0; i < point_count; ++i) {
            lons[static_cast<std::size_t>(i)] = 180.0 * unit(random);
            lats[static_cast<std::size_t>(i)] = std::asin(unit(random)) * 180.0 / std::numbers::pi;
        }
        const double heights[1] = {parser.value(points_height).toDouble()};
        view.add_points("points", lons, lats, heights, "#ffffcc00", 6.0, "#ff202020", 1.0);
    }
    if (parser.isSet(objects)) {
        for (const auto& [object_id, item] : mapglobe::demo::demo_objects()) {
            view.add_object(item, object_id);
        }
    }
    if (parser.isSet(shapes)) {
        for (const auto& [object_id, item] : mapglobe::demo::shape_objects()) {
            view.add_object(item, object_id);
        }
        const std::string picture = mapglobe::demo::demo_picture_file();
        for (const auto& [object_id, item] : mapglobe::demo::image_objects(picture)) {
            view.add_object(item, object_id);
        }
        for (const auto& [object_id, item] : mapglobe::demo::grid_objects()) {
            view.add_object(item, object_id);
        }
        const std::string model = mapglobe::demo::demo_model_file();
        for (const auto& [object_id, item] : mapglobe::demo::model_objects(model)) {
            view.add_object(item, object_id);
        }
    }
    if (parser.isSet(volumes)) {
        for (const auto& [object_id, item] : mapglobe::demo::volume_objects()) {
            view.add_object(item, object_id);
        }
    }
    if (parser.isSet(volume_trial)) {
        view.add_object(mapglobe::demo::trial_volume(parser.value(volume_frame).toStdString()),
                        "volume trial");
    }
    if (!parser.value(moving).isEmpty()) {
        const std::string model = mapglobe::demo::demo_aircraft_file();
        for (const auto& [object_id, item] :
             mapglobe::demo::moving_objects(model, parser.value(moving).toDouble())) {
            view.add_object(item, object_id);
        }
    }
    if (!parser.value(sensor).isEmpty()) {
        const std::string model = mapglobe::demo::demo_satellite_file();
        for (const auto& [object_id, item] :
             mapglobe::demo::sensor_objects(model, parser.value(sensor).toDouble())) {
            view.add_object(item, object_id);
        }
    }
    const int mode = parser.value(depth_mode) == QLatin1String("clear")
                         ? mapglobe::globe_depth::DEPTH_CLEAR
                         : mapglobe::globe_depth::DEPTH_RANGE;
    view.set_depth_slicing(mode, parser.value(depth_ratio).toDouble());
    // Grabs need a shown widget; this one is shown but not on screen.
    globe.setAttribute(Qt::WA_DontShowOnScreen);
    globe.resize(width, view_height);
    globe.show();
    mapglobe::globe_scene::ViewState state;
    state.lon = parser.value(lon).toDouble();
    state.lat = parser.value(lat).toDouble();
    state.height = parser.value(height).toDouble();
    state.heading = parser.value(heading).toDouble();
    state.tilt = parser.value(tilt).toDouble();
    state.roll = parser.value(roll).toDouble();
    state.lit = parser.isSet(lit);
    view.apply_view_state(state);
    view.set_tile_edges(parser.isSet(edges));
    if (parser.isSet(follow_first) && !parser.value(moving).isEmpty()) {
        view.follow_object(mapglobe::demo::LOOPS[0].name, mapglobe::demo::FOLLOW_RANGE,
                           mapglobe::demo::FOLLOW_HEADING, mapglobe::demo::FOLLOW_TILT, true, 0.0);
    }
    if (!parser.value(sensor).isEmpty()) {
        // The satellite camera's view, drawn off the screen at the widget's pixel ratio
        namespace demo = mapglobe::demo;
        const double ratio = globe.devicePixelRatioF();
        mapglobe::qt::OffscreenGlobe camera(
            static_cast<int>(std::lround(demo::CAMERA_WIDTH * ratio)),
            static_cast<int>(std::lround(demo::CAMERA_HEIGHT * ratio)), ratio, parser.value(tiles));
        if (!camera.is_valid()) {
            std::fprintf(stderr, "the camera's view cannot be drawn: %s\n", camera.error().c_str());
            return 1;
        }
        camera.view().set_layers(view.layer_names());
        camera.view().set_terrain(view.terrain());
        camera.view().set_field_of_view(demo::CAMERA_FIELD);
        const demo::SensorState pass = demo::sensor_state(parser.value(sensor).toDouble());
        camera.view().set_camera_pose(pass.eye, pass.forward, pass.up);
        camera.settle();
        view.set_overlay("camera",
                         demo::camera_overlay(camera.render(false).image(), pass.look, ratio),
                         "top-left");
    }

    QImage image = globe.render_image();
    double slowest_ms = 0.0; // of the frames rendered here while loading (core)
    int slowest_meshes = 0;
    for (int rounds = 0; view.is_busy() && rounds < 100; ++rounds) {
        wait_until_idle(app, globe, 5000);
        image = globe.render_image();
        if (view.scene().stats.build_ms > slowest_ms) {
            slowest_ms = view.scene().stats.build_ms;
            slowest_meshes = view.scene().surface.last_mesh_builds;
        }
    }
    image = globe.render_image(); // one more frame, to time it with nothing loading
    const int timed = parser.value(time_frames).toInt();
    double frame_wall_ms = 0.0;
    if (timed > 0) {
        QElapsedTimer clock;
        clock.start();
        for (int k = 0; k < timed; ++k) {
            image = globe.render_image();
        }
        frame_wall_ms = static_cast<double>(clock.nsecsElapsed()) * 1e-6 / timed;
    }
    if (!image.save(output)) {
        std::fprintf(stderr, "could not save %s\n", qPrintable(output));
        return 1;
    }
    const auto& stats = view.scene().stats;
    const mapglobe::qt::GraphicsInfo info = view.graphics_info();
    std::printf("%s: %dx%d px, %d tiles (%zu draws, %d line segments), max level %d, %d textures, "
                "frame %.1f ms (core %.1f ms), backend %s on %s%s\n",
                qPrintable(output), image.width(), image.height(), stats.tiles, stats.draws,
                stats.line_segments, stats.max_level, stats.textures, info.frame_ms, stats.build_ms,
                info.backend.c_str(), info.device.c_str(),
                info.device_type == "software" ? " (software)" : "");
    if (stats.points > 0) {
        std::printf("points drawn: %d\n", stats.points);
    }
    if (timed > 0) {
        std::printf("%d frames timed: %.1f ms a frame, read back\n", timed, frame_wall_ms);
    }
    if (view.terrain()) {
        const auto& ground = view.scene().heights;
        const auto& camera = view.scene().camera;
        std::printf("terrain: %d tiles, %d ready, %d meshes made in the last frame, ground under "
                    "the camera %.1f m, highest %.0f m%s%s\n",
                    ground.tile_count(), ground.ready_count(), view.scene().surface.last_mesh_builds,
                    ground.ground_height(camera.lon, camera.lat), ground.max_height(),
                    ground.last_error().empty() ? "" : ", error: ", ground.last_error().c_str());
        std::printf("slowest frame while loading: core %.1f ms, %d meshes made in it\n", slowest_ms,
                    slowest_meshes);
    }
    std::printf("depth: near %.2f m, far %.0f m, far/near %.0f, %zu slice(s) %s\n",
                stats.near_plane, stats.far_plane, stats.far_plane / stats.near_plane, stats.slices,
                stats.slices > 1 ? qPrintable(parser.value(depth_mode)) : "");
    view.shutdown();
    return 0;
}
