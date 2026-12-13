// "calls" cases of GlobeEditing.

#include "case_runner.hpp"

#include <mapglobe/core/globe_editing.hpp>

namespace cases {

namespace ge = mapglobe::globe_editing;

void register_globe_editing() {
    auto& t = calls();
    t["GlobeEditing.trimmed_number"] = [](const json& a) {
        return json(ge::trimmed_number(number(a[0]), a[1].get<int>()));
    };
    t["GlobeEditing.range_text"] = [](const json& a) { return json(ge::range_text(number(a[0]))); };
    t["GlobeEditing.azimuth_text"] = [](const json& a) {
        return json(ge::azimuth_text(number(a[0])));
    };
    t["GlobeEditing.ruler_measure"] = [](const json& a) {
        const ge::RulerMeasure m =
            ge::ruler_measure(number(a[0]), number(a[1]), number(a[2]), number(a[3]));
        return json::array({num(m.distance), num(m.azimuth)});
    };
    t["GlobeEditing.ruler_text"] = [](const json& a) {
        return json(ge::ruler_text(number(a[0]), number(a[1])));
    };
}

} // namespace cases
