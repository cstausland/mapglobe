// The MapGlobe demo window: mapglobe_demo [tiles folder] [--terrain] [--lit] [--place NAME]
// [--volume-trial] [--volume-frame lonlat|local|polar] [--moving] [--measure-here SECONDS],
// or mapglobe_demo --check out.png
//
// The tiles folder holds a basemaps.json (see tools/make_natural_earth_tiles.py). Without
// one, the bundled Natural Earth base layer is shown. --terrain starts with terrain on, --lit
// in the lit look, --place at a place of the Go to menu, --volume-trial at the made-up 3D
// grid (in the frame --volume-frame says, lon/lat when left out), --moving at the moving
// aircraft, playing; --measure-here measures
// the frame rate where the view is, SECONDS after the start (in the browser, the page
// passes them as the arguments of qtLoad).

#include "demo_window.hpp"

#include <QApplication>
#include <QTimer>
#include <string>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    // mapglobe_demo --check out.png: off the screen, for checks without a display.
    if (argc > 2 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--check")) {
        mapglobe::demo::DemoWindow window({});
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1280, 820);
        window.show();
        return window.check(QString::fromLocal8Bit(argv[2])) ? 0 : 1;
    }
    QString tiles_dir;
    bool terrain = false;
    bool lit = false;
    QString place;
    bool volume_trial = false;
    bool moving = false;
    std::string volume_frame = "lonlat";
    int measure_after_ms = -1;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--terrain")) {
            terrain = true;
        } else if (arg == QLatin1String("--lit")) {
            lit = true;
        } else if (arg == QLatin1String("--volume-trial")) {
            volume_trial = true;
        } else if (arg == QLatin1String("--moving")) {
            moving = true;
        } else if (arg == QLatin1String("--volume-frame") && i + 1 < argc) {
            volume_frame = QString::fromLocal8Bit(argv[++i]).toStdString();
        } else if (arg == QLatin1String("--measure-here") && i + 1 < argc) {
            measure_after_ms =
                static_cast<int>(QString::fromLocal8Bit(argv[++i]).toDouble() * 1000.0);
        } else if (arg == QLatin1String("--place") && i + 1 < argc) {
            place = QString::fromLocal8Bit(argv[++i]);
        } else {
            tiles_dir = arg;
        }
    }
    mapglobe::demo::DemoWindow window(tiles_dir);
    window.resize(1280, 820);
    window.show();
    if (terrain) {
        window.set_terrain(true);
    }
    if (lit) {
        window.set_lighting(true);
    }
    if (!place.isEmpty() && !window.go_to_place(place)) {
        qWarning("mapglobe_demo: no place named %s", qPrintable(place));
    }
    if (volume_trial) {
        window.add_test_volume(volume_frame);
    }
    if (moving) {
        window.add_test_moving();
    }
    if (measure_after_ms >= 0) {
        QTimer::singleShot(measure_after_ms, &window,
                           [&window]() { window.measure_frame_rate_here(); });
    }
    return app.exec();
}
