// "calls" cases of GlobeTiles.

#include "case_runner.hpp"

#include <mapglobe/core/globe_tiles.hpp>

namespace cases {

namespace gt = mapglobe::globe_tiles;

void register_globe_tiles() {
    auto& t = calls();
    t["GlobeTiles.mercator_y"] = [](const json& a) { return num(gt::mercator_y(number(a[0]))); };
    t["GlobeTiles.parse_colour"] = [](const json& a) {
        const auto rgba = gt::parse_colour(a[0].get<std::string>());
        if (!rgba) {
            return json(nullptr);
        }
        return json::array({num((*rgba)[0]), num((*rgba)[1]), num((*rgba)[2]), num((*rgba)[3])});
    };
    t["GlobeTiles.parse_tile_sets"] = [](const json& a) {
        json rows = json::array();
        for (const gt::TileSet& ts : gt::parse_tile_sets(a[0].get<std::string>())) {
            // The first version had no polar kind: a polar tile set was unsupported
            const int kind = ts.kind() == gt::KIND_POLAR ? gt::KIND_UNSUPPORTED : ts.kind();
            rows.push_back(json::array(
                {ts.name, ts.title, kind, ts.folder, ts.extension, ts.url_template,
                 ts.tile_size, ts.min_zoom, ts.max_zoom,
                 json::array({ts.matrix_size_z0[0], ts.matrix_size_z0[1]}), ts.background_color,
                 ts.attribution, ts.tile_path("tiles", 3, 4, 5), ts.tile_url(3, 4, 5)}));
        }
        return rows;
    };
    t["GlobeTiles.build_indices"] = [](const json& a) {
        const std::vector<std::uint16_t> indices = gt::build_indices(a[0].get<int>());
        long long sum = 0;
        for (std::uint16_t i : indices) {
            sum += i;
        }
        json first = json::array();
        json last = json::array();
        for (std::size_t i = 0; i < 24 && i < indices.size(); ++i) {
            first.push_back(indices[i]);
        }
        for (std::size_t i = indices.size() >= 12 ? indices.size() - 12 : 0; i < indices.size();
             ++i) {
            last.push_back(indices[i]);
        }
        return json{{"count", indices.size()}, {"sum", sum}, {"first", first}, {"last", last}};
    };
    t["GlobeTiles.build_tile_mesh"] = [](const json& a) {
        const gt::TileMesh mesh = gt::build_tile_mesh(number(a[0]), number(a[1]), number(a[2]),
                                                      number(a[3]), a[4].get<int>(), number(a[5]));
        const std::vector<double> values(mesh.vertices.begin(), mesh.vertices.end());
        return json{{"centre", to_json(mesh.centre)},
                    {"count", mesh.count()},
                    {"columns", column_stats(values, 9)}};
    };
}

} // namespace cases
