// "calls" cases of GlobePolygons (wrappers as in the first version's case runner).

#include "case_runner.hpp"

#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_polygons.hpp>

#include <algorithm>

namespace cases {

namespace gpoly = mapglobe::globe_polygons;
namespace go = mapglobe::globe_objects;

namespace {

std::vector<double> flatten(const std::vector<mapglobe::Vec3>& points) {
    std::vector<double> out;
    for (const mapglobe::Vec3& p : points) {
        out.insert(out.end(), {p.x, p.y, p.z});
    }
    return out;
}

} // namespace

void register_globe_polygons() {
    calls()["GlobePolygons.polygon_mesh"] = [](const json& a) {
        const std::vector<go::Ring> rings = rings_of(a[0]);
        const go::RingArrays r = go::ring_arrays(rings, true);
        const std::optional<double> top =
            a[3].is_null() ? std::nullopt : std::optional<double>(number(a[3]));
        const gpoly::PolygonMesh mesh = gpoly::polygon_mesh(
            r.lons, r.lats, r.alts, r.starts, a[1].get<std::string>(), number(a[2]), top);
        long long lo = 0;
        long long hi = 0;
        long long sum = 0;
        bool first = true;
        for (const auto& t : mesh.triangles) {
            for (std::uint32_t v : t) {
                lo = first ? v : std::min<long long>(lo, v);
                hi = first ? v : std::max<long long>(hi, v);
                sum += v;
                first = false;
            }
        }
        std::vector<double> ring_table;
        for (std::size_t i = 0; i < mesh.rings.lons.size(); ++i) {
            ring_table.insert(ring_table.end(),
                              {mesh.rings.lons[i], mesh.rings.lats[i], mesh.rings.alts[i]});
        }
        const auto [rp_lo, rp_hi] =
            std::minmax_element(mesh.ring_points.begin(), mesh.ring_points.end());
        long long rp_sum = 0;
        for (auto v : mesh.ring_points) {
            rp_sum += v;
        }
        return json{
            {"points", mesh.points.size()},
            {"triangles", mesh.triangles.size()},
            {"columns", column_stats(flatten(mesh.points), 3)},
            {"top", mesh.top_points ? column_stats(flatten(*mesh.top_points), 3) : json(nullptr)},
            {"indices", json::array({3 * mesh.triangles.size(), lo, hi, sum})},
            {"heights", column_stats(mesh.heights, 1)},
            {"rings",
             json::array({mesh.rings.lons.size(), mesh.rings.starts, column_stats(ring_table, 3)})},
            {"ring_points", json::array({*rp_lo, *rp_hi, rp_sum})},
            {"area", num(gpoly::triangle_area(mesh.points, mesh.triangles))}};
    };
}

} // namespace cases
