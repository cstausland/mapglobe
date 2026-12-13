// "calls" cases of GlobeMeshes (wrappers as in the first version's case runner).

#include "case_runner.hpp"

#include <mapglobe/core/globe_meshes.hpp>

#include <algorithm>
#include <cstring>

namespace cases {

namespace gm = mapglobe::globe_meshes;
using mapglobe::globe_device::Rgba;

namespace {

std::vector<gm::Triangle> triangles_of(const json& value) {
    std::vector<gm::Triangle> out;
    for (const json& t : value) {
        out.push_back(
            {t[0].get<std::uint32_t>(), t[1].get<std::uint32_t>(), t[2].get<std::uint32_t>()});
    }
    return out;
}

/// One (r, g, b, a), or a list of them.
std::vector<Rgba> colours_of(const json& value) {
    std::vector<Rgba> out;
    if (!value.empty() && value[0].is_array()) {
        for (const json& c : value) {
            out.push_back({number(c[0]), number(c[1]), number(c[2]), number(c[3])});
        }
    } else {
        out.push_back({number(value[0]), number(value[1]), number(value[2]), number(value[3])});
    }
    return out;
}

json vec3s_json(const std::vector<mapglobe::Vec3>& points) {
    json out = json::array();
    for (const mapglobe::Vec3& p : points) {
        out.push_back(to_json(p));
    }
    return out;
}

json mesh_vertex_columns(const std::vector<std::uint8_t>& data) {
    const std::size_t count = data.size() / mapglobe::globe_device::MESH_VERTEX_BYTES;
    std::vector<double> table;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* at = data.data() + i * mapglobe::globe_device::MESH_VERTEX_BYTES;
        float f[9];
        std::memcpy(f, at, sizeof f);
        table.insert(table.end(), f, f + 9);
        table.insert(table.end(), at + 36, at + 40);
    }
    return column_stats(table, 13);
}

} // namespace

void register_globe_meshes() {
    auto& t = calls();
    t["GlobeMeshes.vertex_normals"] = [](const json& a) {
        return vec3s_json(gm::vertex_normals(vec3s(a[0]), triangles_of(a[1])));
    };
    t["GlobeMeshes.rgba8"] = [](const json& a) {
        json out = json::array();
        for (const gm::Rgba8& c : gm::rgba8(colours_of(a[0]), a[1].get<std::size_t>())) {
            out.push_back(json::array({c[0], c[1], c[2], c[3]}));
        }
        return out;
    };
    t["GlobeMeshes.wall_mesh"] = [](const json& a) {
        std::vector<std::int64_t> starts;
        for (const json& s : a[2]) {
            starts.push_back(s.get<std::int64_t>());
        }
        const gm::Mesh mesh = gm::wall_mesh(vec3s(a[0]), vec3s(a[1]), starts);
        json triangles = json::array();
        for (const gm::Triangle& t : mesh.triangles) {
            triangles.push_back(json::array({t[0], t[1], t[2]}));
        }
        return json::array({vec3s_json(mesh.points), triangles});
    };
    t["GlobeMeshes.MeshPart"] = [](const json& a) {
        const gm::MeshPart part({"mesh", "", false}, vec3s(a[0]), triangles_of(a[1]),
                                colours_of(a[2]), numbers(a[3]), a[4].get<bool>(),
                                a[5].get<bool>());
        json chunks = json::array();
        for (std::size_t i = 0; i < part.chunks.size(); ++i) {
            const gm::MeshChunk& chunk = part.mesh_chunk(i);
            long long lo = chunk.indices.front();
            long long hi = chunk.indices.front();
            long long sum = 0;
            for (std::uint32_t v : chunk.indices) {
                lo = std::min<long long>(lo, v);
                hi = std::max<long long>(hi, v);
                sum += v;
            }
            std::vector<double> positions;
            for (const mapglobe::Vec3& p : chunk.positions()) {
                positions.insert(positions.end(), {p.x, p.y, p.z});
            }
            chunks.push_back({{"centre", to_json(chunk.centre)},
                              {"radius", num(chunk.radius)},
                              {"horizon", to_json(chunk.horizon)},
                              {"index_count", chunk.index_count},
                              {"indices", json::array({chunk.indices.size(), lo, hi, sum})},
                              {"vertices", mesh_vertex_columns(chunk.vertices)},
                              {"positions", column_stats(positions, 3)}});
        }
        return json{{"low", num(part.low)},
                    {"high", num(part.high)},
                    {"ground", part.ground},
                    {"translucent", part.translucent},
                    {"triangle_count", part.triangle_count},
                    {"chunks", chunks}};
    };
}

} // namespace cases
