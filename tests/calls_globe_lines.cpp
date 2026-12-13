// "calls" cases of GlobeLines.

#include "case_runner.hpp"

#include <mapglobe/core/globe_lines.hpp>

#include <fstream>
#include <iterator>

namespace cases {

namespace gl = mapglobe::globe_lines;

namespace {

json lines_json(const gl::Lines& lines) {
    return json::array({to_json(lines.lons), to_json(lines.lats), lines.starts});
}

std::vector<std::int64_t> int64s(const json& value) {
    std::vector<std::int64_t> out;
    for (const json& v : value) {
        out.push_back(v.get<std::int64_t>());
    }
    return out;
}

} // namespace

void register_globe_lines() {
    auto& t = calls();
    t["GlobeLines.graticule_step"] = [](const json& a) {
        return num(gl::graticule_step(number(a[0]), number(a[1])));
    };
    t["GlobeLines.meridian_limit"] = [](const json& a) {
        return num(gl::meridian_limit(number(a[0]), number(a[1])));
    };
    t["GlobeLines.graticule_lines"] = [](const json& a) {
        return lines_json(gl::graticule_lines(number(a[0])));
    };
    t["GlobeLines.densify_path"] = [](const json& a) {
        const std::vector<double> lons = numbers(a[0]);
        const std::vector<double> lats = numbers(a[1]);
        const std::vector<double> heights =
            a[2].is_array() ? numbers(a[2]) : std::vector<double>{number(a[2])};
        const std::vector<std::int64_t> starts = int64s(a[3]);
        const gl::Densified d =
            gl::densify_path(lons, lats, heights, starts, number(a[4]), a[5].get<std::string>());
        return json::array({to_json(d.lons), to_json(d.lats), to_json(d.heights), d.starts});
    };
    t["GlobeLines.read_lines_file"] = [](const json& a) {
        const std::string path = std::string(MAPGLOBE_REPOSITORY_DIR) + "/" + a[0].get<std::string>();
        std::ifstream file(path, std::ios::binary);
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                              std::istreambuf_iterator<char>());
        const gl::Lines lines = gl::read_lines_file(bytes);
        long long starts_sum = 0;
        for (std::int64_t s : lines.starts) {
            starts_sum += s;
        }
        std::vector<double> table;
        for (std::size_t i = 0; i < lines.lons.size(); ++i) {
            table.push_back(lines.lons[i]);
            table.push_back(lines.lats[i]);
        }
        return json{{"lines", lines.starts.size()},
                    {"points", lines.lons.size()},
                    {"starts_sum", starts_sum},
                    {"first", json::array({num(lines.lons.front()), num(lines.lats.front())})},
                    {"last", json::array({num(lines.lons.back()), num(lines.lats.back())})},
                    {"columns", column_stats(table, 2)}};
    };
}

} // namespace cases
