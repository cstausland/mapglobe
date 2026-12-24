# Third-party code

Each library is kept exactly as published, apart from leaving out files MapGlobe does not
build. Its license is in its folder.

| Folder | Library | Version | Source | License | Left out |
|---|---|---|---|---|---|
| `json` | nlohmann/json | 3.12.0 | https://github.com/nlohmann/json/releases/tag/v3.12.0 (single-header `json.hpp`) | MIT | Everything except the single header |
| `doctest` | doctest | 2.5.3 | https://github.com/doctest/doctest/releases/tag/v2.5.3 (`doctest/doctest.h`) | MIT | Everything except the single header |
| `earcut` | earcut.hpp (Mapbox) | as bundled in the Python package `mapbox_earcut` 2.1.0 (its sdist, `include/mapbox/earcut.hpp`) | https://pypi.org/project/mapbox-earcut/2.1.0/ | ISC | Everything except the header. It is the copy MapGlobe's first version (in Python) used, so the shared test cases triangulate alike. |
| `clipper2` | Clipper2 (Angus Johnson): polygon unions in a plane, for corridors | 2.0.1 (tag `Clipper2_2.0.1`, commit 21ebba05db8894f0c7217ad35ea518080f324946) | https://github.com/AngusJohnson/Clipper2/releases/tag/Clipper2_2.0.1 (`CPP/Clipper2Lib`) | Boost Software License 1.0 | Everything except `CPP/Clipper2Lib/include/clipper2` and `CPP/Clipper2Lib/src`, and of those `clipper.export.h` (the DLL interface). Built with `USINGZ`. |
| `geodesic` | GeographicLib's C library (Charles Karney), `geodesic.c` and `geodesic.h`, version 2.2.0 | as distributed with PROJ 9.8.1 | https://github.com/OSGeo/PROJ/tree/9.8.1/src | MIT/X11 (the license text was written out from the files' header) | Everything else. The shared test cases were recorded with pyproj 3.8, which uses this PROJ, so geodesics come out alike. |
| `lodepng` | LodePNG (Lode Vandevenne), `lodepng.cpp` and `lodepng.h`; it decodes the geoid grid and height tiles. An application may link it as `mapglobe::lodepng`, a name that is kept | 20261207 (commit 95678a980e3f3d5633fa4a58a8d3e7b3854d64ee, 2026-12-09) | https://github.com/lvandeve/lodepng | zlib | Everything else (examples, the tests, `pngdetail`). Built with `LODEPNG_NO_COMPILE_DISK`: the core reads no files. |
| `cgltf` | cgltf (Johannes Kuhlmann), `cgltf.h`: glTF 2.0 models read from memory | 1.15 (tag `v1.15`, commit 360db1a95480fe102ae9c69b27c5d101167ff5ba) | https://github.com/jkuhlmann/cgltf/releases/tag/v1.15 (SHA-256 of `cgltf.h`: `e378a21c084bf1f288bb799de827bb26906efb024255f1ecf1705ea13f11c6ec`) | MIT | Everything except `cgltf.h` and `LICENSE`. `cgltf_impl.cpp` is ours: the one file that compiles the implementation, with numbers read whatever the C locale is. Its file functions are never called: a model's files come through the Host. |
| `sqlite` | SQLite, the amalgamation (`sqlite3.c`, `sqlite3.h`, `sqlite3ext.h`), for the tile store (`docs/tile-store.md`) | 3.54.1 | https://sqlite.org/2026/sqlite-amalgamation-3540100.zip (SHA3-256 `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`, as given on https://sqlite.org/download.html) | public domain (`LICENSE.md` quotes the files' notice) | `shell.c` (the command-line program) |

pybind11 is not stored here: CMake takes it from the Python environment, or downloads it
(v3.0.1), when the Python modules are built. Only its license is here, in `pybind11/`,
since its headers are compiled into the modules.

To update a library, replace its files with the new release, update this table, and run
the full test suite, including the shared test cases (`tests/cases`).
