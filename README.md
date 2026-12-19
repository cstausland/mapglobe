# MapGlobe

A 3D globe for Qt, C++ and Python: tiled imagery, terrain, objects, light and stars, in a
widget.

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
- **Qt's RHI** draws it: Direct3D, Vulkan, Metal or OpenGL. The C++ demo also runs in a
  browser (WebAssembly).

## Install

```
pip install mapglobe
```

The wheels are for Python 3.10 to 3.15 on Windows (x64), Linux (x86-64, glibc 2.34 or
newer) and macOS (Apple silicon, 14 or newer). They use the Qt libraries of PySide6,
which comes with them (PySide6-Essentials 6.12).

## Python

```python
from PySide6.QtWidgets import QApplication
from mapglobe.qt import GlobeWidget, LabelItem, ShapeItem, circle

app = QApplication([])
globe = GlobeWidget()
globe.add_object(ShapeItem([circle(10.75, 59.91, 5000.0)], closed=True,
                           colour="#c03050", fill_colour="#40c03050"), "zone")
globe.add_object(LabelItem(10.75, 59.91, "Oslo"), "label")
globe.set_terrain(True)        # heights from AWS's Terrarium tiles, downloaded as needed
globe.set_lighting(True)       # the sun, the air and shadows
globe.fly_to(10.75, 59.91, 40000.0, tilt=60.0)
globe.resize(1000, 700)
globe.show()
app.exec()
```

The package has three parts:

- `mapglobe`: the objects and outlines, without Qt;
- `mapglobe.qt`: `GlobeWidget`, a `QWidget`, and `OffscreenGlobe`, with the objects too;
- `mapglobe.heights`: the height layer, without Qt.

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
`add_subdirectory`, and offers two targets: `mapglobe::core` (no Qt, no GPU) and
`mapglobe::qt` (the widget). Its tests and programs are then left out.

```cmake
include(FetchContent)
FetchContent_Declare(mapglobe
    GIT_REPOSITORY https://github.com/cstausland/mapglobe.git
    GIT_TAG v0.4.0)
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
- [Python](https://github.com/cstausland/mapglobe/blob/main/docs/python.md): the three packages, with examples.
- [Building and testing](https://github.com/cstausland/mapglobe/blob/main/docs/building.md): from source, on the desktop and for the
  browser, and the tests.
- [The tile store](https://github.com/cstausland/mapglobe/blob/main/docs/tile-store.md): the file format and its rules.

## Building from source

With CMake 3.25 or newer, Qt 6.12 and, for Python, PySide6 6.12 and NumPy:

```
cmake --preset msvc -DMAPGLOBE_BUILD_PYTHON=ON     (Windows; or clang, gcc)
cmake --build --preset msvc
ctest --preset msvc
```

[docs/building.md](https://github.com/cstausland/mapglobe/blob/main/docs/building.md) has the details.

## History

MapGlobe was first written in Python, with NumPy, and then ported to C++. The shared test
cases in `tests/cases` were recorded with the first version, and the C++ code gives the
same results; the flat look is the same to the pixel.

## Licence

MIT ([LICENSE](https://github.com/cstausland/mapglobe/blob/main/LICENSE)). The bundled data and third-party code have their own terms,
listed in [THIRD_PARTY_NOTICES.md](https://github.com/cstausland/mapglobe/blob/main/THIRD_PARTY_NOTICES.md): Natural Earth, the Yale Bright
Star Catalogue, EGM2008, CesiumJS's horizon culling, and the libraries in `third_party`.
Qt is used under the LGPL.
