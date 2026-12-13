// The shared test cases (tests/cases/*.json) in C++: the same comparison as the Python
// version's case runner, and the table of ported functions for "calls" cases.

#pragma once

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/vec.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cases {

using json = nlohmann::json;

/// Two numbers agree when |a - b| <= abs + rel * max(|a|, |b|).
struct Tolerance {
    double rel = 0.0;
    double abs = 0.0;
};

/// The places where `actual` differs from `expected`, as text (empty when they agree).
std::vector<std::string> compare(const json& expected, const json& actual, const Tolerance& tol);

/// A file's or case's tolerance, falling back to `fallback`.
Tolerance tolerance_of(const json& data, const Tolerance& fallback);

/// The default tolerance of a kind of file.
Tolerance default_tolerance(const std::string& kind);

/// A case file, by name ("calls" reads tests/cases/calls.json).
json load(const std::string& name);

// ----------------------------------------------------------------- plain data

/// A double as JSON: NaN and the infinities as "nan", "inf", "-inf".
json num(double value);
json to_json(mapglobe::Vec3 v);
json to_json(const mapglobe::Mat3& m);
json to_json(const mapglobe::Mat4& m);
json to_json(const mapglobe::globe_math::Geodetic& g);
json to_json(const std::optional<mapglobe::Vec3>& v);
json to_json(const std::vector<double>& values);

/// [min, max, mean, rms] of each column of a row-major table with `width` columns (as
/// column_stats in case_runner.py).
json column_stats(const std::vector<double>& values, std::size_t width);

double number(const json& value);
mapglobe::Vec3 vec3(const json& value);
std::vector<double> numbers(const json& value);
std::vector<mapglobe::Vec3> vec3s(const json& value);
/// Rings of [lon, lat] or [lon, lat, alt] points (alt 0 when left out).
std::vector<mapglobe::globe_objects::Ring> rings_of(const json& value);
/// An object item from {"type": "shape" | "points" | "label" | "mesh", ...fields} (as
/// make_item in case_runner.py). Throws for an unknown type or field.
mapglobe::globe_objects::Item make_item(const json& spec);

// ----------------------------------------------------------------- calls

using Call = std::function<json(const json& args)>;

/// The ported functions, by their Python names ("GlobeMath.wrap_lon").
std::map<std::string, Call>& calls();

/// Each module's file adds its functions (calls_*.cpp).
void register_globe_math();
void register_globe_tiles();
void register_globe_camera();
void register_globe_depth();
void register_globe_editing();
void register_globe_chunks();
void register_globe_lines();
void register_globe_points();
void register_globe_meshes();
void register_globe_polygons();
void register_globe_objects();
void register_globe_picking();

// ----------------------------------------------------------------- other kinds

/// A "camera" case -> {"result": ...}.
json run_camera(const json& c);
/// A "gestures" case -> {"outputs": [...]}.
json run_gestures(const json& c);
/// A "scene" case -> {"outputs": [...]}; tile_sets: the file's basemaps.json text.
json run_scene(const json& c, const std::string& tile_sets);

} // namespace cases
