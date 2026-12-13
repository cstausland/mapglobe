// "calls" cases of GlobeMath.

#include "case_runner.hpp"

#include <mapglobe/core/globe_math.hpp>

namespace cases {

namespace gm = mapglobe::globe_math;

void register_globe_math() {
    auto& t = calls();
    t["GlobeMath.geodetic_to_ecef_scalar"] = [](const json& a) {
        return to_json(gm::geodetic_to_ecef_scalar(number(a[0]), number(a[1]), number(a[2])));
    };
    t["GlobeMath.ecef_to_geodetic_scalar"] = [](const json& a) {
        return to_json(gm::ecef_to_geodetic_scalar(number(a[0]), number(a[1]), number(a[2])));
    };
    t["GlobeMath.enu_axes"] = [](const json& a) {
        const gm::Enu e = gm::enu_axes(number(a[0]), number(a[1]));
        return json::array({to_json(e.east), to_json(e.north), to_json(e.up)});
    };
    t["GlobeMath.wrap_lon"] = [](const json& a) { return num(gm::wrap_lon(number(a[0]))); };
    t["GlobeMath.wrap_180"] = [](const json& a) { return num(gm::wrap_180(number(a[0]))); };
    t["GlobeMath.geodesic_angle"] = [](const json& a) {
        return num(gm::geodesic_angle(number(a[0]), number(a[1]), number(a[2]), number(a[3])));
    };
    t["GlobeMath.ray_ellipsoid"] = [](const json& a) {
        return num(gm::ray_ellipsoid(vec3(a[0]), vec3(a[1]), number(a[2])));
    };
    t["GlobeMath.ray_sphere"] = [](const json& a) {
        return num(gm::ray_sphere(vec3(a[0]), vec3(a[1]), number(a[2])));
    };
    t["GlobeMath.rotation_matrix"] = [](const json& a) {
        return to_json(gm::rotation_matrix(vec3(a[0]), number(a[1])));
    };
    t["GlobeMath.perspective_gl"] = [](const json& a) {
        return to_json(gm::perspective_gl(number(a[0]), number(a[1]), number(a[2]), number(a[3])));
    };
    t["GlobeMath.horizon_culling_point"] = [](const json& a) {
        const std::vector<mapglobe::Vec3> points = vec3s(a[0]);
        return to_json(gm::horizon_culling_point(points, vec3(a[1])));
    };
    t["GlobeMath.scaled_point_occluded"] = [](const json& a) {
        return json(gm::scaled_point_occluded(number(a[0]), number(a[1]), number(a[2]),
                                              number(a[3]), vec3(a[4])));
    };
}

} // namespace cases
