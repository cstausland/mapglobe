// A tile store file (docs/tile-store.md) as mapglobe.Globe's server reads it (_tiles.py):
// the tiles' bytes as they are, for the page to decode.

#include "helpers.hpp"

#include <mapglobe/core/globe_tile_store.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <pybind11/stl.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace mapglobe_python {

namespace {

namespace st = mapglobe::tile_store;

std::int64_t now() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace

// Each call holds the GIL, so one thread at a time uses the connection
void bind_tile_file(py::module_& m) {
    py::class_<st::TileStore>(m, "TileFile",
                              "A GeoPackage of tiles, read only (RuntimeError for another file).")
        .def(py::init([](const std::string& path) { return st::TileStore::open(path, true); }),
             py::arg("path"))
        .def_property_readonly("entry", &st::TileStore::entry, "Its basemaps.json entry, as JSON.")
        .def_property_readonly("is_cache",
                               [](const st::TileStore& s) { return s.kind() == st::Kind::cache; })
        .def_property_readonly("has_heights", &st::TileStore::coverage)
        .def(
            "fits",
            [](const st::TileStore& s, const std::string& entry) {
                return st::same_grid(s.tile_set(),
                                     mapglobe::globe_tiles::parse_tile_set("", entry));
            },
            py::arg("entry"), "Whether its tiles lie as those of this entry.")
        .def(
            "read",
            [](st::TileStore& s, int z, int x, int y,
               std::optional<double> cache_days) -> py::object {
                const st::ReadResult found = s.read({z, x, y}, cache_days, now());
                if (found.found != st::Found::tile) {
                    return py::none();
                }
                return py::bytes(reinterpret_cast<const char*>(found.data.data()),
                                 found.data.size());
            },
            py::arg("z"), py::arg("x"), py::arg("y"), py::arg("cache_days") = py::none(),
            "A tile's bytes, or None: not there, or older than cache_days in a cache.");
    m.def(
        "tidy_tile_file", [](const std::string& path) { st::TileStore::open(path, false); },
        py::arg("path"),
        "Take away the -wal and -shm files that only reading a cache leaves, when nobody else "
        "has it open.");
}

} // namespace mapglobe_python
