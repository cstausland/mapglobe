// "calls" cases of GlobeAtlas and GlobePoints (wrappers as in the first version's case runner).

#include "case_runner.hpp"

#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_points.hpp>

namespace cases {

namespace ga = mapglobe::globe_atlas;
namespace gpts = mapglobe::globe_points;

void register_globe_points() {
    auto& t = calls();
    t["GlobeAtlas.pack"] = [](const json& a) {
        ga::Atlas atlas;
        json out = json::array();
        for (const json& size : a[0]) {
            ga::AtlasImage image(ga::icon_key("x"));
            if (atlas.place(image, size[0].get<int>(), size[1].get<int>())) {
                out.push_back(json::array({image.page, image.x, image.y}));
            } else {
                out.push_back(nullptr);
            }
        }
        return out;
    };
    t["GlobePoints.PointSet"] = [](const json& a) {
        const std::vector<double> lons = numbers(a[0]);
        const std::vector<double> lats = numbers(a[1]);
        const std::vector<double> heights =
            a[2].is_array() ? numbers(a[2]) : std::vector<double>{number(a[2])};
        gpts::PointSet ps({"points", "", false}, lons, lats, heights, ga::icon_key("x"),
                          {number(a[3][0]), number(a[3][1])}, {number(a[4][0]), number(a[4][1])});
        ps.image = std::make_shared<ga::AtlasImage>(ga::icon_key("x"));
        ps.image->state = ga::STATE_READY;
        ps.image->width = a[5][0].get<int>();
        ps.image->height = a[5][1].get<int>();
        json chunks = json::array();
        for (const auto& chunk : ps.chunks) {
            const std::vector<double> instances(chunk->instances.begin(), chunk->instances.end());
            std::vector<double> positions;
            for (const mapglobe::Vec3& p : gpts::point_positions(chunk->instances)) {
                positions.insert(positions.end(), {p.x, p.y, p.z});
            }
            chunks.push_back(
                {{"centre", to_json(chunk->centre)},
                 {"radius", num(chunk->radius)},
                 {"horizon", to_json(chunk->horizon)},
                 {"count", chunk->count},
                 {"points", chunk->point_index},
                 {"instances",
                  column_stats(instances, mapglobe::globe_device::POINT_INSTANCE_FLOATS)},
                 {"positions", column_stats(positions, 3)}});
        }
        const gpts::Quad q = *ps.quad(number(a[6]));
        return json{{"low", num(ps.low)},
                    {"high", num(ps.high)},
                    {"ground", ps.ground},
                    {"chunks", chunks},
                    {"quad", json::array({num(q.width), num(q.height), num(q.cx), num(q.cy)})}};
    };
}

} // namespace cases
