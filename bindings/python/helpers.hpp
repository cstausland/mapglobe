// Helpers shared by the two Python modules, mapglobe._core and mapglobe.qt._qt: NumPy
// arrays as spans, points and rings from lists or arrays, paths, colours.

#pragma once

#include <mapglobe/core/globe_objects.hpp>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe_python {

namespace py = pybind11;
namespace go = mapglobe::globe_objects;

using Doubles = py::array_t<double, py::array::c_style | py::array::forcecast>;
using Int64s = py::array_t<std::int64_t, py::array::c_style | py::array::forcecast>;

inline std::span<const double> span_of(const Doubles& a) {
    return {a.data(), static_cast<std::size_t>(a.size())};
}

inline std::span<const std::int64_t> span_of(const Int64s& a) {
    return {a.data(), static_cast<std::size_t>(a.size())};
}

template <typename T>
inline T* pointer(std::uintptr_t address) {
    return reinterpret_cast<T*>(address);
}

/// [lon, lat] or [lon, lat, alt] points, from lists or an (n, 2|3) array.
inline std::vector<go::GeoPoint> points_of(const py::handle& points) {
    std::vector<go::GeoPoint> out;
    for (py::handle p : points) {
        const py::sequence s = py::reinterpret_borrow<py::sequence>(p);
        const std::size_t n = py::len(s);
        if (n < 2) {
            throw py::value_error("a point is [lon, lat] or [lon, lat, alt]");
        }
        out.push_back({py::float_(s[0]), py::float_(s[1]), n > 2 ? double(py::float_(s[2])) : 0.0});
    }
    return out;
}

inline std::vector<go::Ring> rings_of(const py::handle& rings) {
    std::vector<go::Ring> out;
    for (py::handle ring : rings) {
        out.push_back(points_of(ring));
    }
    return out;
}

inline std::array<double, 2> pair_of(const py::handle& value) {
    const py::sequence s = py::reinterpret_borrow<py::sequence>(value);
    return {py::float_(s[0]), py::float_(s[1])};
}

inline py::tuple tuple_of(const std::array<double, 2>& v) {
    return py::make_tuple(v[0], v[1]);
}

/// Exactly N numbers, from a list, a tuple or an array; ValueError for another count.
template <std::size_t N>
inline std::array<double, N> numbers_of(const py::handle& value, const char* name) {
    const py::sequence s = py::reinterpret_borrow<py::sequence>(value);
    if (py::len(s) != N) {
        throw py::value_error(std::string(name) + " has " + std::to_string(N) + " numbers");
    }
    std::array<double, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = py::float_(s[i]);
    }
    return out;
}

template <std::size_t N>
inline std::optional<std::array<double, N>> maybe_numbers_of(const py::handle& value,
                                                             const char* name) {
    if (value.is_none()) {
        return std::nullopt;
    }
    return numbers_of<N>(value, name);
}

/// A file's path: a str, bytes or an os.PathLike (os.fspath), as UTF-8.
inline std::string path_of(const py::handle& path) {
    return py::module_::import("os").attr("fspath")(path).cast<std::string>();
}

/// A transform: None, or (rotation, translation): 3 rows of 3 numbers and 3 numbers (metres,
/// ECEF); from lists, tuples or arrays.
inline std::optional<go::Transform> transform_of(const py::handle& value) {
    if (value.is_none()) {
        return std::nullopt;
    }
    const py::sequence pair = py::reinterpret_borrow<py::sequence>(value);
    const py::sequence rows = py::reinterpret_borrow<py::sequence>(pair[0]);
    if (py::len(pair) != 2 || py::len(rows) != 3) {
        throw py::value_error(
            "a transform is (rotation, translation): 3 rows of 3 numbers, and 3 numbers");
    }
    go::Transform t;
    for (std::size_t r = 0; r < 3; ++r) {
        const std::array<double, 3> row = numbers_of<3>(rows[r], "a rotation's row");
        for (std::size_t c = 0; c < 3; ++c) {
            t.rotation.m[r][c] = row[c];
        }
    }
    const std::array<double, 3> shift = numbers_of<3>(pair[1], "a translation");
    t.translation = {shift[0], shift[1], shift[2]};
    return t;
}

/// A transform as (rotation rows, translation), or None.
inline py::object transform_tuple(const std::optional<go::Transform>& t) {
    if (!t) {
        return py::none();
    }
    const auto row = [&](int r) {
        return py::make_tuple(t->rotation.m[r][0], t->rotation.m[r][1], t->rotation.m[r][2]);
    };
    return py::make_tuple(py::make_tuple(row(0), row(1), row(2)),
                          py::make_tuple(t->translation.x, t->translation.y, t->translation.z));
}

/// Colours: one string, or a list of them.
inline std::vector<std::string> strings_of(const py::handle& values) {
    std::vector<std::string> out;
    if (py::isinstance<py::str>(values)) {
        out.push_back(values.cast<std::string>());
    } else {
        for (py::handle v : values) {
            out.push_back(v.cast<std::string>());
        }
    }
    return out;
}

/// Which SQLite the tile store uses (SQLITE, sqlite_library, sqlite_version), for
/// _sqlite_library.check_module().
void bind_sqlite_info(py::module_& m);

/// The object items, their frames and moves, the outlines and the star catalogue.
void bind_objects(py::module_& m);
void bind_remote_globe(py::module_& m);
void bind_tile_file(py::module_& m);

/// The height layer.
void bind_heights(py::module_& m);

} // namespace mapglobe_python
