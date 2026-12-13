// "calls" cases of GlobeChunks and GlobeLight.

#include "case_runner.hpp"

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_light.hpp>

namespace cases {

namespace gch = mapglobe::globe_chunks;
namespace gli = mapglobe::globe_light;

void register_globe_chunks() {
    auto& t = calls();
    t["GlobeChunks.split_high_low"] = [](const json& a) {
        const std::vector<mapglobe::Vec3> points = vec3s(a[0]);
        const gch::HighLow hl = gch::split_high_low(points);
        json high = json::array();
        json low = json::array();
        for (std::size_t i = 0; i < points.size(); ++i) {
            high.push_back(json::array({hl.high[i][0], hl.high[i][1], hl.high[i][2]}));
            low.push_back(json::array({hl.low[i][0], hl.low[i][1], hl.low[i][2]}));
        }
        return json::array({high, low});
    };
    t["GlobeChunks.cell_groups"] = [](const json& a) {
        const std::vector<double> lons = numbers(a[0]);
        const std::vector<double> lats = numbers(a[1]);
        json groups = json::array();
        for (const auto& group : gch::cell_groups(lons, lats, a[2].get<std::size_t>())) {
            groups.push_back(group);
        }
        return groups;
    };
    t["GlobeLight.sun_direction_ecef"] = [](const json& a) {
        return to_json(gli::sun_direction_ecef(number(a[0])));
    };
    t["GlobeLight.subsolar_point"] = [](const json& a) {
        const gli::LonLat p = gli::subsolar_point(number(a[0]));
        return json::array({num(p.lon), num(p.lat)});
    };
}

} // namespace cases
