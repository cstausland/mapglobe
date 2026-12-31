# MapGlobe

A 3D globe for Python and C++: tiled imagery, terrain, objects, light and stars. In Python it
opens in a window or in a Jupyter notebook, or is a widget in a Qt application.

```python
import mapglobe

globe = mapglobe.Globe()
globe.add_object(mapglobe.LabelItem(10.75, 59.91, "Oslo"), "oslo")
globe.fly_to(10.75, 59.91, 2_000_000)      # longitude, latitude, metres away
globe.show()
```

- **Imagery** from tile servers, folders and GeoPackage files: Web Mercator, EPSG:4326
  and polar projections, in layers with opacity. Downloads go into a cache, and offline
  packages are read first ([the tile store](https://github.com/cstausland/mapglobe/blob/main/docs/tile-store.md)).
- **Terrain** from height tiles (AWS's Terrarium tiles, or GeoPackages of heights made
  with GDAL) over the EGM2008 geoid, with vertical exaggeration.
- **Objects**: lines, walls, fills with holes, prisms, symbols, labels, icons, point sets
  of millions, meshes, spheres and ellipsoids (with a picture on them: the Moon), cones,
  images, grids of coloured cells, 3D grids seen through as clouds (a radar's volume
  scan, weather, ash), glTF models, corridors, and ready-made outlines (circle, ellipse,
  sector, annulus).
  They can be picked, dragged by handles and measured with a ruler.
- **Things that move**: models, spheres, cones and labels moved at each tick of the
  application's own clock without being built again, meshes and lines (orbits) moved as a
  whole, lines of sight and point sets given anew, grids given new values, tracks drawn up
  to the moment shown, and the camera following an object.
- **Views from anywhere**: the camera placed by the application (with a roll, out beyond
  the Moon, fields of view down to 0.01 degrees), frames drawn off the screen with each
  pixel's distance from the eye (a sensor's images), and several globes in one program
  sharing their downloads.
- **Two looks**: a flat one, with a map's exact colours, and a lit one, with the sun,
  the atmosphere, shadows, night and the stars of the Yale Bright Star Catalogue.
- **A height layer without Qt**: the heights of an area or of points from the same
  sources, with NumPy arrays in Python.
- **With Qt or without**: Qt draws it with Direct3D, Vulkan, Metal or OpenGL, and a browser
  with WebGL 2.

Frames drawn off the screen with distances, the cache of downloaded tiles, and terrain from
height files of your own are in the Qt version only.

## Install

There are two ways to install it for Python:

| | `pip install mapglobe` | `pip install "mapglobe[qt]"` |
|---|---|---|
| The globe | `mapglobe.Globe` | that, and `mapglobe.qt.GlobeWidget` |
| Where it is shown | a window of its own, or a Jupyter notebook's cell | in your PySide6 application's own window, among its other widgets |
| What draws it | your browser (WebGL 2) | Qt: Direct3D, Vulkan, Metal or OpenGL |
| What is installed with it | NumPy | NumPy and PySide6-Essentials (about 80 MB to download) |
| For | scripts, notebooks, looking at data | desktop applications made with Qt |

**Why two?** Most programs only need to show a globe, and nearly every computer has a browser
that can draw one. So the standard version uses that, and stays small and easy to install. It
also works in notebooks, where a Qt widget cannot be. But a globe that is a part of a Qt
application's window has to be a Qt widget, and that needs Qt, which is large and must be the
version MapGlobe was built with (PySide6 6.12). Only those who need it have to install it.

Both have the same objects and nearly the same calls, so a program can change from one to the
other. If you are not sure, take the first. (Up to 0.4.0, `pip install mapglobe` installed
PySide6 too. A program that uses `mapglobe.qt` now asks for `mapglobe[qt]`.)

The wheels are for Python 3.10 to 3.15 on Windows (x64), Linux (x86-64, glibc 2.34 or newer)
and macOS (Apple silicon, 14 or newer).

## Python

### In a window or a notebook

```python
import mapglobe

globe = mapglobe.Globe()
ring = mapglobe.circle(10.75, 59.91, 250_000)          # 250 km round Oslo
globe.add_object(mapglobe.ShapeItem([ring], closed=True, colour="#c03050",
                                    fill_colour="#40c03050"), "zone")
globe.add_object(mapglobe.LabelItem(10.75, 59.91, "Oslo"), "label")
globe.set_coastlines(True)
globe.set_lighting(True)              # the sun, the air and shadows
globe.set_sun_follows_camera(True)    # daylight, also when it is night there
globe.fly_to(10.75, 59.91, 2_500_000, tilt=50.0)
globe.objectClicked.connect(print)
globe.show()
```

In a script, `show()` opens a window and waits until it is closed. In a notebook it puts the
globe in the cell, and the next cells go on changing it. The window is Chrome's, Edge's,
Brave's or Chromium's, without tabs and address; with another browser it is a tab. The page
comes from the Python program itself, on your own computer: no web site is involved, except
those that maps and heights are downloaded from.

The notebook [examples/globe.ipynb](https://github.com/cstausland/mapglobe/blob/main/examples/globe.ipynb)
shows places, lines, areas, data from NumPy, maps, terrain, something that moves, and clicks
answered in Python.

**In Google Colab or on a JupyterHub** (from version 0.6), where Python runs on another computer
than your browser, `show()` sends the globe over the notebook's own connection. That needs
`pip install "mapglobe[notebook]"`, which adds anywidget; reload the notebook's page after it if
the globe does not come. There is
[an example to open in Colab](https://colab.research.google.com/github/cstausland/mapglobe/blob/main/examples/colab.ipynb).

### In a Qt application

```python
from PySide6.QtWidgets import QApplication
from mapglobe.qt import GlobeWidget, LabelItem, ShapeItem, circle

app = QApplication([])
globe = GlobeWidget()          # a QWidget: put it in a layout as any other
globe.add_object(ShapeItem([circle(10.75, 59.91, 5000.0)], closed=True,
                           colour="#c03050", fill_colour="#40c03050"), "zone")
globe.add_object(LabelItem(10.75, 59.91, "Oslo"), "label")
globe.fly_to(10.75, 59.91, 40000.0, tilt=60.0)
globe.resize(1000, 700)
globe.show()
app.exec()
```

`mapglobe.qt` also has `OffscreenGlobe`, which draws frames without a window, with each
pixel's distance.

### Heights

`mapglobe.heights` comes with both. It gives the heights of an area or of points, as NumPy
arrays:

```python
import mapglobe.heights as mh

layer = mh.Heights([mh.package_source("dem.gpkg")])   # a GeoPackage of heights
with layer.prepare(area=(10.0, 59.0, 11.5, 60.5), detail_m=30.0) as p:
    heights = p.sample(lon, lat)                         # NumPy arrays of one shape
    grid = p.grid((10.0, 59.0, 11.0, 60.0), 512, 256)   # float32, rows x columns
```

[docs/python.md](https://github.com/cstausland/mapglobe/blob/main/docs/python.md) has more.

## C++

MapGlobe builds inside another CMake project, through `FetchContent` or
`add_subdirectory`, and offers `mapglobe::core` (no Qt, no GPU), `mapglobe::qt` (the
widget) and, built with Emscripten, `mapglobe::web` (the globe in a web page, without Qt:
[the guide](https://github.com/cstausland/mapglobe/blob/main/docs/guide.md#in-a-web-page)).
Its tests and programs are then left out.

```cmake
include(FetchContent)
FetchContent_Declare(mapglobe
    GIT_REPOSITORY https://github.com/cstausland/mapglobe.git
    GIT_TAG v0.6.0)
FetchContent_MakeAvailable(mapglobe)
target_link_libraries(my_app PRIVATE mapglobe::qt)
```

It needs Qt 6.12 (Core, Gui, Widgets, Network and ShaderTools), found through
`CMAKE_PREFIX_PATH` or `MAPGLOBE_QT_DIR`, and a C++20 compiler.

```cpp
#include <mapglobe/qt/globe_widget.hpp>

mapglobe::qt::GlobeWidget globe;   // the widget; globe.view() has the globe's API
globe.view().fly_to(10.75, 59.91, 40000.0, 0.0, 60.0);
globe.show();
```

## Documentation

- [The globe, part by part](https://github.com/cstausland/mapglobe/blob/main/docs/guide.md): tile sets, objects, the lit look, the stars,
  terrain and the height layer.
- [Python](https://github.com/cstausland/mapglobe/blob/main/docs/python.md): the globe in a window or a notebook, the Qt
  widget and the height layer, with examples.
- [A notebook](https://github.com/cstausland/mapglobe/blob/main/examples/globe.ipynb) that shows most of it.
- [Building and testing](https://github.com/cstausland/mapglobe/blob/main/docs/building.md): from source, on the desktop and for the
  browser, and the tests.
- [How the code fits together](https://github.com/cstausland/mapglobe/blob/main/docs/architecture.md): for reading, changing or
  building on the code.
- [The tile store](https://github.com/cstausland/mapglobe/blob/main/docs/tile-store.md): the file format and its rules.

## Building from source

The C++ widget and the Python package with `mapglobe.qt`, with CMake 3.25 or newer, Qt 6.12
and, for Python, PySide6 6.12 and NumPy:

```
cmake --preset msvc -DMAPGLOBE_BUILD_PYTHON=ON     (Windows; or clang, gcc)
cmake --build --preset msvc
ctest --preset msvc
```

[docs/building.md](https://github.com/cstausland/mapglobe/blob/main/docs/building.md) has the details, and how to
build the page that `mapglobe.Globe` shows, which needs Emscripten and no Qt.

## History

MapGlobe was first written in Python, with NumPy, and then ported to C++. The shared test
cases in `tests/cases` were recorded with the first version, and the C++ code gives the
same results; the flat look is the same to the pixel.

## Licence

MIT ([LICENSE](https://github.com/cstausland/mapglobe/blob/main/LICENSE)). The bundled data and third-party code have their own terms,
listed in [THIRD_PARTY_NOTICES.md](https://github.com/cstausland/mapglobe/blob/main/THIRD_PARTY_NOTICES.md): Natural Earth, the Yale Bright
Star Catalogue, EGM2008, CesiumJS's horizon culling, and the libraries in `third_party`.
The Qt version uses Qt under the LGPL.
