// mapglobe._core: the part of MapGlobe for Python that needs no Qt: the object items and
// the outlines a 2D map draws for them, the star catalogue, the globe a page draws, and the
// height layer (the submodule heights). Importing it loads neither Qt nor PySide6.

#include "helpers.hpp"

#include <pybind11/pybind11.h>

PYBIND11_MODULE(_core, m) {
    m.doc() = "MapGlobe without Qt: the object items, the outlines, the star catalogue and "
              "the height layer (use the packages mapglobe and mapglobe.heights).";
    m.attr("__version__") = MAPGLOBE_VERSION;
    mapglobe_python::bind_objects(m);
    mapglobe_python::bind_remote_globe(m);
    mapglobe_python::bind_tile_file(m);
    pybind11::module_ heights =
        m.def_submodule("heights", "The height layer (use the package mapglobe.heights).");
    mapglobe_python::bind_heights(heights);
    mapglobe_python::bind_sqlite_info(m);
}
