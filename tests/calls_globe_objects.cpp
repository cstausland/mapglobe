// "calls" cases of GlobeObjects (wrappers as in the first version's case runner).

#include "case_runner.hpp"

#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_points.hpp>

#include <cstring>
#include <tuple>

namespace cases {

namespace ga = mapglobe::globe_atlas;
namespace ge = mapglobe::globe_editing;
namespace gl = mapglobe::globe_lines;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gpts = mapglobe::globe_points;

namespace {

json rgba_json(const mapglobe::globe_device::Rgba& c) {
    return json::array({num(c[0]), num(c[1]), num(c[2]), num(c[3])});
}

/// An atlas key as the Python tuple.
json key_json(const ga::AtlasKey& key) {
    if (key.kind == "symbol" || key.kind == "label") {
        return json::array({key.kind, key.name, num(key.size), rgba_json(key.colour),
                            rgba_json(key.outline), num(key.width)});
    }
    if (key.size > 0.0) {
        return json::array({key.kind, key.name, num(key.size)});
    }
    return json::array({key.kind, key.name});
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

const char* kind_name(go::PartKind kind) {
    return kind == go::PartKind::lines    ? "lines"
           : kind == go::PartKind::points ? "points"
                                          : "meshes";
}

/// What build_parts and editing_build give for one part, after kind and role.
json part_summary(const go::Part& part) {
    const auto& set = *part.set;
    json entry = json::array({set.chunks.size(), num(set.low), num(set.high), set.ground});
    if (part.kind == go::PartKind::lines) {
        const auto& lines = static_cast<const gl::LineSet&>(set);
        std::vector<double> table;
        for (const mapglobe::Vec3& p : lines.points) {
            table.insert(table.end(), {p.x, p.y, p.z});
        }
        entry.push_back(lines.segment_count);
        entry.push_back(lines.path);
        entry.push_back(table.empty() ? json(nullptr) : column_stats(table, 3));
    } else if (part.kind == go::PartKind::points) {
        const auto& points = static_cast<const gpts::PointSet&>(set);
        entry.push_back(points.count);
        entry.push_back(key_json(points.image_key));
        entry.push_back(json::array({num(points.anchor[0]), num(points.anchor[1])}));
        entry.push_back(json::array({num(points.offset[0]), num(points.offset[1])}));
    } else {
        const auto& mesh = static_cast<const gmesh::MeshPart&>(set);
        entry.push_back(mesh.triangle_count);
        entry.push_back(mesh.translucent);
        entry.push_back(mesh.lit);
        json chunks = json::array();
        for (std::size_t i = 0; i < mesh.chunks.size(); ++i) {
            chunks.push_back(mesh_vertex_columns(mesh.mesh_chunk(i).vertices));
        }
        entry.push_back(chunks);
    }
    return entry;
}

json joined(json head, const json& tail) {
    for (const json& v : tail) {
        head.push_back(v);
    }
    return head;
}

} // namespace

void register_globe_objects() {
    calls()["GlobeObjects.build_parts"] = [](const json& a) {
        json out = json::array();
        for (const go::Part& part : go::build_parts(make_item(a[0]), a[1].get<std::string>())) {
            out.push_back(joined(json::array({kind_name(part.kind), part.set->set_id.second}),
                                 part_summary(part)));
        }
        return out;
    };
    calls()["GlobeEditing.build"] = [](const json& a) {
        ge::Editing editing;
        std::vector<std::tuple<std::string, double, double, std::string>> handles;
        for (const json& h : a[0]) {
            handles.emplace_back(h[0].get<std::string>(), number(h[1]), number(h[2]),
                                 h[3].get<std::string>());
        }
        editing.set_handles(handles);
        editing.set_selected(a[1].get<std::string>());
        std::vector<ge::Guide> guides;
        for (const json& g : a[2]) {
            guides.emplace_back(numbers(g[0]), numbers(g[1]));
        }
        editing.set_guides(guides);
        if (!a[3].is_null()) {
            const json& r = a[3];
            editing.set_ruler(r[0].get<int>(), number(r[1]), number(r[2]), number(r[3]),
                              number(r[4]));
        }
        json out = json::array();
        for (const go::Part& part : editing.build()) {
            const std::string& role = part.set->set_id.second;
            out.push_back(joined(json::array({kind_name(part.kind), role.substr(0, role.find('/')),
                                              num(part.set->z - ge::ON_TOP)}),
                                 part_summary(part)));
        }
        return out;
    };
}

} // namespace cases
