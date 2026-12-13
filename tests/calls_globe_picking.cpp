// "calls" cases of GlobePicking.

#include "case_runner.hpp"

#include <mapglobe/core/globe_picking.hpp>

namespace cases {

void register_globe_picking() {
    calls()["GlobePicking.ray_triangles"] = [](const json& a) {
        return to_json(mapglobe::globe_picking::ray_triangles(vec3(a[0]), vec3(a[1]), vec3s(a[2]),
                                                              vec3s(a[3]), vec3s(a[4])));
    };
}

} // namespace cases
