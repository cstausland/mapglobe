// Measured lines (tracks): measures densified with the path and carried by the line rows as
// high and low parts; line.vert's cut, in float32, where a range starts and ends between
// points; cut_segments; a track and its wall cut in the scene without being built again
// (their rows, culling, picking, the shadow casters); what a 2D map draws of a track
// (map_outline); what is refused. Draped lines carry measures too: test_drape.cpp.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace gc = mapglobe::globe_chunks;
namespace gd = mapglobe::globe_device;
namespace gl = mapglobe::globe_lines;
namespace gm = mapglobe::globe_math;
namespace gmesh = mapglobe::globe_meshes;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
using mapglobe::Vec3;

constexpr double T0 = 1.7e9; // seconds since 1970: float32 steps of 128 s here
constexpr double INF = std::numeric_limits<double>::infinity();

class StillHost : public gd::Host {
public:
    double wall_time() override { return 1.7e9; }
    void request_redraw() override {}
};

/// A scene 3 km up over Lofoten, looking north.
void look_north(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gs::ViewState view;
    view.lon = 15.0;
    view.lat = 67.85;
    view.height = 3000.0;
    view.heading = 0.0;
    view.tilt = 60.0;
    scene.apply_view_state(view);
}

double joined(float high, float low) {
    return static_cast<double>(high) + static_cast<double>(low);
}

/// What line.vert makes of a segment's measures (its row from 14) and a row's range (from
/// 60), in float32 as it does: the part drawn, ta to tb, and whether its ends are inside.
struct ShaderCut {
    bool drawn = false;
    float ta = 0.0f;
    float tb = 1.0f;
    bool start_inside = false;
    bool end_inside = false;
};
ShaderCut shader_cut(const float* m, const double* range) {
    const auto f = [](double v) {
        return static_cast<float>(v);
    };
    const float start_from = (m[0] - f(range[0])) + (m[1] - f(range[1]));
    const float start_to = (f(range[2]) - m[0]) + (f(range[3]) - m[1]);
    const float end_from = (m[2] - f(range[0])) + (m[3] - f(range[1]));
    const float end_to = (f(range[2]) - m[2]) + (f(range[3]) - m[3]);
    const float span = (m[2] - m[0]) + (m[3] - m[1]);
    ShaderCut out;
    if (span > 0.0f) {
        out.ta = std::max(-start_from / span, 0.0f);
        out.tb = std::min(start_to / span, 1.0f);
    }
    out.drawn = !(end_from <= 0.0f || start_to <= 0.0f || out.tb <= out.ta);
    out.start_inside = start_from > 0.0f;
    out.end_inside = end_to > 0.0f;
    return out;
}

/// A track of four points 0.01 degrees apart, at T0 + 0, 10, 20.5 and 30 s.
gl::LineSet track_set() {
    const std::vector<double> lons = {15.0, 15.01, 15.02, 15.03};
    const std::vector<double> lats = {67.9, 67.9, 67.9, 67.9};
    const std::vector<std::int64_t> starts = {0};
    const std::vector<double> heights = {100.0};
    const std::vector<double> measures = {T0, T0 + 10.0, T0 + 20.5, T0 + 30.0};
    return gl::LineSet({"track", "", false}, lons, lats, starts, {}, heights, 0.1, "lonlat", {},
                       measures);
}

/// A line row's range as put_range puts it, for this range.
std::array<double, 4> range_row(gl::LineSet& set, double from, double to) {
    set.range = gc::MeasureRange{from, to};
    gd::Row row{};
    gl::put_range(row, set);
    CHECK(row[58] == 1.0);
    return {row[60], row[61], row[62], row[63]};
}

gc::ChunkedSet* part(gs::GlobeScene& scene, const std::string& object_id, const std::string& role) {
    for (auto& [kind, set] : scene.objects.at(object_id).parts) {
        if (set->set_id.second == role) {
            return set.get();
        }
    }
    return nullptr;
}

std::vector<float> row_of(const gd::Frame& frame, int pipeline, int buffer) {
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            const gd::DrawCommand& d = slice.draws[i];
            if (d.pipeline == pipeline &&
                (d.vertex_buffer == buffer || d.instance_buffer == buffer)) {
                const auto first = slice.draw_uniforms.begin() +
                                   static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
                return {first, first + gd::DRAW_UNIFORM_FLOATS};
            }
        }
    }
    return {};
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("measures: densified with the path; a line's rows carry them as high and low parts") {
    const std::vector<double> lons = {10.0, 10.5};
    const std::vector<double> lats = {60.0, 60.0};
    const std::vector<double> zero = {0.0};
    const std::vector<std::int64_t> starts = {0};
    const std::vector<double> measures = {100.0, 200.0};
    const gl::Densified d = gl::densify_path(lons, lats, zero, starts, 0.1, "lonlat", measures);
    REQUIRE(d.measures.size() == 6);
    for (std::size_t k = 0; k < 6; ++k) {
        CHECK(d.measures[k] == doctest::Approx(100.0 + 20.0 * static_cast<double>(k)));
    }
    CHECK(d.measures.back() == 200.0); // the line's own last, exactly
    CHECK(gl::densify_path(lons, lats, zero, starts, 0.1, "lonlat").measures.empty());

    gl::LineSet set = track_set();
    REQUIRE(set.point_measures.size() == 4);
    REQUIRE(set.chunks.size() == 1);
    CHECK(set.chunk_measures == std::vector<std::array<double, 2>>{{T0, T0 + 30.0}});
    const std::vector<float>& rows = set.chunks[0]->instances;
    REQUIRE(rows.size() == 5 * gd::LINE_INSTANCE_FLOATS); // blank, three segments, blank
    for (std::size_t k = 0; k < 3; ++k) {
        const float* row = rows.data() + (k + 1) * gd::LINE_INSTANCE_FLOATS;
        CHECK(std::abs(joined(row[14], row[15]) - set.point_measures[k]) < 1e-5);
        CHECK(std::abs(joined(row[16], row[17]) - set.point_measures[k + 1]) < 1e-5);
    }
    // The node between two segments: the same bits on both sides (line.vert's joins)
    CHECK(rows[2 * gd::LINE_INSTANCE_FLOATS - 2] == rows[2 * gd::LINE_INSTANCE_FLOATS + 14]);
    CHECK(rows[2 * gd::LINE_INSTANCE_FLOATS - 1] == rows[2 * gd::LINE_INSTANCE_FLOATS + 15]);
    // As picking reads them
    const gl::Segments seg = gl::segment_points(rows);
    CHECK(std::abs(seg.start_measures[2] - (T0 + 10.0)) < 1e-5);
    CHECK(std::abs(seg.end_measures[3] - (T0 + 30.0)) < 1e-5);

    // A line without measures: 0 for them, and no measure bounds
    const std::vector<double> heights = {100.0};
    const gl::LineSet plain({"plain", "", false}, lons, lats, starts, {}, heights);
    CHECK(plain.chunk_measures.empty());
    CHECK(plain.point_measures.empty());
    const std::vector<float>& plain_rows = plain.chunks[0]->instances;
    for (std::size_t r = gd::LINE_INSTANCE_FLOATS; r + gd::LINE_INSTANCE_FLOATS < plain_rows.size();
         r += gd::LINE_INSTANCE_FLOATS) {
        CHECK(std::all_of(plain_rows.begin() + static_cast<std::ptrdiff_t>(r + 14),
                          plain_rows.begin() + static_cast<std::ptrdiff_t>(r + 18),
                          [](float v) { return v == 0.0f; }));
    }
    gd::Row row{};
    gl::put_range(row, plain);
    CHECK(row[58] == 0.0);
}

TEST_CASE("lines: a line that several chunks draw is joined where they meet") {
    const auto at = [](const std::vector<float>& rows, std::size_t r) {
        return rows.data() + r * gd::LINE_INSTANCE_FLOATS;
    };
    const auto same = [](const float* a, const float* b) {
        return std::equal(a, a + 6, b);
    };
    const std::vector<double> heights = {1000.0};
    const std::vector<std::int64_t> starts = {0};
    // Out of a 10 degree cell and back: segments 0, 1, 3 and 4 in one chunk, 2 in another
    const std::vector<double> lons = {5.0, 9.0, 12.0, 9.0, 5.0, 3.0};
    const std::vector<double> lats = {61.0, 62.0, 63.0, 64.0, 65.0, 66.0};
    const gl::LineSet set({"l", "", false}, lons, lats, starts, {}, heights, 0.1, "straight");
    REQUIRE(set.chunks.size() == 2);
    const std::vector<float>& near = set.chunks[0]->instances;
    const std::vector<float>& far = set.chunks[1]->instances;
    // blank, 0, 1, (2), (2), 3, 4, blank; and (1), 2, (3)
    REQUIRE(near.size() == 8 * gd::LINE_INSTANCE_FLOATS);
    REQUIRE(far.size() == 3 * gd::LINE_INSTANCE_FLOATS);
    CHECK(set.chunks[0]->count == 6);
    CHECK(set.chunks[1]->count == 1);
    for (const std::size_t r : {0, 3, 4, 7}) {
        CHECK(at(near, r)[12] > 0.5e30f); // not drawn
    }
    CHECK(at(near, 0)[0] > 0.5e30f);
    CHECK(at(near, 7)[0] > 0.5e30f);
    CHECK(same(at(near, 2) + 6, at(near, 3))); // the points they share, bit by bit
    CHECK(same(at(near, 4) + 6, at(near, 5)));
    CHECK(same(at(far, 0), at(near, 2)));
    CHECK(same(at(far, 0) + 6, at(far, 1)));
    CHECK(same(at(far, 1) + 6, at(far, 2)));
    CHECK(same(at(far, 2) + 6, at(near, 5) + 6));
    CHECK(gl::segment_points(near).starts.size() == 6); // four and the blank ones

    // A line built whole, cut by its length only
    std::vector<double> many(gl::CHUNK_SEGMENTS + 2);
    for (std::size_t k = 0; k < many.size(); ++k) {
        many[k] = 5.0 + 1e-3 * static_cast<double>(k);
    }
    const std::vector<double> level(many.size(), 60.0);
    const gl::LineSet whole({"w", "", false}, many, level, starts, {}, heights, 0.1, "straight", {},
                            {}, true);
    REQUIRE(whole.chunks.size() == 2);
    const std::vector<float>& start = whole.chunks[0]->instances;
    const std::vector<float>& rest = whole.chunks[1]->instances;
    CHECK(same(at(start, gl::CHUNK_SEGMENTS), at(rest, 0)));
    CHECK(same(at(start, gl::CHUNK_SEGMENTS + 1), at(rest, 1)));

    // On the ground: as it always was
    const std::vector<double> zero = {0.0};
    const gl::LineSet flat({"g", "", false}, lons, lats, starts, {}, zero, 50.0);
    REQUIRE(flat.ground);
    REQUIRE(flat.chunks.size() == 2);
    CHECK(flat.chunks[0]->count == 4);
    CHECK(at(flat.chunks[1]->instances, 0)[0] > 0.5e30f);

    // A closed line's last point is its first
    const std::vector<double> ring_lons = {1.0, 3.0, 2.0, 1.0};
    const std::vector<double> ring_lats = {61.0, 61.0, 62.0, 61.0};
    const gl::LineSet ring({"r", "", false}, ring_lons, ring_lats, starts, {}, heights, 0.1,
                           "straight");
    const std::vector<float>& closed = ring.chunks[0]->instances;
    REQUIRE(closed.size() == 5 * gd::LINE_INSTANCE_FLOATS);
    CHECK(same(at(closed, 0), at(closed, 3)));
    CHECK(same(at(closed, 4), at(closed, 1)));
}

TEST_CASE("measures: line.vert's cut, in float32, where a range starts and ends between points") {
    gl::LineSet set = track_set();
    const float* rows = set.chunks[0]->instances.data();
    const auto segment = [&](std::size_t k) {
        return rows + (k + 1) * gd::LINE_INSTANCE_FLOATS + 14;
    };
    // Plain float32 could not tell these apart: 128 s steps
    CHECK(static_cast<float>(T0 + 5.25) == static_cast<float>(T0));

    // From 5.25 s to 27.125 s: in the first segment and in the last
    std::array<double, 4> range = range_row(set, T0 + 5.25, T0 + 27.125);
    const ShaderCut first = shader_cut(segment(0), range.data());
    const ShaderCut middle = shader_cut(segment(1), range.data());
    const ShaderCut last = shader_cut(segment(2), range.data());
    CHECK(first.drawn);
    CHECK(middle.drawn);
    CHECK(last.drawn);
    // 1e-5 of a segment: 4 mm of these 420 m
    CHECK(std::abs(first.ta - 0.525) < 1e-5);
    CHECK(first.tb == 1.0f);
    CHECK_FALSE(first.start_inside); // square there, not joined
    CHECK(first.end_inside);
    CHECK(middle.ta == 0.0f);
    CHECK(middle.tb == 1.0f);
    CHECK(middle.start_inside);
    CHECK(middle.end_inside);
    CHECK(last.ta == 0.0f);
    CHECK(std::abs(last.tb - (27.125 - 20.5) / 9.5) < 1e-5);
    CHECK(last.start_inside);
    CHECK_FALSE(last.end_inside);
    // As cut_segments cuts them, for picking
    gl::Segments seg = gl::segment_points(set.chunks[0]->instances);
    gl::cut_segments(seg, *set.range);
    REQUIRE(seg.starts.size() == 3); // the blank rows left out too
    const Vec3 a = set.points[0];
    const Vec3 b = set.points[1];
    CHECK(norm(seg.starts[0] - (a + (b - a) * 0.525)) < 0.01);
    CHECK(norm(seg.ends[0] - b) < 0.01);
    CHECK(std::abs(seg.end_measures[2] - (T0 + 27.125)) < 1e-5);

    // Up to a point: the segment after it is not drawn, and the one before ends square
    range = range_row(set, T0 + 1.0, T0 + 20.5);
    CHECK(shader_cut(segment(1), range.data()).drawn);
    CHECK_FALSE(shader_cut(segment(1), range.data()).end_inside);
    CHECK_FALSE(shader_cut(segment(2), range.data()).drawn);
    // A range of no length, beyond the measures, or the wrong way round: nothing
    range = range_row(set, T0 + 15.0, T0 + 15.0);
    CHECK_FALSE(shader_cut(segment(1), range.data()).drawn);
    range = range_row(set, T0 + 40.0, T0 + 50.0);
    for (std::size_t k = 0; k < 3; ++k) {
        CHECK_FALSE(shader_cut(segment(k), range.data()).drawn);
    }
    CHECK_FALSE(set.in_range(0)); // culled
    set.range = gc::MeasureRange{T0 + 20.0, T0 + 10.0};
    CHECK_FALSE(set.in_range(0));
    // All of it (open ends): every segment whole, joined at every node
    range = range_row(set, -INF, INF);
    CHECK(std::isfinite(range[0]));
    CHECK(std::isfinite(range[2]));
    for (std::size_t k = 0; k < 3; ++k) {
        const ShaderCut all = shader_cut(segment(k), range.data());
        CHECK(all.drawn);
        CHECK(all.ta == 0.0f);
        CHECK(all.tb == 1.0f);
        CHECK(all.start_inside);
        CHECK(all.end_inside);
    }
    CHECK(set.in_range(0));
}

TEST_CASE("measures: a 2D map draws the part shown, cut where the globe cuts it") {
    // Four points, 100 to 400 m up, at 0, 10, 20 and 30 s
    go::ShapeItem track;
    track.rings = {
        {{15.0, 67.9, 100.0}, {15.1, 67.9, 200.0}, {15.2, 67.95, 300.0}, {15.3, 67.95, 400.0}}};
    track.interpolation = "lonlat";
    track.measures = {0.0, 10.0, 20.0, 30.0};
    go::validate(track);
    const go::Ring& ring = track.rings[0];
    const auto outline = [&](double from, double to) {
        go::ShapeItem shown = track;
        shown.shown = {from, to};
        return go::map_outline(shown);
    };
    const auto same = [](const go::GeoPoint& p, const go::GeoPoint& q) {
        return std::abs(p[0] - q[0]) < 1e-12 && std::abs(p[1] - q[1]) < 1e-12 &&
               std::abs(p[2] - q[2]) < 1e-9;
    };
    // All of it by default, as given
    CHECK(go::map_outline(track) == track.rings);
    CHECK(outline(-INF, INF) == track.rings);
    CHECK(outline(0.0, 30.0) == track.rings);
    // Cut between points: on the path, the heights linear in between; the points between
    // as they are
    std::vector<go::Ring> part = outline(5.0, 25.0);
    REQUIRE(part.size() == 1);
    REQUIRE(part[0].size() == 4);
    CHECK(same(part[0][0], {15.05, 67.9, 150.0}));
    CHECK(part[0][1] == ring[1]);
    CHECK(part[0][2] == ring[2]);
    CHECK(same(part[0][3], {15.25, 67.95, 350.0}));
    // From and to points: those, exactly
    CHECK(outline(10.0, 20.0) == std::vector<go::Ring>{{ring[1], ring[2]}});
    // Open at one end
    part = outline(-INF, 5.0);
    REQUIRE(part.size() == 1);
    REQUIRE(part[0].size() == 2);
    CHECK(part[0][0] == ring[0]);
    CHECK(same(part[0][1], {15.05, 67.9, 150.0}));
    part = outline(27.5, INF);
    REQUIRE(part.size() == 1);
    REQUIRE(part[0].size() == 2);
    CHECK(same(part[0][0], {15.275, 67.95, 375.0}));
    CHECK(part[0][1] == ring[3]);
    // Nothing: beyond the measures, up to the first, of no length, the wrong way round
    CHECK(outline(40.0, 50.0).empty());
    CHECK(outline(-10.0, 0.0).empty());
    CHECK(outline(12.0, 12.0).empty());
    CHECK(outline(20.0, 10.0).empty());
    // A shape without measures: as given, whatever its range
    go::ShapeItem plain = track;
    plain.measures.clear();
    plain.shown = {5.0, 25.0};
    CHECK(go::map_outline(plain) == plain.rings);
    // Two lines: each its own part, or none
    go::ShapeItem two = track;
    two.rings.push_back({{16.0, 68.0, 0.0}, {16.1, 68.0, 0.0}});
    two.measures.insert(two.measures.end(), {100.0, 110.0});
    go::validate(two);
    two.shown = {25.0, 105.0};
    part = go::map_outline(two);
    REQUIRE(part.size() == 2);
    CHECK(part[0].size() == 2);
    CHECK(part[0][1] == ring[3]);
    CHECK(same(part[1][0], {16.0, 68.0, 0.0}));
    CHECK(same(part[1][1], {16.05, 68.0, 0.0}));
    two.shown = {0.0, 30.0};
    CHECK(go::map_outline(two) == track.rings);
    // A stop (two points at one time) where the range starts: from its second point, as
    // line.vert draws it
    go::ShapeItem stop = track;
    stop.measures = {0.0, 10.0, 10.0, 30.0};
    stop.shown = {10.0, 20.0};
    part = go::map_outline(stop);
    REQUIRE(part.size() == 1);
    REQUIRE(part[0].size() == 2);
    CHECK(part[0][0] == ring[2]);
    CHECK(same(part[0][1], {15.25, 67.95, 350.0}));

    // Along a geodesic: there, at the distance along it, and where the globe's line is cut
    // (within the chords it draws between its densified points, lifted by their sag)
    const std::vector<double> lons = {15.0, 16.0};
    const std::vector<double> lats = {67.9, 68.3};
    const std::vector<double> heights = {100.0};
    const std::vector<std::int64_t> starts = {0};
    const std::vector<double> times = {T0, T0 + 100.0};
    go::ShapeItem geodesic;
    geodesic.rings = {{{lons[0], lats[0], 100.0}, {lons[1], lats[1], 100.0}}};
    geodesic.measures = times;
    geodesic.shown = {T0 + 37.0, INF};
    part = go::map_outline(geodesic);
    REQUIRE(part.size() == 1);
    REQUIRE(part[0].size() == 2);
    const go::GeoPoint cut = part[0][0];
    const gl::GeodesicInverse whole = gl::wgs84_inverse(lons[0], lats[0], lons[1], lats[1]);
    const gl::GeodesicInverse to_cut = gl::wgs84_inverse(lons[0], lats[0], cut[0], cut[1]);
    CHECK(std::abs(to_cut.distance - 0.37 * whole.distance) < 1e-6);
    CHECK(std::abs(to_cut.azimuth - whole.azimuth) < 1e-9);
    CHECK(part[0][1] == geodesic.rings[0][1]);
    gl::LineSet set({"geodesic", "", false}, lons, lats, starts, {}, heights, 0.1, "geodesic", {},
                    times);
    const std::vector<float>& rows = set.chunks[0]->instances; // without its blank rows
    gl::Segments seg = gl::segment_points(std::span<const float>(rows).subspan(
        gd::LINE_INSTANCE_FLOATS, rows.size() - 2 * gd::LINE_INSTANCE_FLOATS));
    gl::cut_segments(seg, {T0 + 37.0, INF});
    REQUIRE_FALSE(seg.starts.empty());
    CHECK(std::abs(seg.start_measures[0] - (T0 + 37.0)) < 1e-4);
    CHECK(norm(seg.starts[0] - gm::geodetic_point(cut[0], cut[1], cut[2])) < 5.0);
    // A rhumb line: its longitude and Mercator y linear
    go::ShapeItem rhumb = geodesic;
    rhumb.interpolation = "rhumb";
    const go::GeoPoint r = go::map_outline(rhumb)[0][0];
    CHECK(std::abs(r[0] - 15.37) < 1e-12);
    const double ya = gl::mercator_y(lats[0]);
    CHECK(std::abs(gl::mercator_y(r[1]) - (ya + 0.37 * (gl::mercator_y(lats[1]) - ya))) < 1e-12);
    // A straight line: on the chord, below the parallel's latitude
    go::ShapeItem chord;
    chord.rings = {{{0.0, 60.0, 1000.0}, {40.0, 60.0, 3000.0}}};
    chord.interpolation = "straight";
    chord.measures = {0.0, 1.0};
    chord.shown = {0.5, INF};
    const go::GeoPoint c = go::map_outline(chord)[0][0];
    const gm::Geodetic middle = gm::point_to_geodetic(
        (gm::geodetic_point(0.0, 60.0, 1000.0) + gm::geodetic_point(40.0, 60.0, 3000.0)) * 0.5);
    CHECK(std::abs(c[0] - middle.lon) < 1e-9);
    CHECK(std::abs(c[1] - middle.lat) < 1e-9);
    CHECK(c[1] > 61.0);    // the great circle's, not lonlat's 60
    CHECK(c[2] == 2000.0); // as given, linear
}

TEST_CASE("measures: a track and its wall cut in the scene, not built again") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    gd::RecordingDevice device;
    go::ShapeItem track;
    track.rings = {{{14.98, 67.88, 200.0},
                    {15.0, 67.885, 200.0},
                    {15.02, 67.89, 200.0},
                    {15.04, 67.895, 200.0}}};
    track.altitude_mode = "ellipsoid";
    track.width = 4.0;
    track.extrude = true;
    track.wall_colour = "#ff808080"; // opaque: it casts shadows
    track.measures = {T0, T0 + 60.0, T0 + 120.0, T0 + 180.0};
    scene.add_object(track, "t");
    go::ShapeItem plain = track;
    plain.measures.clear();
    plain.extrude = false;
    for (auto& p : plain.rings[0]) {
        p[1] -= 0.01;
    }
    scene.add_object(plain, "plain");
    scene.render(device);
    gd::Frame frame = scene.render(device);
    auto* line = static_cast<gl::LineSet*>(part(scene, "t", "line"));
    auto* wall = static_cast<gmesh::MeshPart*>(part(scene, "t", "wall"));
    REQUIRE(line != nullptr);
    REQUIRE(wall != nullptr);
    REQUIRE(line->range);
    REQUIRE(wall->range);
    // All of it shown at first; the plain line not cut at all
    std::vector<float> line_row = row_of(frame, gd::PIPELINE_LINE, line->chunks[0]->buffer);
    REQUIRE(!line_row.empty());
    CHECK(line_row[58] == 1.0f);
    const auto* plain_line = static_cast<gl::LineSet*>(part(scene, "plain", "line"));
    const std::vector<float> plain_row =
        row_of(frame, gd::PIPELINE_LINE, plain_line->chunks[0]->buffer);
    REQUIRE(!plain_row.empty());
    CHECK(plain_row[58] == 0.0f);
    CHECK(plain_row[60] == 0.0f);
    // The wall's measures, from its origin (the middle), at its top and its foot
    CHECK(wall->measure_origin == T0 + 90.0);
    const std::vector<float> wall_measures = wall->mesh_chunk(0).measures();
    REQUIRE(wall_measures.size() == 8);
    CHECK(wall_measures ==
          std::vector<float>{-90.0f, -30.0f, 30.0f, 90.0f, -90.0f, -30.0f, 30.0f, 90.0f});
    const std::uint64_t serials[2] = {line->serial, wall->serial};
    const int handles = device.next_handle;

    // From 30 s to 150 s: the same parts, nothing uploaded, the rows cut there
    scene.set_object_range("t", T0 + 30.0, T0 + 150.0);
    frame = scene.render(device);
    CHECK(part(scene, "t", "line") == line);
    CHECK(part(scene, "t", "wall") == wall);
    CHECK(line->serial == serials[0]);
    CHECK(wall->serial == serials[1]);
    CHECK(device.next_handle == handles);
    const auto& item = std::get<go::ShapeItem>(scene.objects.at("t").item);
    CHECK(item.shown == std::array<double, 2>{T0 + 30.0, T0 + 150.0});
    line_row = row_of(frame, gd::PIPELINE_LINE, line->chunks[0]->buffer);
    REQUIRE(!line_row.empty());
    CHECK(line_row[58] == 1.0f);
    CHECK(std::abs(joined(line_row[60], line_row[61]) - (T0 + 30.0)) < 1e-5);
    CHECK(std::abs(joined(line_row[62], line_row[63]) - (T0 + 150.0)) < 1e-5);
    const std::vector<float> wall_row =
        row_of(frame, gd::PIPELINE_MESH, wall->mesh_chunk(0).vertex_buffer);
    REQUIRE(!wall_row.empty());
    CHECK(wall_row[60] == -60.0f);
    CHECK(wall_row[61] == 60.0f);
    CHECK(wall_row[62] == 1.0f);
    // Its shadows cut too
    bool cut = false;
    for (const auto& caster : scene.meshes.shadow_casters()) {
        if (caster.draw.vertex_buffer == wall->mesh_chunk(0).vertex_buffer) {
            cut = caster.cut.has_value() && (*caster.cut)[0] == -60.0 && (*caster.cut)[2] == 1.0;
        }
    }
    CHECK(cut);

    // Picked where it is drawn: on the line and the wall in the range, not outside it
    const auto pixel_at = [&](std::size_t segment, double f, double down) {
        const Vec3 a = line->points[segment];
        const Vec3 b = line->points[segment + 1];
        const Vec3 p = a + (b - a) * f;
        const gm::Geodetic g = gm::point_to_geodetic(p);
        const auto s = scene.camera.project(gm::geodetic_point(g.lon, g.lat, g.height - down));
        REQUIRE(s.in_front);
        REQUIRE(s.x > 0.0);
        REQUIRE(s.x < 800.0);
        REQUIRE(s.y > 0.0);
        REQUIRE(s.y < 600.0);
        return s;
    };
    const auto inside = pixel_at(1, 0.5, 0.0);  // 90 s
    const auto before = pixel_at(0, 0.25, 0.0); // 15 s
    const auto after = pixel_at(2, 0.75, 0.0);  // 165 s
    CHECK(scene.object_at(inside.x, inside.y).first == "t");
    CHECK(scene.object_at(before.x, before.y).first.empty());
    CHECK(scene.object_at(after.x, after.y).first.empty());
    const auto wall_inside = pixel_at(1, 0.5, 100.0);
    const auto wall_before = pixel_at(0, 0.25, 100.0);
    CHECK(scene.object_at(wall_inside.x, wall_inside.y).first == "t");
    CHECK(scene.object_at(wall_before.x, wall_before.y).first.empty());

    // Beyond its measures: culled, no draw
    scene.set_object_range("t", T0 + 200.0, T0 + 300.0);
    frame = scene.render(device);
    CHECK(row_of(frame, gd::PIPELINE_LINE, line->chunks[0]->buffer).empty());
    CHECK(row_of(frame, gd::PIPELINE_MESH, wall->mesh_chunk(0).vertex_buffer).empty());
    CHECK(scene.object_at(inside.x, inside.y).first.empty());

    // Made again (as when better heights arrive), it keeps its range
    scene.set_object_range("t", T0 + 30.0, T0 + 150.0);
    scene.add_object(scene.objects.at("t").item, "t");
    auto* rebuilt = static_cast<gl::LineSet*>(part(scene, "t", "line"));
    REQUIRE(rebuilt != line);
    REQUIRE(rebuilt->range);
    CHECK(rebuilt->range->from == T0 + 30.0);
    CHECK(part(scene, "t", "wall")->range->to == T0 + 150.0);
}

TEST_CASE("measures: what is refused, and none changes when one is") {
    go::ShapeItem shape;
    shape.rings = {{{15.0, 67.9, 0.0}, {15.1, 67.9, 0.0}}, {{15.2, 67.9, 0.0}, {15.3, 67.9, 0.0}}};
    shape.measures = {10.0, 20.0, 5.0, 6.0}; // each ring rising on its own
    CHECK(error_of([&] { go::validate(shape); }).empty());

    const auto refused = [&](const std::function<void(go::ShapeItem&)>& change) {
        go::ShapeItem s = shape;
        change(s);
        return error_of([&] { go::validate(s); });
    };
    const std::string open_only = "measures are for open lines: not a closed shape or a corridor";
    CHECK(refused([](go::ShapeItem& s) { s.closed = true; }) == open_only);
    CHECK(refused([](go::ShapeItem& s) { s.corridor_width = 100.0; }) == open_only);
    CHECK(refused([](go::ShapeItem& s) { s.measures.pop_back(); }) ==
          "measures need one value for each point");
    const std::string rising =
        "measures must be numbers (at most 1e30 in size), rising along each line";
    CHECK(refused([](go::ShapeItem& s) { s.measures[1] = 9.0; }) == rising);
    CHECK(refused([](go::ShapeItem& s) { s.measures[0] = std::nan(""); }) == rising);
    CHECK(refused([](go::ShapeItem& s) { s.measures[3] = 2e30; }) == rising);
    CHECK(refused([](go::ShapeItem& s) { s.measures[3] = INF; }) == rising);
    CHECK(refused([](go::ShapeItem& s) { s.shown[1] = std::nan(""); }) ==
          "shown must be two numbers, from and to");
    CHECK(refused([](go::ShapeItem& s) { s.shown = {INF, -INF}; }).empty()); // nothing shown

    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    scene.add_object(shape, "t");
    go::ShapeItem plain = shape;
    plain.measures.clear();
    scene.add_object(plain, "plain");
    go::SphereItem sphere;
    sphere.lon = 15.0;
    sphere.lat = 67.9;
    scene.add_object(sphere, "s");
    const std::string no_measures = "only a shape with measures has a range shown";
    CHECK(error_of([&] { scene.set_object_range("plain", 0.0, 1.0); }) == no_measures);
    CHECK(error_of([&] { scene.set_object_range("s", 0.0, 1.0); }) == no_measures);
    CHECK(error_of([&] { scene.set_object_range("x", 0.0, 1.0); }) == "there is no object x");
    CHECK(error_of([&] { scene.set_object_range("t", std::nan(""), 1.0); }) ==
          "shown must be two numbers, from and to");
    const std::vector<std::string> ids = {"t", "plain"};
    const std::vector<double> froms = {12.0, 0.0};
    const std::vector<double> tos = {18.0, 1.0};
    const std::vector<double> one = {1.0};
    CHECK(error_of([&] { scene.set_object_ranges(ids, froms, one); }) ==
          "set_object_ranges needs one range for each object");
    CHECK(error_of([&] { scene.set_object_ranges(ids, froms, tos); }) == no_measures);
    const auto& item = std::get<go::ShapeItem>(scene.objects.at("t").item);
    CHECK(item.shown[0] == -INF); // unchanged
    CHECK(part(scene, "t", "line")->range->from == -INF);
    scene.set_object_ranges(std::vector<std::string>{"t"}, std::vector<double>{12.0},
                            std::vector<double>{18.0});
    CHECK(std::get<go::ShapeItem>(scene.objects.at("t").item).shown[0] == 12.0);
    CHECK(part(scene, "t", "line")->range->to == 18.0);
}
