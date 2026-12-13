// "calls" cases of GlobeDepth.

#include "case_runner.hpp"

#include <mapglobe/core/globe_depth.hpp>

namespace cases {

namespace gd = mapglobe::globe_depth;

void register_globe_depth() {
    auto& t = calls();
    t["GlobeDepth.split_ratio"] = [](const json& a) {
        return num(gd::split_ratio(a[0].get<int>(), number(a[1])));
    };
    t["GlobeDepth.frame_near"] = [](const json& a) {
        return num(gd::frame_near(number(a[0]), number(a[1])));
    };
    t["GlobeDepth.height_gap"] = [](const json& a) {
        return num(gd::height_gap(number(a[0]), number(a[1]), number(a[2])));
    };
}

} // namespace cases
