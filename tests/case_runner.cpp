#include "case_runner.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cases {

namespace {

// Headings (degrees, wrapping at 360): object keys, and places in lists under a key.
const std::set<std::string> ANGLE_KEYS = {"heading"};
const std::map<std::string, std::size_t> ANGLE_INDICES = {{"camera", 3}, {"look_at", 3}};
const std::size_t NO_INDEX = std::numeric_limits<std::size_t>::max();
const std::size_t LIMIT = 20;

std::string text(const json& value) {
    std::string s = value.dump();
    return s.size() > 200 ? s.substr(0, 200) + "..." : s;
}

/// A JSON number, or one of the strings "nan", "inf", "-inf"; nothing otherwise.
std::optional<double> number_of(const json& value) {
    if (value.is_number()) {
        return value.get<double>();
    }
    if (value.is_string()) {
        const std::string s = value.get<std::string>();
        if (s == "nan") {
            return std::numeric_limits<double>::quiet_NaN();
        }
        if (s == "inf") {
            return std::numeric_limits<double>::infinity();
        }
        if (s == "-inf") {
            return -std::numeric_limits<double>::infinity();
        }
    }
    return std::nullopt;
}

bool is_integer(const json& value) {
    return value.is_number_integer() || value.is_number_unsigned();
}

bool numbers_agree(double e, double a, const Tolerance& tol, double scale, bool angle) {
    if (std::isnan(e) || std::isnan(a)) {
        return std::isnan(e) && std::isnan(a);
    }
    if (std::isinf(e) || std::isinf(a)) {
        return e == a;
    }
    if (angle) {
        const double d = std::fmod(std::abs(e - a), 360.0);
        return std::min(d, 360.0 - d) <= tol.abs + tol.rel * 360.0;
    }
    if (scale < 0.0) {
        scale = std::max(std::abs(e), std::abs(a));
    }
    return std::abs(e - a) <= tol.abs + tol.rel * scale;
}

void compare_columns(const json& expected, const json& actual, const Tolerance& tol,
                     const std::string& path, std::vector<std::string>& problems) {
    if (!actual.is_array() || expected.size() != actual.size()) {
        problems.push_back(path + ": " + text(actual) + ", expected " + text(expected));
        return;
    }
    for (std::size_t c = 0; c < expected.size(); ++c) {
        const json& e = expected[c];
        const json& a = actual[c];
        if (!a.is_array() || a.size() != e.size()) {
            problems.push_back(path + "[" + std::to_string(c) + "]: " + text(a) + ", expected " +
                               text(e));
            continue;
        }
        const double scale = std::max(std::abs(number(e[0])), std::abs(number(e[1])));
        for (std::size_t k = 0; k < e.size(); ++k) {
            if (!numbers_agree(number(e[k]), number(a[k]), tol, scale, false)) {
                problems.push_back(path + "[" + std::to_string(c) + "]: " + text(a) +
                                   ", expected " + text(e));
                break;
            }
        }
    }
}

void compare_into(const json& expected, const json& actual, const Tolerance& tol,
                  const std::string& path, std::vector<std::string>& problems,
                  std::size_t angle_index, bool angle) {
    if (problems.size() >= LIMIT) {
        return;
    }
    if (is_integer(expected) && is_integer(actual) && !angle) {
        if (expected.get<long long>() != actual.get<long long>()) {
            problems.push_back(path + ": " + text(actual) + ", expected " + text(expected));
        }
        return;
    }
    const std::optional<double> e = number_of(expected);
    const std::optional<double> a = number_of(actual);
    if (e && a) {
        if (!numbers_agree(*e, *a, tol, -1.0, angle)) {
            problems.push_back(path + ": " + text(actual) + ", expected " + text(expected));
        }
        return;
    }
    if (expected.is_object() && actual.is_object()) {
        std::set<std::string> keys_e;
        std::set<std::string> keys_a;
        for (auto it = expected.begin(); it != expected.end(); ++it) {
            keys_e.insert(it.key());
        }
        for (auto it = actual.begin(); it != actual.end(); ++it) {
            keys_a.insert(it.key());
        }
        if (keys_e != keys_a) {
            problems.push_back(path + ": keys differ: " + text(actual) + ", expected " +
                               text(expected));
            return;
        }
        for (auto it = expected.begin(); it != expected.end(); ++it) {
            const std::string& key = it.key();
            if (key == "columns") {
                compare_columns(it.value(), actual[key], tol, path + ".columns", problems);
            } else {
                const auto index = ANGLE_INDICES.find(key);
                compare_into(it.value(), actual[key], tol, path + "." + key, problems,
                             index == ANGLE_INDICES.end() ? NO_INDEX : index->second,
                             ANGLE_KEYS.count(key) > 0);
            }
        }
        return;
    }
    if (expected.is_array() && actual.is_array()) {
        if (expected.size() != actual.size()) {
            problems.push_back(path + ": " + std::to_string(actual.size()) + " items, expected " +
                               std::to_string(expected.size()));
            return;
        }
        for (std::size_t i = 0; i < expected.size(); ++i) {
            compare_into(expected[i], actual[i], tol, path + "[" + std::to_string(i) + "]",
                         problems, NO_INDEX, i == angle_index);
        }
        return;
    }
    if (expected != actual) {
        problems.push_back(path + ": " + text(actual) + ", expected " + text(expected));
    }
}

} // namespace

std::vector<std::string> compare(const json& expected, const json& actual, const Tolerance& tol) {
    std::vector<std::string> problems;
    compare_into(expected, actual, tol, "", problems, NO_INDEX, false);
    return problems;
}

Tolerance tolerance_of(const json& data, const Tolerance& fallback) {
    if (!data.is_object()) {
        return fallback;
    }
    Tolerance t = fallback;
    if (data.contains("rel")) {
        t.rel = data["rel"].get<double>();
    }
    if (data.contains("abs")) {
        t.abs = data["abs"].get<double>();
    }
    return t;
}

Tolerance default_tolerance(const std::string& kind) {
    if (kind == "calls") {
        return {1e-10, 1e-9};
    }
    if (kind == "camera") {
        return {1e-9, 1e-7};
    }
    if (kind == "gestures") {
        return {1e-7, 1e-6};
    }
    return {1e-5, 1e-5};
}

json load(const std::string& name) {
    const std::string path = std::string(MAPGLOBE_CASES_DIR) + "/" + name + ".json";
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot read " + path);
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return json::parse(buffer.str());
}

// ----------------------------------------------------------------- plain data

json num(double value) {
    if (std::isnan(value)) {
        return "nan";
    }
    if (std::isinf(value)) {
        return value > 0.0 ? "inf" : "-inf";
    }
    return value;
}

json to_json(mapglobe::Vec3 v) {
    return json::array({num(v.x), num(v.y), num(v.z)});
}

json to_json(const mapglobe::Mat3& m) {
    json rows = json::array();
    for (int i = 0; i < 3; ++i) {
        rows.push_back(json::array({num(m.m[i][0]), num(m.m[i][1]), num(m.m[i][2])}));
    }
    return rows;
}

json to_json(const mapglobe::Mat4& m) {
    json rows = json::array();
    for (int i = 0; i < 4; ++i) {
        rows.push_back(
            json::array({num(m.m[i][0]), num(m.m[i][1]), num(m.m[i][2]), num(m.m[i][3])}));
    }
    return rows;
}

json to_json(const mapglobe::globe_math::Geodetic& g) {
    return json::array({num(g.lon), num(g.lat), num(g.height)});
}

json to_json(const std::optional<mapglobe::Vec3>& v) {
    return v ? to_json(*v) : json(nullptr);
}

json to_json(const std::vector<double>& values) {
    json out = json::array();
    for (double v : values) {
        out.push_back(num(v));
    }
    return out;
}

json column_stats(const std::vector<double>& values, std::size_t width) {
    const std::size_t rows = width ? values.size() / width : 0;
    json stats = json::array();
    for (std::size_t c = 0; c < width; ++c) {
        double lo = std::numeric_limits<double>::infinity();
        double hi = -std::numeric_limits<double>::infinity();
        // Neumaier sums, as accurate as numpy's pairwise ones.
        double sum = 0.0;
        double sum_c = 0.0;
        double sq = 0.0;
        double sq_c = 0.0;
        auto add = [](double& s, double& comp, double v) {
            const double t = s + v;
            comp += std::abs(s) >= std::abs(v) ? (s - t) + v : (v - t) + s;
            s = t;
        };
        for (std::size_t r = 0; r < rows; ++r) {
            const double v = values[r * width + c];
            lo = std::min(lo, v);
            hi = std::max(hi, v);
            add(sum, sum_c, v);
            add(sq, sq_c, v * v);
        }
        const double n = static_cast<double>(rows);
        stats.push_back(json::array(
            {num(lo), num(hi), num((sum + sum_c) / n), num(std::sqrt((sq + sq_c) / n))}));
    }
    return stats;
}

double number(const json& value) {
    const std::optional<double> v = number_of(value);
    if (!v) {
        throw std::runtime_error("not a number: " + text(value));
    }
    return *v;
}

mapglobe::Vec3 vec3(const json& value) {
    return {number(value.at(0)), number(value.at(1)), number(value.at(2))};
}

std::vector<double> numbers(const json& value) {
    std::vector<double> out;
    for (const json& v : value) {
        out.push_back(number(v));
    }
    return out;
}

std::vector<mapglobe::globe_objects::Ring> rings_of(const json& value) {
    std::vector<mapglobe::globe_objects::Ring> rings;
    for (const json& ring : value) {
        mapglobe::globe_objects::Ring points;
        for (const json& p : ring) {
            points.push_back({number(p[0]), number(p[1]), p.size() > 2 ? number(p[2]) : 0.0});
        }
        rings.push_back(std::move(points));
    }
    return rings;
}

namespace {

std::vector<mapglobe::globe_objects::GeoPoint> geo_points(const json& value) {
    std::vector<mapglobe::globe_objects::GeoPoint> out;
    for (const json& p : value) {
        out.push_back({number(p[0]), number(p[1]), p.size() > 2 ? number(p[2]) : 0.0});
    }
    return out;
}

std::array<double, 2> pair_of(const json& value) {
    return {number(value[0]), number(value[1])};
}

} // namespace

mapglobe::globe_objects::Item make_item(const json& spec) {
    namespace go = mapglobe::globe_objects;
    const std::string kind = spec.at("type").get<std::string>();
    auto unknown = [&](const std::string& key) {
        throw std::invalid_argument("unknown field " + key + " for " + kind);
    };
    if (kind == "shape") {
        go::ShapeItem item;
        for (const auto& [key, v] : spec.items()) {
            if (key == "type") {
            } else if (key == "rings") {
                item.rings = rings_of(v);
            } else if (key == "closed") {
                item.closed = v.get<bool>();
            } else if (key == "interpolation") {
                item.interpolation = v.get<std::string>();
            } else if (key == "colour") {
                item.colour = v.get<std::string>();
            } else if (key == "width") {
                item.width = number(v);
            } else if (key == "dash") {
                item.dash = number(v);
            } else if (key == "gap") {
                item.gap = number(v);
            } else if (key == "fill_colour") {
                item.fill_colour = v.get<std::string>();
            } else if (key == "extrude") {
                item.extrude = v.get<bool>();
            } else if (key == "wall_colour") {
                item.wall_colour = v.get<std::string>();
            } else if (key == "top_altitude") {
                if (!v.is_null()) {
                    item.top_altitude = number(v);
                }
            } else if (key == "vertical_edges") {
                item.vertical_edges = v.get<bool>();
            } else if (key == "dash2") {
                item.dash2 = number(v);
            } else if (key == "gap2") {
                item.gap2 = number(v);
            } else {
                unknown(key);
            }
        }
        return item;
    }
    if (kind == "points") {
        go::PointSetItem item;
        for (const auto& [key, v] : spec.items()) {
            if (key == "type") {
            } else if (key == "points") {
                item.points = geo_points(v);
            } else if (key == "colour") {
                item.colour = v.get<std::string>();
            } else if (key == "size") {
                item.size = number(v);
            } else if (key == "outline_colour") {
                item.outline_colour = v.get<std::string>();
            } else if (key == "outline_width") {
                item.outline_width = number(v);
            } else if (key == "symbol") {
                item.symbol = v.get<std::string>();
            } else if (key == "icon") {
                item.icon = v.get<std::string>();
            } else if (key == "icon_anchor") {
                item.icon_anchor = pair_of(v);
            } else if (key == "drop_lines") {
                item.drop_lines = v.get<bool>();
            } else if (key == "drop_line_colour") {
                item.drop_line_colour = v.get<std::string>();
            } else if (key == "icon_size") {
                item.icon_size = number(v);
            } else {
                unknown(key);
            }
        }
        return item;
    }
    if (kind == "label") {
        go::LabelItem item;
        for (const auto& [key, v] : spec.items()) {
            if (key == "type") {
            } else if (key == "lon") {
                item.lon = number(v);
            } else if (key == "lat") {
                item.lat = number(v);
            } else if (key == "text") {
                item.text = v.get<std::string>();
            } else if (key == "alt") {
                item.alt = number(v);
            } else if (key == "colour") {
                item.colour = v.get<std::string>();
            } else if (key == "font_size") {
                item.font_size = number(v);
            } else if (key == "background") {
                item.background = v.get<std::string>();
            } else if (key == "padding") {
                item.padding = number(v);
            } else if (key == "anchor") {
                item.anchor = pair_of(v);
            } else if (key == "offset") {
                item.offset = pair_of(v);
            } else {
                unknown(key);
            }
        }
        return item;
    }
    if (kind == "mesh") {
        go::MeshItem item;
        for (const auto& [key, v] : spec.items()) {
            if (key == "type") {
            } else if (key == "points") {
                item.points = geo_points(v);
            } else if (key == "triangles") {
                item.triangles.clear();
                for (const json& t : v) {
                    item.triangles.push_back({t[0].get<std::uint32_t>(), t[1].get<std::uint32_t>(),
                                              t[2].get<std::uint32_t>()});
                }
            } else if (key == "colours") {
                item.colours.clear();
                if (v.is_string()) {
                    item.colours.push_back(v.get<std::string>());
                } else {
                    for (const json& c : v) {
                        item.colours.push_back(c.get<std::string>());
                    }
                }
            } else if (key == "lit") {
                item.lit = v.get<bool>();
            } else {
                unknown(key);
            }
        }
        return item;
    }
    throw std::invalid_argument("unknown item type " + kind);
}

std::vector<mapglobe::Vec3> vec3s(const json& value) {
    std::vector<mapglobe::Vec3> out;
    for (const json& v : value) {
        out.push_back(vec3(v));
    }
    return out;
}

std::map<std::string, Call>& calls() {
    static std::map<std::string, Call> table;
    return table;
}

} // namespace cases
