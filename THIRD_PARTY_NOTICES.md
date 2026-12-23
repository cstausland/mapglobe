# Third-party notices

MapGlobe is licensed under the MIT licence. It contains or bundles the following
third-party material.

## CesiumJS: horizon culling

`src/core/globe_math.cpp` (`horizon_culling_point`, `scaled_point_occluded`) is adapted
from CesiumJS, `EllipsoidalOccluder.js`
(`computeMagnitude`, `isScaledSpacePointVisible`).

- Copyright CesiumJS Contributors
- Licensed under the Apache License, Version 2.0:
  https://www.apache.org/licenses/LICENSE-2.0
- Source: https://github.com/CesiumGS/cesium
- Changes: rewritten in Python with numpy, and from that in C++; the culling point is not
  computed when any point lies more than a quarter turn from the chosen direction.

## Natural Earth

The bundled base layer tiles in `data/natural_earth/` (and the local pyramid
that `tools/make_natural_earth_tiles.py` makes) are made from Natural Earth I with
Shaded Relief and Water, 1:50m (https://www.naturalearthdata.com). The bundled
coastlines, `data/ne_50m_coastline.bin`, are converted from the Natural Earth
1:50m coastline (`tools/make_coastline_data.py`). Natural Earth is in the public domain.
"Made with Natural Earth."

## The Yale Bright Star Catalogue

The bundled stars, `data/bsc5_stars.csv`, are converted from the Bright Star
Catalogue, 5th Revised Ed. (Hoffleit, D. and Warren, Jr., W. H., 1991; CDS catalogue
V/50), by `tools/make_stars.py`. The catalogue was distributed by the Astronomical Data
Center at NASA Goddard Space Flight Center, and is distributed by the Centre de Données
astronomiques de Strasbourg (CDS, https://cdsarc.cds.unistra.fr/viz-bin/cat/V/50). Its
positions, proper motions, magnitudes and B−V colours are kept as the catalogue gives
them; entries without a position (14 novae and removed objects) are left out.

## EGM2008, the geoid

The bundled geoid grid, `data/egm2008-5.png`, holds the heights of the EGM2008
geoid every 5' of latitude and longitude. It is converted, with its values unchanged, by
`tools/make_geoid.py` from GeographicLib's `egm2008-5` grid (Charles Karney, 2009,
https://geographiclib.sourceforge.io), which is made from the EGM2008 grid of the US
National Geospatial-Intelligence Agency (NGA, https://earth-info.nga.mil/). PROJ's data
package distributes NGA's EGM2008 grid, also made with GeographicLib, as public domain
(`us_nga_egm08_25.tif`, "License: Public Domain", in PROJ-data's `us_nga_README.txt`).
GeographicLib's pages give no other terms for its geoid files.

The C++ tests' points, `tests/data/geoid_heights.csv`, are every 250th point of
GeographicLib's `GeoidHeights.dat` (heights of the full EGM2008 model, computed with
NGA's programs).

## Third-party code

`third_party/` holds these libraries, each with its license in its folder
(`third_party/README.md` has the versions and sources). All but doctest are compiled
into MapGlobe's libraries and its Python modules:

- **earcut.hpp** (polygon triangulation): Copyright (c) 2015, Mapbox. ISC License.
- **GeographicLib's C geodesic routines** (`geodesic.c`, `geodesic.h`, as distributed
  with PROJ 9.8.1): Copyright (c) Charles Karney (2012-2022). MIT/X11 License.
- **nlohmann/json** 3.12.0: Copyright (c) 2013-2025 Niels Lohmann. MIT License.
- **Clipper2** 2.0.1 (polygon unions, for corridors): Copyright (c) Angus Johnson
  2010-2025. Boost Software License 1.0.
- **cgltf** 1.15 (glTF models): Copyright (c) 2018-2021 Johannes Kuhlmann. MIT License.
- **SQLite** 3.54.1 (the tile store): in the public domain
  (https://sqlite.org/copyright.html).
- **LodePNG** 20261207 (decodes the geoid grid and height tiles): Copyright (c)
  2005-2026 Lode Vandevenne. zlib License.
- **doctest** 2.5.3 (only in the tests): Copyright (c) 2016-2023 Viktor Kirilov. MIT
  License.

The Python modules are also built with **pybind11** (Copyright (c) 2016 Wenzel Jakob,
BSD 3-Clause License, `third_party/pybind11/LICENSE`), which CMake downloads or takes
from the Python environment; its headers are compiled into them.

## In the Python wheels

- **The globe's page** (`mapglobe/page/mapglobe_page.wasm` and `.js`) is compiled with
  Emscripten and contains parts of its libraries: Emscripten (Copyright (c) 2010-2026
  Emscripten authors, MIT License), musl (Copyright (c) 2005-2020 Rich Felker, et al., MIT
  License), and LLVM's libc++, libc++abi, compiler-rt and libunwind (Apache License 2.0 with
  LLVM Exceptions). https://github.com/emscripten-core/emscripten has the licences.
- **The Windows wheels** contain Microsoft's C++ runtime, `msvcp140.dll` and `msvcp140_2.dll`,
  unchanged: Copyright (c) Microsoft Corporation, redistributed under the Visual Studio
  licence terms (https://visualstudio.microsoft.com/license-terms/).

## Qt

MapGlobe uses Qt 6 (https://www.qt.io), under the GNU Lesser General Public License
version 3, and links to it as shared libraries. Qt is not part of MapGlobe's source, and
the Python wheels do not contain it: `mapglobe.qt` uses the Qt libraries of PySide6, which
`pip install "mapglobe[qt]"` installs.
