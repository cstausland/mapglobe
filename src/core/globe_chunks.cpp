#include <mapglobe/core/globe_chunks.hpp>

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <numeric>

namespace mapglobe::globe_chunks {

namespace gm = globe_math;
namespace gd = globe_device;
namespace gdepth = globe_depth;

HighLow split_high_low(std::span<const Vec3> points) {
    HighLow out;
    out.high.resize(points.size());
    out.low.resize(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        for (int k = 0; k < 3; ++k) {
            const float h = static_cast<float>(points[i][k]);
            out.high[i][k] = h;
            out.low[i][k] = static_cast<float>(points[i][k] - static_cast<double>(h));
        }
    }
    return out;
}

std::array<float, 2> split_value(double value) {
    const float high = static_cast<float>(value);
    return {high, static_cast<float>(value - static_cast<double>(high))};
}

double fitted_pull(double farthest, double near_plane) {
    if (!(near_plane > 0.0) || !(farthest > 0.0)) {
        return DEPTH_PULL;
    }
    // At distance d a depth step spans DEPTH_STEP * d * d / near (twice that with half the
    // range): FITTED_STEPS of them, as a fraction of d
    const double pull = FITTED_STEPS * 2.0 * DEPTH_STEP * farthest / near_plane;
    return std::min(pull, DEPTH_PULL);
}

std::vector<std::vector<std::size_t>> cell_groups(std::span<const double> lons,
                                                  std::span<const double> lats,
                                                  std::size_t limit) {
    const std::size_t n = lons.size();
    std::vector<double> cell(n);
    for (std::size_t i = 0; i < n; ++i) {
        cell[i] = std::floor((lons[i] + 180.0) / CELL_DEGREES) * 1000.0 +
                  std::floor((lats[i] + 90.0) / CELL_DEGREES);
    }
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return cell[a] < cell[b]; });
    std::vector<std::vector<std::size_t>> pieces;
    std::size_t begin = 0;
    while (begin < n) {
        std::size_t end = begin + 1;
        while (end < n && cell[order[end]] == cell[order[begin]]) {
            ++end;
        }
        for (std::size_t at = begin; at < end; at += limit) {
            const std::size_t stop = std::min(end, at + limit);
            pieces.emplace_back(order.begin() + static_cast<std::ptrdiff_t>(at),
                                order.begin() + static_cast<std::ptrdiff_t>(stop));
        }
        begin = end;
    }
    return pieces;
}

Chunk::Chunk(std::span<const Vec3> points, std::vector<float> instances_, int count_)
    : instances(std::move(instances_)), count(count_) {
    Vec3 lo = points[0];
    Vec3 hi = points[0];
    for (const Vec3& p : points) {
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    centre = (lo + hi) * 0.5;
    cx = centre.x;
    cy = centre.y;
    cz = centre.z;
    double largest = 0.0;
    for (const Vec3& p : points) {
        largest = std::max(largest, norm(p - centre));
    }
    radius = largest + 1.0;
    horizon = gm::horizon_culling_point(points, centre);
}

ChunkedSet::ChunkedSet(SetId id) : set_id(std::move(id)) {
    static std::atomic<std::uint64_t> serials{0};
    serial = ++serials;
}

MeasureRange bounded(const MeasureRange& range, double lowest, double highest) {
    const double below = lowest - std::max(1.0, std::abs(lowest));
    const double above = highest + std::max(1.0, std::abs(highest));
    return {std::clamp(range.from, below, above), std::clamp(range.to, below, above)};
}

bool ChunkedSet::in_range(std::size_t chunk) const {
    if (!range || chunk >= chunk_measures.size()) {
        return true;
    }
    const std::array<double, 2>& m = chunk_measures[chunk];
    return range->from < range->to && m[1] > range->from && m[0] < range->to;
}

void ChunkedSet::finish() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    if (motion) {
        motion.reset();
        low = built_low_;
        high = built_high_;
    }
    centres.clear();
    radii.clear();
    horizons.clear();
    for (const auto& chunk : chunks) {
        centres.push_back(chunk->centre);
        radii.push_back(chunk->radius);
        horizons.push_back(chunk->horizon ? *chunk->horizon : Vec3{nan, nan, nan});
    }
}

void ChunkedSet::set_motion(const std::optional<Motion>& moved) {
    if (!motion) {
        built_centres_ = centres;
        built_horizons_ = horizons;
        built_low_ = low;
        built_high_ = high;
    }
    motion = moved;
    if (!motion) {
        centres = built_centres_;
        horizons = built_horizons_;
        low = built_low_;
        high = built_high_;
        return;
    }
    const double nan = std::numeric_limits<double>::quiet_NaN();
    low = std::numeric_limits<double>::infinity();
    high = -low;
    for (std::size_t i = 0; i < centres.size(); ++i) {
        const Vec3 c = motion->apply(built_centres_[i]);
        const double r = radii[i];
        centres[i] = c;
        // The horizon point of the cube round the sphere, which holds it
        std::array<Vec3, 8> corners;
        for (int k = 0; k < 8; ++k) {
            corners[static_cast<std::size_t>(k)] =
                c + Vec3{k & 1 ? r : -r, k & 2 ? r : -r, k & 4 ? r : -r};
        }
        const std::optional<Vec3> h = gm::horizon_culling_point(corners, c);
        horizons[i] = h ? *h : Vec3{nan, nan, nan};
        const double height = gm::ecef_to_geodetic_scalar(c.x, c.y, c.z).height;
        low = std::min(low, height - r);
        high = std::max(high, height + r);
    }
    if (centres.empty()) {
        low = high = 0.0;
    }
}

void ChunkedSet::place(std::vector<Vec3>& points) const {
    if (motion) {
        for (Vec3& p : points) {
            p = motion->apply(p);
        }
    }
}

void put_motion(gd::Row& row, const Mat3& view, Vec3 eye, const Motion& motion) {
    const Mat3 turned = view * motion.turn;
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            row[static_cast<std::size_t>(c * 4 + r)] = turned.m[r][c]; // column-major
        }
    }
    const Vec3 points[1] = {motion.back(eye)};
    const HighLow hl = split_high_low(points);
    for (int k = 0; k < 3; ++k) {
        row[static_cast<std::size_t>(48 + k)] = hl.high[0][static_cast<std::size_t>(k)];
        row[static_cast<std::size_t>(52 + k)] = hl.low[0][static_cast<std::size_t>(k)];
    }
}

void ChunkedSets::add(std::shared_ptr<ChunkedSet> chunk_set) {
    remove(chunk_set->set_id);
    sets.push_back(std::move(chunk_set));
}

void ChunkedSets::remove(const SetId& set_id) {
    std::vector<std::shared_ptr<ChunkedSet>> kept;
    for (auto& s : sets) {
        if (s->set_id == set_id) {
            retired.push_back(s);
        } else {
            kept.push_back(s);
        }
    }
    sets = std::move(kept);
}

ChunkedSet* ChunkedSets::find(const SetId& set_id) const {
    for (const auto& s : sets) {
        if (s->set_id == set_id) {
            return s.get();
        }
    }
    return nullptr;
}

std::vector<ChunkedSet*> ChunkedSets::all_sets() const {
    std::vector<ChunkedSet*> out;
    for (const auto& s : sets) {
        out.push_back(s.get());
    }
    return out;
}

void ChunkedSets::choose(const globe_camera::GlobeCamera&, double) {
    shown.clear();
    for (const auto& s : sets) {
        if (s->visible) {
            shown.push_back(s.get());
        }
    }
    std::stable_sort(shown.begin(), shown.end(),
                     [](const ChunkedSet* a, const ChunkedSet* b) { return a->z < b->z; });
}

double ChunkedSets::max_height() const {
    double top = 0.0;
    for (const ChunkedSet* s : shown) {
        if (!s->ground) {
            top = std::max(top, s->high);
        }
    }
    return top;
}

void ChunkedSets::cull(const globe_tiles::SelectionContext& ctx) {
    culled.clear();
    for (ChunkedSet* s : shown) {
        if (s->chunks.empty()) {
            continue;
        }
        const std::vector<bool> visible = ctx.visible_spheres(s->centres, s->radii, s->horizons);
        std::vector<std::size_t> index;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            if (visible[i] && s->in_range(i)) {
                index.push_back(i);
            }
        }
        if (!index.empty()) {
            culled.push_back({s, index});
        }
    }
}

std::vector<double> ChunkedSets::chunk_distances(const ChunkedSet& set,
                                                 const std::vector<std::size_t>& index, Vec3 eye,
                                                 double camera_height) const {
    const double gap = gdepth::height_gap(camera_height, set.low, set.high);
    std::vector<double> out;
    out.reserve(index.size());
    for (std::size_t i : index) {
        out.push_back(std::max(norm(set.centres[i] - eye) - set.radii[i], gap));
    }
    return out;
}

double ChunkedSets::nearest_distance(Vec3 eye, double camera_height) const {
    double nearest = std::numeric_limits<double>::infinity();
    for (const Culled& c : culled) {
        if (!c.set->ground) {
            for (double d : chunk_distances(*c.set, c.index, eye, camera_height)) {
                nearest = std::min(nearest, d);
            }
        }
    }
    return nearest;
}

void ChunkedSets::begin_draws(gd::RenderDevice& device) {
    release_retired(device);
    last_draw_count = 0;
    last_item_count = 0;
}

void ChunkedSets::ensure_corners(gd::RenderDevice& device, std::span<const float> corners) {
    if (corner_buffer == 0) {
        corner_buffer = device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(corners));
    }
}

std::vector<gd::DrawCommand> ChunkedSets::chunk_draws(gd::RenderDevice& device, ChunkedSet& set,
                                                     const std::vector<std::size_t>& index,
                                                     int pipeline, long long frame_no) {
    std::vector<gd::DrawCommand> draws;
    for (std::size_t i : index) {
        Chunk& chunk = *set.chunks[i];
        if (chunk.buffer == 0) {
            chunk.buffer = device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(chunk.instances));
        }
        chunk.last_frame = frame_no;
        draws.push_back({pipeline, corner_buffer, 0, 0, 0, chunk.buffer, chunk.count});
        last_item_count += chunk.count;
    }
    last_draw_count += static_cast<int>(draws.size());
    return draws;
}

gd::Row ChunkedSets::common_row(const globe_camera::GlobeCamera& camera, Vec3 eye,
                                double near_plane) const {
    const Mat3 rotation = camera.view_rotation();
    gd::Row row{};
    // model_view.T flattened: column-major
    Mat4 model_view = Mat4::identity();
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            model_view.m[i][j] = rotation.m[i][j];
        }
    }
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            row[c * 4 + r] = model_view.m[r][c];
        }
    }
    row[40] = DEPTH_PULL;
    row[41] = near_plane;
    const Vec3 centre = rotation * (-eye);
    row[44] = centre.x;
    row[45] = centre.y;
    row[46] = centre.z;
    const Vec3 points[1] = {eye};
    const HighLow hl = split_high_low(points);
    for (int k = 0; k < 3; ++k) {
        row[48 + k] = hl.high[0][k];
        row[52 + k] = hl.low[0][k];
    }
    return row;
}

void ChunkedSets::add_to_slices(std::vector<gd::DepthSlice>& slices, const ChunkedSet& set,
                                const std::vector<std::size_t>& index,
                                const globe_camera::GlobeCamera& camera, Vec3 eye,
                                const std::vector<gd::DrawCommand>& draws,
                                const std::vector<gd::Row>& block) const {
    const std::vector<double> distances = chunk_distances(set, index, eye, camera.height);
    std::vector<Vec3> centres;
    std::vector<double> radii;
    for (std::size_t i : index) {
        centres.push_back(set.centres[i]);
        radii.push_back(set.radii[i]);
    }
    gdepth::DepthRange range = gdepth::view_depths(centres, radii, eye, camera.view_rotation(),
                                                   distances, camera.cos_half_diagonal());
    for (double& v : range.nearest) {
        v = v * (1.0 - DEPTH_PULL); // the pull brings things nearer
    }
    add_ranged(slices, draws, block, range.nearest, range.farthest);
}

void ChunkedSets::add_ranged(std::vector<gd::DepthSlice>& slices,
                             const std::vector<gd::DrawCommand>& draws,
                             const std::vector<gd::Row>& block, std::span<const double> nearest,
                             std::span<const double> farthest, bool fitted) {
    for (gd::DepthSlice& slice : slices) {
        std::vector<gd::DrawCommand> kept_draws;
        std::vector<gd::Row> rows;
        for (std::size_t k = 0; k < draws.size(); ++k) {
            if (farthest[k] >= slice.near_plane && nearest[k] <= slice.far_plane) {
                gd::Row row = block[k];
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        row[16 + c * 4 + r] = slice.projection.m[r][c];
                    }
                }
                row[42] = slice.cut_near;
                row[43] = slice.cut_far;
                if (fitted) {
                    row[40] = fitted_pull(std::min(farthest[k], slice.far_plane), slice.near_plane);
                }
                kept_draws.push_back(draws[k]);
                rows.push_back(row);
            }
        }
        if (!kept_draws.empty()) {
            slice.add(kept_draws, rows);
        }
    }
}

void ChunkedSets::release_retired(gd::RenderDevice& device) {
    for (auto& s : retired) {
        for (auto& chunk : s->chunks) {
            if (chunk->buffer != 0) {
                device.destroy_buffer(chunk->buffer);
                chunk->buffer = 0;
            }
        }
    }
    retired.clear();
}

void ChunkedSets::gpu_lost() {
    for (ChunkedSet* s : all_sets()) {
        for (auto& chunk : s->chunks) {
            chunk->buffer = 0;
        }
    }
    for (auto& s : retired) {
        for (auto& chunk : s->chunks) {
            chunk->buffer = 0;
        }
    }
    retired.clear();
    corner_buffer = 0;
}

} // namespace mapglobe::globe_chunks
