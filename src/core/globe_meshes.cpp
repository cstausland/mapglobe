#include <mapglobe/core/globe_meshes.hpp>

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_drape.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace mapglobe::globe_meshes {

namespace gc = globe_chunks;
namespace gd = globe_device;

namespace {

/// The bytes of uint32 indices (little-endian on every target).
std::vector<std::uint8_t> index_bytes(const std::vector<std::uint32_t>& indices) {
    std::vector<std::uint8_t> out(indices.size() * sizeof(std::uint32_t));
    if (!out.empty()) {
        std::memcpy(out.data(), indices.data(), out.size());
    }
    return out;
}

/// A moved part's row: put_motion's view and eye, and the turn as a quaternion (56..59)
/// for mesh.vert's normals and its vectors from the eye (0 there: not turned).
void put_turn(gd::Row& row, const Mat3& view, Vec3 eye, const Motion& motion) {
    gc::put_motion(row, view, eye, motion);
    const Quaternion q = quaternion_of(motion.turn);
    row[56] = q.x;
    row[57] = q.y;
    row[58] = q.z;
    row[59] = q.w;
}

/// A measured part's cut, as its row has it (60..62), for the shadow pass.
std::optional<std::array<double, 3>> cut_of(const MeshPart& part) {
    if (!part.range || part.chunk_measures.empty()) {
        return std::nullopt;
    }
    gd::Row row{};
    put_cut(row, part);
    return std::array<double, 3>{row[60], row[61], row[62]};
}

} // namespace

std::vector<Vec3> vertex_normals(std::span<const Vec3> points,
                                 std::span<const Triangle> triangles) {
    std::vector<Vec3> normals(points.size(), Vec3{0.0, 0.0, 0.0});
    if (!triangles.empty()) {
        std::vector<Vec3> faces(triangles.size());
        for (std::size_t t = 0; t < triangles.size(); ++t) {
            const Vec3 a = points[triangles[t][0]];
            const Vec3 b = points[triangles[t][1]];
            const Vec3 c = points[triangles[t][2]];
            faces[t] = cross(b - a, c - a);
        }
        // As numpy's add.at: corner by corner, each in triangle order.
        for (int k = 0; k < 3; ++k) {
            for (std::size_t t = 0; t < triangles.size(); ++t) {
                normals[triangles[t][k]] = normals[triangles[t][k]] + faces[t];
            }
        }
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        double length = norm(normals[i]);
        if (length < 1e-12) {
            normals[i] = points[i] / std::max(norm(points[i]), 1.0);
            length = 1.0;
        }
        normals[i] = normals[i] / length;
    }
    return normals;
}

std::vector<Rgba8> rgba8(std::span<const gd::Rgba> colours, std::size_t count) {
    std::vector<Rgba8> out(count);
    for (std::size_t i = 0; i < count; ++i) {
        const gd::Rgba& c = colours.size() == 1 ? colours[0] : colours[i];
        for (int k = 0; k < 4; ++k) {
            // numpy's round: halves to even, as nearbyint in the default rounding mode.
            const double v = std::clamp(std::nearbyint(c[k] * 255.0), 0.0, 255.0);
            out[i][k] = static_cast<std::uint8_t>(v);
        }
    }
    return out;
}

Mesh wall_mesh(std::span<const Vec3> tops, std::span<const Vec3> bottoms,
               std::span<const std::int64_t> starts) {
    Mesh mesh;
    if (starts.empty()) {
        return mesh;
    }
    const auto count = static_cast<std::int64_t>(tops.size());
    std::vector<std::int64_t> first;
    for (std::size_t p = 0; p < starts.size(); ++p) {
        const std::int64_t end = p + 1 < starts.size() ? starts[p + 1] : count;
        for (std::int64_t i = starts[p]; i < end - 1; ++i) {
            first.push_back(i);
        }
    }
    mesh.points.assign(tops.begin(), tops.end());
    mesh.points.insert(mesh.points.end(), bottoms.begin(), bottoms.end());
    auto u = [](std::int64_t v) {
        return static_cast<std::uint32_t>(v);
    };
    for (std::int64_t i : first) {
        mesh.triangles.push_back({u(i), u(i + count), u(i + 1)});
    }
    for (std::int64_t i : first) {
        mesh.triangles.push_back({u(i + count), u(i + 1 + count), u(i + 1)});
    }
    return mesh;
}

MeshChunk::MeshChunk(std::span<const Vec3> points, std::span<const Vec3> normals,
                     std::span<const Rgba8> colours, std::span<const Triangle> triangles,
                     std::span<const float> measures)
    : gc::Chunk(points, {}, 0) {
    const gc::HighLow hl = gc::split_high_low(points);
    vertices.resize(points.size() * gd::MESH_VERTEX_BYTES);
    for (std::size_t i = 0; i < points.size(); ++i) {
        float floats[9];
        for (int k = 0; k < 3; ++k) {
            floats[k] = hl.high[i][k];
            floats[3 + k] = hl.low[i][k];
            floats[6 + k] = static_cast<float>(normals[i][k]);
        }
        std::uint8_t* at = vertices.data() + i * gd::MESH_VERTEX_BYTES;
        std::memcpy(at, floats, sizeof floats);
        std::memcpy(at + sizeof floats, colours[i].data(), 4);
        const float measure = measures.empty() ? 0.0f : measures[i];
        std::memcpy(at + sizeof floats + 4, &measure, 4);
    }
    indices.reserve(triangles.size() * 3);
    for (const Triangle& t : triangles) {
        indices.insert(indices.end(), t.begin(), t.end());
    }
    index_count = static_cast<int>(indices.size());
}

std::vector<Vec3> MeshChunk::positions() const {
    const std::size_t n = vertices.size() / gd::MESH_VERTEX_BYTES;
    std::vector<Vec3> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        float f[6];
        std::memcpy(f, vertices.data() + i * gd::MESH_VERTEX_BYTES, sizeof f);
        out[i] = {static_cast<double>(f[0]) + static_cast<double>(f[3]),
                  static_cast<double>(f[1]) + static_cast<double>(f[4]),
                  static_cast<double>(f[2]) + static_cast<double>(f[5])};
    }
    return out;
}

std::vector<float> MeshChunk::measures() const {
    const std::size_t n = vertices.size() / gd::MESH_VERTEX_BYTES;
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        std::memcpy(&out[i], vertices.data() + i * gd::MESH_VERTEX_BYTES + 40, 4);
    }
    return out;
}

MeshPart::MeshPart(gc::SetId id, std::span<const Vec3> points, std::span<const Triangle> triangles,
                   std::span<const gd::Rgba> colours, std::span<const double> heights, bool ground_,
                   bool lit_, std::span<const Vec3> normals, std::span<const double> measures)
    : gc::ChunkedSet(std::move(id)), lit(lit_), triangle_count(triangles.size()) {
    ground = ground_;
    if (!points.empty() && !triangles.empty()) {
        low = *std::min_element(heights.begin(), heights.end());
        high = *std::max_element(heights.begin(), heights.end());
        std::vector<Vec3> computed;
        if (normals.empty()) {
            computed = vertex_normals(points, triangles);
            normals = computed;
        }
        const std::vector<Rgba8> rgba = rgba8(colours, points.size());
        translucent = ground || std::any_of(rgba.begin(), rgba.end(),
                                            [](const Rgba8& c) { return c[3] < 255; });
        fill_colour = rgba[0];
        std::vector<float> relative;
        if (!measures.empty()) {
            const auto [lowest, highest] = std::minmax_element(measures.begin(), measures.end());
            measure_origin = 0.5 * (*lowest + *highest);
            for (const double m : measures) {
                relative.push_back(static_cast<float>(m - measure_origin));
            }
            chunk_measures.push_back({*lowest, *highest});
        }
        chunks.push_back(std::make_unique<MeshChunk>(points, normals, rgba, triangles, relative));
    } else {
        translucent = false;
    }
    finish();
}

const MeshChunk& MeshPart::mesh_chunk(std::size_t i) const {
    return static_cast<const MeshChunk&>(*chunks[i]);
}

MeshChunk& MeshPart::mesh_chunk(std::size_t i) {
    return static_cast<MeshChunk&>(*chunks[i]);
}

const globe_drape::GroundFill& MeshPart::ground_fill() const {
    if (!ground_fill_) {
        std::vector<Vec3> points;
        std::vector<Triangle> triangles;
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            const MeshChunk& chunk = mesh_chunk(i);
            const auto offset = static_cast<std::uint32_t>(points.size());
            const std::vector<Vec3> positions = chunk.positions();
            points.insert(points.end(), positions.begin(), positions.end());
            for (std::size_t k = 0; k + 2 < chunk.indices.size(); k += 3) {
                triangles.push_back({offset + chunk.indices[k], offset + chunk.indices[k + 1],
                                     offset + chunk.indices[k + 2]});
            }
        }
        ground_fill_ = std::make_shared<const globe_drape::GroundFill>(
            globe_drape::ground_fill(points, triangles));
    }
    return *ground_fill_;
}

void put_cut(gd::Row& row, const MeshPart& part) {
    if (!part.range || part.chunk_measures.empty()) {
        return;
    }
    const gc::MeasureRange range =
        gc::bounded(*part.range, part.chunk_measures[0][0], part.chunk_measures[0][1]);
    row[60] = range.from - part.measure_origin;
    row[61] = range.to - part.measure_origin;
    row[62] = 1.0;
}

void MeshSets::build_draws(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                           Vec3 eye, std::vector<gd::DepthSlice>& slices, double near_plane,
                           long long frame_no, int layer) {
    std::vector<gc::Culled> chosen;
    for (const gc::Culled& c : culled) {
        const auto* part = static_cast<const MeshPart*>(c.set);
        if (layer == LAYER_GROUND) {
            if (part->ground) {
                chosen.push_back(c);
            }
        } else if (!part->ground && part->translucent == (layer == LAYER_TRANSLUCENT)) {
            chosen.push_back(c);
        }
    }
    if (chosen.empty()) {
        return;
    }
    if (layer == LAYER_TRANSLUCENT) {
        // Farthest first, by the distance to each part's bounding sphere centre.
        std::stable_sort(chosen.begin(), chosen.end(),
                         [&](const gc::Culled& a, const gc::Culled& b) {
                             return -norm(a.set->centres[0] - eye) < -norm(b.set->centres[0] - eye);
                         });
    }
    const int pipeline = layer == LAYER_OPAQUE ? gd::PIPELINE_MESH : gd::PIPELINE_MESH_TRANSLUCENT;
    gd::Row common = common_row(camera, eye, near_plane);
    for (int j = 32; j < 36; ++j) {
        common[j] = 1.0;
    }
    for (const gc::Culled& c : chosen) {
        auto* part = static_cast<MeshPart*>(c.set);
        std::vector<gd::DrawCommand> draws;
        for (std::size_t i : c.index) {
            MeshChunk& chunk = part->mesh_chunk(i);
            if (chunk.vertex_buffer == 0) {
                chunk.vertex_buffer = device.create_buffer(gd::BUFFER_VERTEX, chunk.vertices);
                chunk.index_buffer =
                    device.create_buffer(gd::BUFFER_INDEX32, index_bytes(chunk.indices));
            }
            chunk.last_frame = frame_no;
            draws.push_back(
                {pipeline, chunk.vertex_buffer, chunk.index_buffer, chunk.index_count, 0, 0, 0});
            last_item_count += chunk.index_count / 3;
        }
        last_draw_count += static_cast<int>(draws.size());
        gd::Row row = common;
        if (part->motion) {
            put_turn(row, camera.view_rotation(), eye, *part->motion);
        }
        put_cut(row, *part);
        row[36] = part->lit ? 1.0 : 0.0;
        row[47] = part->ground ? 1.0 : 0.0;
        if (layer == LAYER_TRANSLUCENT && part->closed) {
            // A volume seen through: its far side first, then its near side
            for (const double side : {SIDE_FAR, SIDE_NEAR}) {
                row[37] = side;
                const std::vector<gd::Row> block(c.index.size(), row);
                add_to_slices(slices, *part, c.index, camera, eye, draws, block);
            }
            last_draw_count += static_cast<int>(draws.size());
            continue;
        }
        const std::vector<gd::Row> block(c.index.size(), row);
        add_to_slices(slices, *part, c.index, camera, eye, draws, block);
    }
}

std::vector<globe_shadows::Caster> MeshSets::shadow_casters() const {
    std::vector<globe_shadows::Caster> out;
    for (const gc::Culled& c : culled) {
        const auto* part = static_cast<const MeshPart*>(c.set);
        if (part->ground || part->translucent) {
            continue;
        }
        for (std::size_t i : c.index) {
            const MeshChunk& chunk = part->mesh_chunk(i);
            if (chunk.vertex_buffer == 0 || chunk.index_count == 0) {
                continue;
            }
            out.push_back({{gd::PIPELINE_MESH_SHADOW, chunk.vertex_buffer, chunk.index_buffer,
                            chunk.index_count, 0, 0, 0},
                           part->centres[i],
                           part->radii[i],
                           {},
                           part->motion,
                           cut_of(*part)});
        }
    }
    return out;
}

void MeshSets::build_drape_draws(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                                 Vec3 eye, std::vector<gd::DepthSlice>& slices,
                                 double near_plane, long long frame_no,
                                 globe_tiles::SurfaceTiles& surface) {
    std::vector<MeshPart*> chosen;
    for (gc::ChunkedSet* s : shown) {
        if (s->ground) {
            chosen.push_back(static_cast<MeshPart*>(s));
        }
    }
    if (chosen.empty() || surface.drawn.empty()) {
        return;
    }
    gd::Row common = common_row(camera, eye, near_plane);
    for (int j = 32; j < 36; ++j) {
        common[j] = 1.0;
    }
    common[47] = 1.0; // on the ground: pulled towards the eye
    const std::size_t n = surface.drawn.size();
    for (MeshPart* part : chosen) {
        const globe_drape::GroundFill& fill = part->ground_fill();
        if (fill.size() == 0) {
            continue;
        }
        std::vector<gd::DrawCommand> draws;
        std::vector<double> nearest;
        std::vector<double> farthest;
        // The skirts, apart: pulled only as far as they must be (fitted_pull)
        std::vector<gd::DrawCommand> skirt_draws;
        std::vector<double> skirt_nearest;
        std::vector<double> skirt_farthest;
        for (std::size_t i = 0; i < n; ++i) {
            globe_tiles::SurfaceTile& tile = *surface.drawn[i];
            if (!tile.grid) {
                continue;
            }
            globe_tiles::Drape* drape =
                surface.find_drape(device, tile, part->serial, [&](globe_tiles::Drape& d) {
                    const globe_drape::DrapedMesh made =
                        globe_drape::drape_fill(*tile.grid, fill);
                    if (made.triangles.empty()) {
                        return;
                    }
                    const std::vector<Rgba8> colours(made.points.size(), part->fill_colour);
                    const MeshChunk chunk(made.points, made.normals, colours, made.triangles);
                    d.buffer = device.create_buffer(gd::BUFFER_VERTEX, chunk.vertices);
                    d.index_buffer =
                        device.create_buffer(gd::BUFFER_INDEX32, index_bytes(chunk.indices));
                    d.count = chunk.index_count;
                    for (std::size_t side = 0; side < 4; ++side) {
                        for (const auto& t : made.skirts[side]) {
                            d.skirts[side].insert(d.skirts[side].end(), t.begin(), t.end());
                        }
                    }
                });
            if (drape == nullptr) {
                continue;
            }
            drape->last_frame = frame_no;
            if (drape->count == 0) {
                continue;
            }
            draws.push_back({gd::PIPELINE_MESH_TRANSLUCENT, drape->buffer, drape->index_buffer,
                             drape->count, 0, 0, 0});
            last_item_count += drape->count / 3;
            nearest.push_back(surface.drawn_nearest[i] * (1.0 - gc::DEPTH_PULL));
            farthest.push_back(surface.drawn_farthest[i]);
            // The skirts of the sides that may crack now
            const int sides = i < surface.drawn_cracks.size() ? surface.drawn_cracks[i] : 0;
            if (sides != drape->sides) {
                if (drape->skirt_buffer != 0) {
                    device.destroy_buffer(drape->skirt_buffer);
                    drape->skirt_buffer = 0;
                }
                std::vector<std::uint32_t> indices;
                for (std::size_t side = 0; side < 4; ++side) {
                    if ((sides >> side) & 1) {
                        indices.insert(indices.end(), drape->skirts[side].begin(),
                                       drape->skirts[side].end());
                    }
                }
                if (!indices.empty()) {
                    drape->skirt_buffer =
                        device.create_buffer(gd::BUFFER_INDEX32, index_bytes(indices));
                }
                drape->skirt_count = static_cast<int>(indices.size());
                drape->sides = sides;
            }
            if (drape->skirt_count > 0) {
                skirt_draws.push_back({gd::PIPELINE_MESH_TRANSLUCENT, drape->buffer,
                                       drape->skirt_buffer, drape->skirt_count, 0, 0, 0});
                last_item_count += drape->skirt_count / 3;
                skirt_nearest.push_back(surface.drawn_nearest[i] * (1.0 - gc::DEPTH_PULL));
                skirt_farthest.push_back(surface.drawn_farthest[i]);
            }
        }
        if (draws.empty()) {
            continue;
        }
        last_draw_count += static_cast<int>(draws.size() + skirt_draws.size());
        gd::Row row = common;
        row[36] = part->lit ? 1.0 : 0.0;
        add_ranged(slices, draws, std::vector<gd::Row>(draws.size(), row), nearest, farthest);
        add_ranged(slices, skirt_draws, std::vector<gd::Row>(skirt_draws.size(), row),
                   skirt_nearest, skirt_farthest, true);
    }
}

void MeshSets::release_retired(gd::RenderDevice& device) {
    for (auto& s : retired) {
        auto& part = static_cast<MeshPart&>(*s);
        for (std::size_t i = 0; i < part.chunks.size(); ++i) {
            MeshChunk& chunk = part.mesh_chunk(i);
            if (chunk.vertex_buffer != 0) {
                device.destroy_buffer(chunk.vertex_buffer);
                device.destroy_buffer(chunk.index_buffer);
                chunk.vertex_buffer = 0;
                chunk.index_buffer = 0;
            }
        }
    }
    retired.clear();
}

void MeshSets::gpu_lost() {
    std::vector<gc::ChunkedSet*> parts = all_sets();
    for (auto& s : retired) {
        parts.push_back(s.get());
    }
    for (gc::ChunkedSet* s : parts) {
        auto* part = static_cast<MeshPart*>(s);
        for (std::size_t i = 0; i < part->chunks.size(); ++i) {
            part->mesh_chunk(i).vertex_buffer = 0;
            part->mesh_chunk(i).index_buffer = 0;
        }
    }
    retired.clear();
}

} // namespace mapglobe::globe_meshes
