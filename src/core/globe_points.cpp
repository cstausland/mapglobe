#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_points.hpp>

#include <algorithm>
#include <utility>

namespace mapglobe::globe_points {

namespace ga = globe_atlas;
namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gm = globe_math;

ga::AtlasKey PointStyle::image_key(const std::string& symbol) const {
    return ga::symbol_key(symbol, size, colour, outline_colour, outline_width);
}

std::vector<Vec3> point_positions(std::span<const float> instances) {
    const std::size_t n = instances.size() / gd::POINT_INSTANCE_FLOATS;
    std::vector<Vec3> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float* row = instances.data() + i * gd::POINT_INSTANCE_FLOATS;
        out[i] = {static_cast<double>(row[0]) + static_cast<double>(row[3]),
                  static_cast<double>(row[1]) + static_cast<double>(row[4]),
                  static_cast<double>(row[2]) + static_cast<double>(row[5])};
    }
    return out;
}

PointSet::PointSet(gc::SetId id, std::span<const double> lons_, std::span<const double> lats_,
                   std::span<const double> heights_, ga::AtlasKey image_key_,
                   std::array<double, 2> anchor_, std::array<double, 2> offset_)
    : gc::ChunkedSet(std::move(id)), image_key(std::move(image_key_)), anchor(anchor_),
      offset(offset_), count(lons_.size()), lons(lons_.begin(), lons_.end()),
      lats(lats_.begin(), lats_.end()) {
    heights.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        heights[i] = heights_.size() == 1 ? heights_[0] : heights_[i];
    }
    if (count > 0) {
        low = *std::min_element(heights.begin(), heights.end());
        high = *std::max_element(heights.begin(), heights.end());
        ground = std::all_of(heights.begin(), heights.end(), [](double h) { return h == 0.0; });
        const std::vector<Vec3> points = gm::geodetic_to_ecef(lons, lats, heights);
        for (const std::vector<std::size_t>& index : gc::cell_groups(lons, lats, CHUNK_POINTS)) {
            std::vector<Vec3> chosen;
            chosen.reserve(index.size());
            for (std::size_t i : index) {
                chosen.push_back(points[i]);
            }
            const gc::HighLow hl = gc::split_high_low(chosen);
            std::vector<float> instances(index.size() * gd::POINT_INSTANCE_FLOATS);
            for (std::size_t k = 0; k < index.size(); ++k) {
                float* row = instances.data() + k * gd::POINT_INSTANCE_FLOATS;
                for (int j = 0; j < 3; ++j) {
                    row[j] = hl.high[k][j];
                    row[3 + j] = hl.low[k][j];
                }
            }
            auto chunk = std::make_unique<gc::Chunk>(chosen, std::move(instances),
                                                     static_cast<int>(index.size()));
            chunk->point_index = index;
            chunks.push_back(std::move(chunk));
        }
    }
    finish();
}

std::optional<Quad> PointSet::quad(double ratio) const {
    if (!image || image->state != ga::STATE_READY) {
        return std::nullopt;
    }
    const double w = image->width;
    const double h = image->height;
    const auto [ax, ay] = anchor;
    const auto [dx, dy] = offset;
    return Quad{w, h, (0.5 - ax) * w + dx * ratio, (ay - 0.5) * h - dy * ratio};
}

PointSets::PointSets(ga::Atlas& atlas_) : atlas(atlas_) {}

bool PointSets::follow_ground(gd::RenderDevice& device, const globe_tiles::SurfaceTiles& surface,
                              const globe_terrain::HeightStore& ground, std::size_t budget) {
    const bool terrain = ground.layer() != nullptr;
    // 45 degrees, and steeper as heights are exaggerated
    ground_rise = std::max(1.0, ground.exaggeration());
    bool more = false;
    for (gc::ChunkedSet* s : all_sets()) {
        if (!s->ground) {
            continue;
        }
        auto& point_set = static_cast<PointSet&>(*s);
        if (!terrain && !point_set.on_terrain) {
            continue;
        }
        const bool shown_now = std::find(shown.begin(), shown.end(), s) != shown.end();
        if (terrain && !shown_now) {
            continue; // placed when shown
        }
        point_set.ground_signatures.resize(point_set.chunks.size(), 0);
        const std::uint64_t wanted = terrain ? surface.drawn_signature : 0;
        bool changed = false;
        for (std::size_t c = 0; c < point_set.chunks.size(); ++c) {
            // 0: at the set's own heights
            if (point_set.ground_signatures[c] == wanted) {
                continue;
            }
            gc::Chunk& old = *point_set.chunks[c];
            if (terrain && budget == 0) {
                more = true;
                continue;
            }
            budget -= std::min(budget, static_cast<std::size_t>(old.count));
            std::vector<Vec3> placed;
            placed.reserve(old.point_index.size());
            for (const std::size_t i : old.point_index) {
                const double lon = point_set.lons[i];
                const double lat = point_set.lats[i];
                if (!terrain) {
                    placed.push_back(gm::geodetic_to_ecef_scalar(lon, lat, point_set.heights[i]));
                } else if (const auto g = surface.drawn_ground(lon, lat)) {
                    placed.push_back(g->point);
                } else {
                    placed.push_back(
                        gm::geodetic_to_ecef_scalar(lon, lat, ground.ground_height(lon, lat)));
                }
            }
            const gc::HighLow hl = gc::split_high_low(placed);
            std::vector<float> instances(placed.size() * gd::POINT_INSTANCE_FLOATS);
            for (std::size_t k = 0; k < placed.size(); ++k) {
                float* row = instances.data() + k * gd::POINT_INSTANCE_FLOATS;
                for (int j = 0; j < 3; ++j) {
                    row[j] = hl.high[k][j];
                    row[3 + j] = hl.low[k][j];
                }
            }
            auto chunk = std::make_unique<gc::Chunk>(placed, std::move(instances), old.count);
            chunk->point_index = std::move(old.point_index);
            chunk->last_frame = old.last_frame;
            if (old.buffer != 0) {
                device.destroy_buffer(old.buffer);
            }
            point_set.chunks[c] = std::move(chunk);
            point_set.ground_signatures[c] = wanted;
            changed = true;
        }
        if (changed) {
            point_set.finish();
        }
        point_set.on_terrain =
            std::any_of(point_set.ground_signatures.begin(), point_set.ground_signatures.end(),
                        [](std::uint64_t g) { return g != 0; });
    }
    return more;
}

void PointSets::add(std::shared_ptr<gc::ChunkedSet> chunk_set) {
    auto* point_set = static_cast<PointSet*>(chunk_set.get());
    gc::ChunkedSets::add(std::move(chunk_set));
    point_set->image = atlas.use(point_set->image_key);
}

void PointSets::remove(const gc::SetId& set_id) {
    for (const auto& s : sets) {
        if (s->set_id == set_id) {
            auto* point_set = static_cast<PointSet*>(s.get());
            atlas.release(point_set->image_key);
            point_set->image = nullptr;
        }
    }
    gc::ChunkedSets::remove(set_id);
}

bool PointSets::ready(PointSet& point_set) {
    point_set.image = atlas.find(point_set.image_key);
    return point_set.image && point_set.image->state == ga::STATE_READY;
}

void PointSets::build_draws(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                            Vec3 eye, std::vector<gd::DepthSlice>& slices, double near_plane,
                            long long frame_no) {
    if (culled.empty()) {
        return;
    }
    ensure_corners(device, CORNERS);
    const double ratio = camera.pixel_ratio;
    gd::Row common = common_row(camera, eye, near_plane);
    // The horizon test in billboard.vert needs |eye|^2 - 1 in the scaled space. For a
    // camera a few metres up that is a few millionths: it must be computed in float64.
    const Vec3 scaled = {eye.x / gm::WGS84_A, eye.y / gm::WGS84_A, eye.z / gm::WGS84_B};
    common[60] = scaled.x;
    common[61] = scaled.y;
    common[62] = scaled.z;
    common[63] = dot(scaled, scaled) - 1.0;
    for (const gc::Culled& c : culled) {
        auto* point_set = static_cast<PointSet*>(c.set);
        if (!ready(*point_set)) {
            continue;
        }
        const ga::AtlasImage& image = *point_set->image;
        std::vector<gd::DrawCommand> draws =
            chunk_draws(device, *point_set, c.index, gd::PIPELINE_BILLBOARD, frame_no);
        const int texture = atlas.texture_of(image);
        for (gd::DrawCommand& draw : draws) {
            draw.texture = texture;
        }
        const Quad q = *point_set->quad(ratio);
        const std::array<double, 4> uv = atlas.uv_rect(image);
        gd::Row row = common;
        if (point_set->motion) {
            // Moved without a turn (billboard.vert's horizon test takes its vectors as ECEF)
            gc::put_motion(row, camera.view_rotation(), eye, *point_set->motion);
        }
        for (int j = 0; j < 4; ++j) {
            row[36 + j] = uv[j];
        }
        row[47] = !point_set->ground ? 0.0 : point_set->on_terrain ? 1.0 + ground_rise : 1.0;
        row[56] = q.width;
        row[57] = q.height;
        row[58] = q.cx;
        row[59] = q.cy;
        const std::vector<gd::Row> block(c.index.size(), row);
        if (point_set->highlighted) {
            gd::Row halo_row = row;
            for (int j = 0; j < 4; ++j) {
                halo_row[32 + j] = gc::HALO_COLOUR[j];
            }
            const double grow = gc::HALO_WIDTH * ratio;
            halo_row[56] = q.width + grow;
            halo_row[57] = q.height + grow;
            const std::vector<gd::Row> halo(c.index.size(), halo_row);
            add_to_slices(slices, *point_set, c.index, camera, eye, draws, halo);
        }
        add_to_slices(slices, *point_set, c.index, camera, eye, draws, block);
    }
}

} // namespace mapglobe::globe_points
