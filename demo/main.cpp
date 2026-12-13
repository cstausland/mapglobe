// The MapGlobe demo window: mapglobe_demo [tiles folder] [--terrain] [--place NAME], or
// mapglobe_demo --check out.png
//
// The tiles folder holds a basemaps.json (see tools/make_natural_earth_tiles.py). Without
// one, the bundled Natural Earth base layer is shown. --terrain starts with terrain on, and
// --place at a place of the Go to menu (in the browser, the page passes them as the
// arguments of qtLoad).

#include "demo_window.hpp"

#include <QApplication>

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
    QString place;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--terrain")) {
            terrain = true;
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
    if (!place.isEmpty() && !window.go_to_place(place)) {
        qWarning("mapglobe_demo: no place named %s", qPrintable(place));
    }
    return app.exec();
}
