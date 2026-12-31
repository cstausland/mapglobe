# Building and testing

How the parts of the code work together is in [architecture.md](architecture.md).

## The source

| Folder | Contents |
|---|---|
| `include/mapglobe/core`, `src/core` | the core (`mapglobe::core`): no Qt, no GPU. The camera, the tiles and layers, the objects, the scene and its frame as plain data, the globe view without a toolkit (`globe_view.hpp`), the height layer, the tile store. It talks to the rest through two seams: a `Host` (files, downloads, threads) and a `RenderDevice` (`globe_device.hpp`) |
| `include/mapglobe/qt`, `src/qt`, `qt` | the Qt layer (`mapglobe::qt`): the RenderDevice on QRhi (`globe_rhi`), the Qt Host (`globe_qt_host`), the tile store's reading connections and writer threads (`globe_qt_store`), `GlobeView` (all of the globe but the widget) and the thin C++ `GlobeWidget`. The shaders and the bundled data are compiled in as Qt resources |
| `include/mapglobe/gles`, `src/gles`, `gles` | the RenderDevice on OpenGL ES 3.0 (`mapglobe::gles`), which is WebGL 2 in a browser: no Qt. `cmake/GlesShaders.cmake` makes its shaders from `shaders` |
| `include/mapglobe/web`, `src/web`, `web` | the globe in a web page without Qt (`mapglobe::web`, Emscripten): the Host on the page's fetch and 2D canvas, and `GlobeView` on a canvas. `src/web/globe_web.js` is the page's side |
| `shaders`, `data` | the shaders' GLSL, and the bundled data: the basemaps' list, Natural Earth's tiles and coastlines, the geoid's grid, the stars, the height sources |
| `bindings/python` | the Python package: `mapglobe._core` (the objects and the height layer) and `mapglobe.qt._qt` (`GlobeView`), pybind11 modules, with the Python files over them |
| `demo` | `mapglobe_demo`: the demo window; `demo/web`: the demo page without Qt |
| `tools` | `mapglobe_snapshot`: the globe offscreen to a PNG; `mapglobe_tiles`: the tile store's tools ([tile-store.md](tile-store.md), section 6); `demo_objects.hpp`, `demo_volume.hpp` and `demo_moving.hpp`, the demo's test objects; `check_flat_look.py`; the scripts that made the bundled data; `run_notebook.py`; `ci`, for the wheels |
| `examples` | Jupyter notebooks for the Python package, saved with their pictures: `globe.ipynb`, and `colab.ipynb` for Google Colab |
| `tests` | doctest tests (`mapglobe_tests`). `case_runner.*` runs the shared cases in `tests/cases`; `calls_*.cpp` list each module's functions. `tests/qt`: `mapglobe_qt_tests`, the Qt layer's tests. `tests/python`: the Python package's tests. `tests/reference`: reference images |
| `third_party` | nlohmann/json, doctest, earcut.hpp, Clipper2, GeographicLib's geodesic routines, LodePNG, cgltf and SQLite (`third_party/README.md`) |

## On the desktop

With CMake 3.25 or newer, from the clone:

```
cmake --preset msvc            (Windows; or clang, gcc)
cmake --build --preset msvc
ctest --preset msvc
```

The Qt layer and its programs are built when CMake finds Qt 6.12 (Core, Gui, Widgets,
Network and ShaderTools) in `MAPGLOBE_QT_DIR` or on `CMAKE_PREFIX_PATH`. The `msvc` preset
looks in `C:/Qt/6.12.1/msvc2022_64`; set `-DMAPGLOBE_QT_DIR=...` for another place.
Without Qt it builds the core only. On Windows the programs land in
`build/msvc/qt/Release`, with the Qt libraries next to them (`windeployqt`):

```
build\msvc\qt\Release\mapglobe_demo.exe [tiles folder]
build\msvc\qt\Release\mapglobe_snapshot.exe out.png --lon 16 --lat 64 --height 6000000 --coastlines
```

`mapglobe_demo --check out.png` runs the demo off the screen: it adds the test objects
and points, waits for the tiles and saves the globe's image. The demo also takes
`--terrain`, `--lit` (the lit look, as *View, Lighting* turns it on), `--place NAME` (a
place of its *Go to* menu), `--volume-trial` (a made-up 3D grid of a storm, drawn
see-through), `--volume-frame lonlat|local|polar` (its frame: a lon/lat grid, a local one,
or as a radar sees it), `--moving` (the moving aircraft, playing) and `--measure-here
SECONDS` (the frame rate where the view is, measured that long after the start and written
to the log as well). `mapglobe_snapshot` takes the two volume options too, `--volumes` (the
demo's radar volume and ash cloud), `--moving SECONDS` (the moving aircraft as they are that
far into the play) and `--follow` (the camera following the first of them).

Options:

- `MAPGLOBE_BUILD_TESTS`, `MAPGLOBE_BUILD_PROGRAMS`: the tests, and the demo and tools
  (on when MapGlobe is the top project, off inside another).
- `MAPGLOBE_BUILD_PYTHON`: the Python package (below).
- `MAPGLOBE_SQLITE`: which SQLite the tile store uses ([tile-store.md](tile-store.md),
  section 5).
- `MAPGLOBE_WARNINGS_AS_ERRORS`.

An application that writes or reads PNG files, such as a sensor's 16-bit grey images, can link
MapGlobe's copy of LodePNG as `mapglobe::lodepng` (`#include <lodepng.h>`). That name is kept.

## The Python package

`-DMAPGLOBE_BUILD_PYTHON=ON` builds the package with the interpreter that has PySide6 6.12
and NumPy (pybind11 is taken from it, or downloaded):

```
cmake --preset msvc -DMAPGLOBE_BUILD_PYTHON=ON -DPython_EXECUTABLE=<python.exe>
cmake --build --preset msvc
```

The package lands in `build/msvc/python/mapglobe`. With `build/msvc/python` on
`sys.path`, `import mapglobe.qt` gives the widget. Without Qt, only `mapglobe` and
`mapglobe.heights` are built.

The page of `mapglobe.Globe`, the globe that a web browser draws, is built apart, by the
`web` preset ([below](#without-qt)). A program that uses the package from the build folder
finds it with `MAPGLOBE_WEB_DIR=build/web/web/page`. For a wheel, or `cmake --install`, copy
the five files of `build/web/web/page` to `bindings/python/page` first, or name their folder
with `-DMAPGLOBE_PAGE_DIR=...`. The source distribution on PyPI has them.

`pyproject.toml` builds wheels with scikit-build-core:
`pip wheel . -C cmake.define.MAPGLOBE_QT_DIR=C:/Qt/6.12.1/msvc2022_64`. The released wheels
are built by `.github/workflows/release.yml`: it builds the page once, then the wheels with
cibuildwheel, which installs Qt with `tools/ci/install_qt.sh` and tests each wheel with
`tools/ci/test_wheel.py`, first without PySide6. The Windows wheels have Microsoft's C++
runtime in them.

## In the browser

The core and its tests also build for WebAssembly and run under Node.js. This needs the
Emscripten SDK that Qt 6.12 uses (5.0.5), with `EMSDK` set (run `emsdk_env` first):

```
cmake --preset emscripten
cmake --build --preset emscripten
ctest --preset emscripten
```

The demo also builds for the browser, with Qt 6.12's single-threaded WebAssembly build
(the `wasm` preset; edit its Qt paths for another installation). The same `EMSDK` is
needed. `emsdk_env.bat` started from Git Bash prints bash `export` lines instead of
setting the variables, so run it from a Windows command prompt. Then:

```
cmake --preset wasm
cmake --build --preset wasm
python -m http.server 8765 --bind 127.0.0.1 --directory build/wasm/qt
```

and open http://127.0.0.1:8765/mapglobe_demo.html. The browser build uses the kind of
exceptions the Qt package was built with (JavaScript exceptions,
`MAPGLOBE_WASM_EXCEPTIONS=js`). With no threads there, the Host decodes images on the GUI
thread, between frames. The build puts the geoid's grid beside the page, for terrain:
AWS's height tiles may be fetched by a page of any site. The demo takes its arguments as
the page's `qtLoad` arguments.

### Without Qt

The `web` preset builds the globe for a web page without Qt, on WebGL 2, with the same
Emscripten SDK:

```
cmake --preset web
cmake --build --preset web
python -m http.server 8765 --bind 127.0.0.1 --directory build/web/web
```

and open http://127.0.0.1:8765/ for the demo page. Its address takes options:
`?lon=16&lat=64&height=6000000&lit&stars&coastlines` (`demo/web/main.cpp` has them all).
The program is about 1.9 MB (0.8 MB compressed), against about 24 MB with Qt. It uses no
threads, so the site needs no special headers.

An application of its own adds MapGlobe with `MAPGLOBE_BUILD_WEB` on, and links
`mapglobe::web`. The guide says how to use it ([guide.md](guide.md), *In a web page*).

## The tests

- `mapglobe_tests`: the core's doctest tests, and every shared case in `tests/cases`: the
  functions, the camera, the gestures and the scene scripts, and the files with formats
  of their own (`tests/cases/README.md`). With `MAPGLOBE_TEST_LOCALE=de_DE.UTF-8` they
  all run in that C locale, where printf would write a decimal comma (ctest's
  `unit_decimal_comma`).
- `mapglobe_qt_tests`: the Qt layer: the tile store's threads, the Qt Host against a
  small HTTP server, the RHI device, `GlobeView`. Run it with `QT_QPA_PLATFORM=offscreen`
  to keep its windows off the screen.
- `tests/web/check.mjs`: the page without Qt in a real browser (Chrome, Chromium or Edge,
  without a window): `node tests/web/check.mjs`, after the `web` preset is built, with
  Node.js 22 or newer. It tries the mouse, the wheel, the keys, fingers, other sizes,
  several globes, graphics taken away and data that is not there. `--snapshot build/msvc/qt/Release/mapglobe_snapshot.exe` also holds the page's
  pictures against the ones Qt's globe draws, and `--software` draws without a GPU.
- `tests/web/check_python.mjs`: `mapglobe.Globe`, the Python package's globe that a browser
  draws, in the same way: `node tests/web/check_python.mjs`, after the `web` preset and the
  Python package are built. `--qt` holds its pictures against `OffscreenGlobe`'s. To use
  such a build by hand, set `MAPGLOBE_WEB_DIR` to `build/web/web/page`. One check shows the
  globe over a notebook's channel (`_channel.py`, `notebook_cell.js`) that loses messages.
- `tests/python`: `python -m unittest discover -s tests/python`, with the package built
  (`MAPGLOBE_PYTHON_PATH` names another folder than `build/msvc/python`).
  Those that need PySide6 are left out without it. `test_channel.py` checks that channel
  without a browser or a notebook. `test_notebook.py` runs the notebooks of
  `examples` (it needs the page, and Chrome, Edge, Brave or Chromium, and fetches some map
  tiles).
- `tools/run_notebook.py examples/globe.ipynb` runs the notebook without Jupyter and saves its
  pictures in it. Do that after a change to the notebook: GitHub shows the saved ones.
- `tools/check_flat_look.py` renders nine views of the flat look on WARP (Direct3D 11 in
  software) and compares them pixel by pixel with `tests/reference/flat_look`. The flat
  look must stay the same to the pixel.

## Conventions

The core was ported from MapGlobe's first version, in Python, and keeps its ways where
results depend on them:

- **The names.** A Python module became a file (`GlobeMath.py` is `globe_math.hpp/.cpp`,
  in the namespace `mapglobe::globe_math`), with the same names for functions and classes.
- **Python's numeric semantics** (`include/mapglobe/core/py.hpp`): `%` on floats takes
  the sign of the divisor, `round` rounds halves to even, and `math.radians` multiplies by
  pi / 180.
- **NumPy arrays** became `std::vector` or `std::span`, and vectors of 3 `Vec3`
  (`include/mapglobe/core/vec.hpp`; matrices are row-major, as in NumPy).
- **Numbers in texts and files** are written and read with `py.hpp`'s functions (or
  `std::to_chars`), never with printf, strtod or `std::stod`: those take the C locale's
  decimal point, a comma where a program has set the user's locale (Qt does, on Linux and
  macOS).
- **Everything in a shared case must agree** within the file's tolerance. When the code
  differs for a good reason, the case is changed on purpose, with the reason.

The code is formatted with clang-format (`.clang-format`).
