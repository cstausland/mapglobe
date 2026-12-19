// Moving meshes and lines, segments and points: a shape or a mesh moved as a whole by its
// transform (an orbit turned about the Earth's axis drawn there without being built again,
// its bounds, picking and shadows following, built again with it, a 2D map's outline moved
// too); what is refused; a hundred orbits turned at each tick; segments with a colour each,
// given again at each tick; a point set's points given anew.

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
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
namespace gpts = mapglobe::globe_points;
namespace gs = mapglobe::globe_scene;
using mapglobe::Mat3;
using mapglobe::Quaternion;
using mapglobe::Vec3;

constexpr double DEG = std::numbers::pi / 180.0;

class StillHost : public gd::Host {
public:
    double wall_time() override { return 1.7e9; }
    void request_redraw() override {}
};

/// The Earth seen from 30,000 km over 0, 0.
void look_from_far(gs::GlobeScene& scene) {
    scene.resize(800, 600, 1.0);
    scene.set_layers({});
    gs::ViewState view;
    view.lon = 0.0;
    view.lat = 0.0;
    view.height = 3.0e7;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
}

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

/// A turn about the Earth's axis.
Mat3 about_z(double degrees) {
    const double c = std::cos(degrees * DEG);
    const double s = std::sin(degrees * DEG);
    return Mat3::rows({c, -s, 0.0}, {s, c, 0.0}, {0.0, 0.0, 1.0});
}

/// A turn about an axis of length 1 (Rodrigues).
Mat3 about(Vec3 axis, double degrees) {
    const double c = std::cos(degrees * DEG);
    const double s = std::sin(degrees * DEG);
    const double t = 1.0 - c;
    const auto [x, y, z] = std::array<double, 3>{axis.x, axis.y, axis.z};
    return Mat3::rows({t * x * x + c, t * x * y - s * z, t * x * z + s * y},
                      {t * x * y + s * z, t * y * y + c, t * y * z - s * x},
                      {t * x * z - s * y, t * y * z + s * x, t * z * z + c});
}

/// An orbit: a circle `radius` metres from the Earth's centre, tilted `inclination` degrees
/// from the equator, its ascending node at longitude `node`, as a closed line in the air.
go::ShapeItem orbit(double radius, double inclination, double node, int count) {
    go::ShapeItem shape;
    go::Ring ring;
    for (int k = 0; k < count; ++k) {
        const double u = 2.0 * std::numbers::pi * k / count;
        const Vec3 in_plane = {std::cos(u), std::sin(u) * std::cos(inclination * DEG),
                               std::sin(u) * std::sin(inclination * DEG)};
        const gm::Geodetic g = gm::point_to_geodetic(about_z(node) * in_plane * radius);
        ring.push_back({g.lon, g.lat, g.height});
    }
    shape.rings = {ring};
    shape.closed = true;
    shape.interpolation = "straight";
    shape.altitude_mode = "ellipsoid";
    shape.colour = "#ffff00";
    shape.width = 1.5;
    return shape;
}

/// An object's part with this role.
gc::ChunkedSet* part(gs::GlobeScene& scene, const std::string& object_id, const std::string& role) {
    for (auto& [kind, set] : scene.objects.at(object_id).parts) {
        if (set->set_id.second == role) {
            return set.get();
        }
    }
    return nullptr;
}

/// The row of the screen pass's first draw of a pipeline from this vertex or instance
/// buffer (empty for none).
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

/// Where a row draws a point as built, in view space: its view (0..15, column by column)
/// times the point less its eye (48..55), as the shaders do.
Vec3 drawn_at(const std::vector<float>& row, Vec3 p) {
    const Vec3 eye = {static_cast<double>(row[48]) + static_cast<double>(row[52]),
                      static_cast<double>(row[49]) + static_cast<double>(row[53]),
                      static_cast<double>(row[50]) + static_cast<double>(row[54])};
    const Vec3 d = p - eye;
    return {row[0] * d.x + row[4] * d.y + row[8] * d.z, row[1] * d.x + row[5] * d.y + row[9] * d.z,
            row[2] * d.x + row[6] * d.y + row[10] * d.z};
}

/// A vector turned by a quaternion, as mesh.vert turns it.
Vec3 turned(const Quaternion& q, Vec3 v) {
    const Vec3 u = {q.x, q.y, q.z};
    return v + 2.0 * cross(u, cross(u, v) + q.w * v);
}

/// The fewest pixels between where a point is drawn and where any of the points are.
double pixels_apart(const gs::GlobeScene& scene, Vec3 point, const std::vector<Vec3>& points) {
    const auto at = scene.camera.project(point);
    double gap = std::numeric_limits<double>::infinity();
    for (const Vec3& p : points) {
        const auto q = scene.camera.project(p);
        gap = std::min(gap, std::hypot(q.x - at.x, q.y - at.y));
    }
    return gap;
}

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

} // namespace

TEST_CASE("transforms: an orbit turned about the Earth's axis is drawn there, not built again") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_from_far(scene);
    gd::RecordingDevice device;
    go::ShapeItem shape = orbit(6.778e6, 51.6, 0.0, 720);
    shape.transform = go::Transform{}; // none yet: in the inertial frame at the epoch
    scene.add_object(shape, "o");
    scene.render(device);
    scene.render(device);
    auto* line = static_cast<gl::LineSet*>(part(scene, "o", "line"));
    REQUIRE(line != nullptr);
    CHECK(line->motion);
    // In line order, not along the 10 degree grid: one chunk to move
    CHECK(line->whole);
    CHECK(line->chunks.size() == 1);
    const std::uint64_t serial = line->serial;
    const int handles = device.next_handle;

    // The point of the turned orbit nearest the camera, drawn away from the orbit as it was,
    // and where it was, away from the turned orbit
    const Mat3 turn = about_z(30.0);
    const Vec3 toward = scene.camera.eye() / norm(scene.camera.eye());
    Vec3 nearest = line->points[0];
    std::vector<Vec3> turned_points;
    for (const Vec3& p : line->points) {
        if (dot(turn * p, toward) > dot(turn * nearest, toward)) {
            nearest = p;
        }
        turned_points.push_back(turn * p);
    }
    const Vec3 moved_point = turn * nearest;
    REQUIRE(pixels_apart(scene, moved_point, line->points) > 10.0);
    REQUIRE(pixels_apart(scene, nearest, turned_points) > 10.0);
    const auto there = scene.camera.project(moved_point);
    const auto before = scene.camera.project(nearest);
    REQUIRE(there.in_front);
    REQUIRE(before.in_front);
    CHECK(scene.object_at(there.x, there.y).first.empty());
    CHECK(scene.object_at(before.x, before.y).first == "o");

    scene.set_object_transform("o", go::Transform{turn, Vec3{}});
    const gd::Frame frame = scene.render(device);
    // The same part, nothing uploaded; the item has the transform
    CHECK(part(scene, "o", "line") == line);
    CHECK(line->serial == serial);
    CHECK(device.next_handle == handles);
    const auto& item = std::get<go::ShapeItem>(scene.objects.at("o").item);
    REQUIRE(item.transform);
    CHECK(item.transform->rotation.m[1][0] == turn.m[1][0]);
    REQUIRE(line->motion);

    // Its points drawn turned
    const Mat3 view = scene.camera.view_rotation();
    const Vec3 eye = scene.camera.eye();
    const std::vector<float> row = row_of(frame, gd::PIPELINE_LINE, line->chunks[0]->buffer);
    REQUIRE(!row.empty());
    double worst = 0.0;
    for (std::size_t i = 0; i < line->points.size(); i += 11) {
        const Vec3 p = line->points[i];
        worst = std::max(worst, norm(drawn_at(row, p) - view * (turn * p - eye)));
    }
    CHECK(worst < 20.0); // float32 at 30,000 km; the turn moves them by thousands of km

    // Its bounds turned: culled and picked where it is now
    CHECK(norm(line->centres[0] - turn * line->chunks[0]->centre) < 1e-3);
    CHECK(scene.object_at(there.x, there.y).first == "o");
    CHECK(scene.object_at(before.x, before.y).first.empty());

    // Made again (as when the terrain changes), it is built and turned again
    const Vec3 centre = line->centres[0];
    scene.add_object(scene.objects.at("o").item, "o");
    auto* rebuilt = static_cast<gl::LineSet*>(part(scene, "o", "line"));
    CHECK(rebuilt != line);
    REQUIRE(rebuilt->motion);
    CHECK(norm(rebuilt->centres[0] - centre) < 1e-3);

    // Nothing: back where its points are
    scene.set_object_transform("o", std::nullopt);
    CHECK_FALSE(rebuilt->motion);
    CHECK_FALSE(std::get<go::ShapeItem>(scene.objects.at("o").item).transform);
    CHECK(norm(rebuilt->centres[0] - rebuilt->chunks[0]->centre) == 0.0);
    scene.render(device);
    CHECK(scene.object_at(before.x, before.y).first == "o");

    // A shape given its first transform is built again, in line order; then moved
    scene.add_object(orbit(7.0e6, 30.0, 0.0, 720), "plain");
    auto* plain = static_cast<gl::LineSet*>(part(scene, "plain", "line"));
    CHECK_FALSE(plain->whole);
    CHECK(plain->chunks.size() > 10);
    scene.set_object_transform("plain", go::Transform{turn, Vec3{}});
    auto* whole = static_cast<gl::LineSet*>(part(scene, "plain", "line"));
    CHECK(whole != plain);
    CHECK(whole->whole);
    CHECK(whole->chunks.size() == 1);
    REQUIRE(whole->motion);
    CHECK(norm(whole->centres[0] - turn * whole->chunks[0]->centre) < 1e-3);
    scene.set_object_transform("plain", go::Transform{about_z(31.0), Vec3{}});
    CHECK(part(scene, "plain", "line") == whole);
}

TEST_CASE("transforms: a mesh given with its transform is drawn, picked and shadowed there") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    gd::RecordingDevice device;
    // A square 600 m across, 1000 m up, turned 40 degrees about the vertical through a
    // point 2 km north-east of it and taken there
    go::MeshItem mesh;
    for (const auto& [e, n] : std::array<std::array<double, 2>, 4>{
             {{-300.0, -300.0}, {300.0, -300.0}, {300.0, 300.0}, {-300.0, 300.0}}}) {
        mesh.points.push_back(
            {15.0 + e / (111320.0 * std::cos(67.9 * DEG)), 67.9 + n / 111320.0, 1000.0});
    }
    mesh.triangles = {{0, 1, 2}, {0, 2, 3}};
    mesh.colours = {"#ff2060c0"};
    mesh.altitude_mode = "ellipsoid";
    const Vec3 from = gm::geodetic_point(15.0, 67.9, 1000.0);
    const Vec3 to = gm::geodetic_point(15.04, 67.915, 1000.0);
    const Mat3 turn = about(from / norm(from), 40.0);
    mesh.transform = go::Transform{turn, to - turn * from};
    scene.add_object(mesh, "m");
    const gd::Frame frame = scene.render(device);

    auto* fill = static_cast<gmesh::MeshPart*>(part(scene, "m", "mesh"));
    REQUIRE(fill != nullptr);
    REQUIRE(fill->motion);
    const gm::Geodetic centre = gm::point_to_geodetic(fill->centres[0]);
    CHECK(std::abs(centre.lon - 15.04) < 1e-4);
    CHECK(std::abs(centre.lat - 67.915) < 1e-4);
    CHECK(std::abs(centre.height - 1000.0) < 1.0);

    // Drawn there, its normals turned
    const std::vector<Vec3> built = fill->mesh_chunk(0).positions();
    const std::vector<float> row =
        row_of(frame, gd::PIPELINE_MESH, fill->mesh_chunk(0).vertex_buffer);
    REQUIRE(!row.empty());
    const Mat3 view = scene.camera.view_rotation();
    const Vec3 eye = scene.camera.eye();
    for (const Vec3& p : built) {
        CHECK(norm(drawn_at(row, p) - view * (turn * p + (to - turn * from) - eye)) < 0.01);
    }
    const Quaternion q = {row[56], row[57], row[58], row[59]};
    for (const Vec3 v : {Vec3{1.0, 0.0, 0.0}, Vec3{0.0, 1.0, 0.0}, Vec3{0.0, 0.0, 1.0}}) {
        CHECK(norm(turned(q, v) - turn * v) < 1e-6);
    }

    // Picked where it is, not where its points are
    const auto now = scene.camera.project(to);
    const auto given = scene.camera.project(from);
    REQUIRE(now.in_front);
    REQUIRE(given.in_front);
    CHECK(scene.object_at(now.x, now.y).first == "m");
    CHECK(scene.object_at(given.x, given.y).first.empty());
    // Its shadows: the casters carry the motion
    bool cast = false;
    for (const auto& caster : scene.meshes.shadow_casters()) {
        cast = cast || (caster.draw.vertex_buffer == fill->mesh_chunk(0).vertex_buffer &&
                        caster.motion.has_value());
    }
    CHECK(cast);
}

TEST_CASE("transforms: a 2D map draws the moved outline") {
    go::ShapeItem shape;
    shape.rings = {{{10.0, 60.0, 500.0}, {10.1, 60.0, 600.0}, {10.1, 60.1, 700.0}}};
    shape.altitude_mode = "msl";
    shape.measures = {0.0, 1.0, 2.0};
    shape.shown = {0.0, 1.5};
    const Vec3 a = gm::geodetic_point(10.0, 60.0, 500.0);
    const Mat3 turn = about_z(-20.0);
    shape.transform = go::Transform{turn, Vec3{100.0, -200.0, 300.0}};
    const std::vector<go::Ring> unmoved = [&] {
        go::ShapeItem still = shape;
        still.transform.reset();
        return go::map_outline(still);
    }();
    const std::vector<go::Ring> moved = go::map_outline(shape);
    REQUIRE(moved.size() == 1);
    REQUIRE(moved[0].size() == unmoved[0].size());
    CHECK(unmoved[0].size() == 3); // cut at 1.5
    for (std::size_t i = 0; i < moved[0].size(); ++i) {
        const go::GeoPoint& p = unmoved[0][i];
        const Vec3 want =
            turn * gm::geodetic_point(p[0], p[1], p[2]) + shape.transform->translation;
        const go::GeoPoint& q = moved[0][i];
        CHECK(norm(gm::geodetic_point(q[0], q[1], q[2]) - want) < 1e-6);
    }
    CHECK(std::abs(moved[0][0][0] - (10.0 - 20.0)) < 0.01); // 20 degrees west
    CHECK(norm(gm::geodetic_point(moved[0][0][0], moved[0][0][1], moved[0][0][2]) -
               (turn * a + shape.transform->translation)) < 1e-6);
    // A mesh has none, moved or not
    go::MeshItem mesh;
    mesh.points = {{10.0, 60.0, 500.0}, {10.1, 60.0, 500.0}, {10.0, 60.1, 500.0}};
    mesh.triangles = {{0, 1, 2}};
    mesh.transform = go::Transform{turn, Vec3{}};
    CHECK(go::map_outline(mesh).empty());
}

TEST_CASE("transforms: what is refused, and none moves when one is") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_from_far(scene);
    const go::Transform turn = {about_z(10.0), Vec3{}};
    const std::string not_rotation =
        "a transform must be a rotation matrix (within 1e-6) and a shift of numbers";
    const std::string in_air =
        "a transform moves an item wholly in the air: its heights from sea level or the "
        "ellipsoid, not on the ground or from it, and no wall down to the ground";

    // Not a rotation: scaled, mirrored, not numbers
    go::ShapeItem shape = orbit(7.0e6, 30.0, 0.0, 90);
    for (const go::Transform& bad :
         {go::Transform{Mat3::rows({2.0, 0.0, 0.0}, {0.0, 2.0, 0.0}, {0.0, 0.0, 2.0}), Vec3{}},
          go::Transform{Mat3::rows({-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}), Vec3{}},
          go::Transform{Mat3::rows({1.0, 1e-5, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}), Vec3{}},
          go::Transform{about_z(5.0), Vec3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}},
          go::Transform{about_z(5.0), Vec3{0.0, std::numeric_limits<double>::infinity(), 0.0}}}) {
        go::ShapeItem given = shape;
        given.transform = bad;
        CHECK(error_of([&] { go::validate(given); }) == not_rotation);
    }
    // Within 1e-6 of one is one
    go::ShapeItem near = shape;
    near.transform =
        go::Transform{Mat3::rows({1.0, 1e-7, 0.0}, {-1e-7, 1.0, 0.0}, {0.0, 0.0, 1.0}), Vec3{}};
    CHECK(error_of([&] { go::validate(near); }).empty());

    // Not wholly in the air: on the ground, from the ground, a wall, a top from the ground
    go::ShapeItem ground;
    ground.rings = {{{10.0, 60.0, 0.0}, {11.0, 60.0, 0.0}}};
    go::ShapeItem relative = shape;
    relative.altitude_mode = "relative";
    go::ShapeItem wall = shape;
    wall.extrude = true;
    go::ShapeItem prism = shape;
    prism.fill_colour = "#80ff0000";
    prism.top_altitude = 2000.0;
    prism.top_altitude_mode = "relative";
    go::MeshItem on_ground;
    on_ground.points = {{10.0, 60.0, 0.0}, {10.1, 60.0, 0.0}, {10.0, 60.1, 0.0}};
    on_ground.triangles = {{0, 1, 2}};
    go::MeshItem auto_mesh = on_ground;
    auto_mesh.points[0][2] = 100.0; // "auto": msl, in the air
    for (go::Item item : std::vector<go::Item>{ground, relative, wall, prism, on_ground}) {
        CHECK(error_of([&] { go::check_transform(item, turn); }) == in_air);
        std::visit(
            [&](auto& i) {
                if constexpr (requires { i.transform; }) {
                    i.transform = turn;
                }
            },
            item);
        CHECK(error_of([&] { go::validate(item); }) == in_air);
    }
    go::ShapeItem msl_prism = prism;
    msl_prism.top_altitude_mode = "msl";
    CHECK(error_of([&] { go::check_transform(msl_prism, turn); }).empty());
    CHECK(error_of([&] { go::check_transform(auto_mesh, turn); }).empty());
    go::SphereItem sphere;
    CHECK(error_of([&] { go::check_transform(sphere, turn); }) ==
          "only a shape or a mesh takes a transform");

    // In the scene: unknown ids, other items, counts; none moves if one is refused
    scene.add_object(shape, "a");
    scene.add_object(orbit(7.2e6, 60.0, 10.0, 90), "b");
    scene.add_object(ground, "g");
    scene.add_object(sphere, "s");
    const std::string ids[] = {"a", "b"};
    const go::Transform transforms[] = {turn, turn};
    CHECK(error_of([&] { scene.set_object_transform("x", turn); }) == "there is no object x");
    CHECK(error_of([&] { scene.set_object_transform("x", std::nullopt); }) ==
          "there is no object x");
    CHECK(error_of([&] { scene.set_object_transform("g", turn); }) == in_air);
    CHECK(error_of([&] { scene.set_object_transform("s", turn); }) ==
          "only a shape or a mesh takes a transform");
    CHECK(error_of([&] { scene.set_object_transform("s", std::nullopt); }) ==
          "only a shape or a mesh takes a transform");
    CHECK(error_of([&] { scene.set_object_transforms(ids, std::span(transforms, 1)); }) ==
          "set_object_transforms needs one transform for each object");
    const std::string with_ground[] = {"a", "g"};
    CHECK(error_of([&] { scene.set_object_transforms(with_ground, transforms); }) == in_air);
    const go::Transform with_bad[] = {turn, go::Transform{Mat3{}, Vec3{}}};
    CHECK(error_of([&] { scene.set_object_transforms(ids, with_bad); }) == not_rotation);
    CHECK_FALSE(part(scene, "a", "line")->motion);
    CHECK_FALSE(std::get<go::ShapeItem>(scene.objects.at("a").item).transform);
    // Once moved, a transform that is not one is still refused
    scene.set_object_transforms(ids, transforms);
    CHECK(part(scene, "a", "line")->motion);
    CHECK(part(scene, "b", "line")->motion);
    CHECK(error_of([&] { scene.set_object_transforms(ids, with_bad); }) == not_rotation);
    CHECK(norm(part(scene, "b", "line")->motion->turn * Vec3{1.0, 0.0, 0.0} -
               turn.rotation * Vec3{1.0, 0.0, 0.0}) == 0.0);
    // An item added with a transform it cannot take
    go::ShapeItem bad_ground = ground;
    bad_ground.transform = turn;
    CHECK(error_of([&] { scene.add_object(bad_ground, "g2"); }) == in_air);
    CHECK(scene.objects.count("g2") == 0);
}

TEST_CASE(
    "transforms: a hundred orbits turned at each tick, the frame after as fast as a still one") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_from_far(scene);
    gd::RecordingDevice device;
    std::vector<std::string> ids;
    for (int k = 0; k < 100; ++k) {
        ids.push_back("orbit " + std::to_string(k));
        go::ShapeItem shape = orbit(6.778e6 + 2.0e4 * k, 10.0 + 0.8 * k, 3.6 * k, 720);
        shape.transform = go::Transform{};
        scene.add_object(shape, ids.back());
    }
    scene.render(device);
    scene.render(device);
    const int handles = device.next_handle;
    std::vector<double> ticks;
    std::vector<double> after;
    std::vector<double> still;
    std::vector<go::Transform> transforms(ids.size());
    for (int tick = 0; tick < 40; ++tick) {
        // The Earth turned on by a tick's time (a second's turn, 4.2 thousandths of a degree)
        for (std::size_t k = 0; k < ids.size(); ++k) {
            transforms[k] = {about_z(-0.0042 * (tick + 1) - 0.01 * static_cast<double>(k)), Vec3{}};
        }
        auto start = std::chrono::steady_clock::now();
        scene.set_object_transforms(ids, transforms);
        ticks.push_back(seconds_since(start));
        start = std::chrono::steady_clock::now();
        scene.render(device);
        after.push_back(seconds_since(start));
        start = std::chrono::steady_clock::now();
        scene.render(device);
        still.push_back(seconds_since(start));
    }
    CHECK(device.next_handle == handles); // nothing uploaded
    MESSAGE("a hundred orbits of 720 points turned: "
            << median(ticks) * 1e3 << " ms a tick, the frame after " << median(after) * 1e3
            << " ms, a still one " << median(still) * 1e3 << " ms");
#ifndef __EMSCRIPTEN__
    CHECK(median(ticks) < 0.5e-3);
#endif
    CHECK(median(after) < 1.5 * median(still) + 0.5e-3);
}

TEST_CASE("segments: straight lines with a colour each, given again at each tick") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_from_far(scene);
    gd::RecordingDevice device;
    const go::GeoPoint station = {10.0, 60.0, 120.0};
    const std::vector<go::GeoPoint> starts = {station, station, {-20.0, 40.0, 0.0}};
    const std::vector<go::GeoPoint> ends = {
        {5.0, 50.0, 4.0e5}, {20.0, 55.0, 8.0e5}, {-25.0, 30.0, 2.0e7}};
    const std::vector<std::string> colours = {"#00ff00", "#ff0000", "#00ff00"};
    scene.add_object(go::LabelItem{15.0, 67.9, "first"}, "first");
    scene.set_segments("access", starts, ends, colours, 3.0);
    const double z = scene.objects.at("access").z;
    const auto& item = std::get<go::ShapeItem>(scene.objects.at("access").item);
    CHECK(item.interpolation == "straight");
    CHECK(item.altitude_mode == "ellipsoid");
    CHECK(item.line_colours == colours);
    auto* green = static_cast<gl::LineSet*>(part(scene, "access", "line"));
    auto* red = static_cast<gl::LineSet*>(part(scene, "access", "line 2"));
    REQUIRE(green != nullptr);
    REQUIRE(red != nullptr);
    CHECK(scene.objects.at("access").parts.size() == 2);
    CHECK(green->style.colour[1] == 1.0);
    CHECK(green->style.colour[0] == 0.0);
    CHECK(red->style.colour[0] == 1.0);
    CHECK(green->style.width == 3.0);
    // Straight, from end to end above the ellipsoid
    REQUIRE(green->point_starts.size() == 2);
    REQUIRE(green->points.size() == 4);
    CHECK(norm(green->points[0] - gm::geodetic_point(10.0, 60.0, 120.0)) < 1e-6);
    CHECK(norm(green->points[1] - gm::geodetic_point(5.0, 50.0, 4.0e5)) < 1e-6);
    CHECK(norm(green->points[3] - gm::geodetic_point(-25.0, 30.0, 2.0e7)) < 1e-6);
    REQUIRE(red->points.size() == 2);
    CHECK(norm(red->points[1] - gm::geodetic_point(20.0, 55.0, 8.0e5)) < 1e-6);
    scene.render(device);
    const auto mid = scene.camera.project((red->points[0] + red->points[1]) * 0.5);
    REQUIRE(mid.in_front);
    CHECK(scene.object_at(mid.x, mid.y).first == "access");

    // Given again: one colour for all, the order and place among the objects kept
    const std::string one[] = {"#0000ff"};
    scene.set_segments("access", std::span(starts).first(2), std::span(ends).first(2), one, 1.0);
    CHECK(scene.objects.at("access").z == z);
    CHECK(scene.object_ids() == std::vector<std::string>{"first", "access"});
    CHECK(scene.objects.at("access").parts.size() == 1);
    CHECK(static_cast<gl::LineSet*>(part(scene, "access", "line"))->style.colour[2] == 1.0);
    CHECK(static_cast<gl::LineSet*>(part(scene, "access", "line"))->points.size() == 4);
    // None
    scene.set_segments("access", {}, {}, one);
    CHECK(scene.objects.count("access") == 1);

    // Refused
    const std::string counts =
        "set_segments needs an end for each start, and one colour or one for each segment";
    CHECK(error_of([&] { scene.set_segments("x", starts, std::span(ends).first(2), colours); }) ==
          counts);
    CHECK(error_of([&] { scene.set_segments("x", starts, ends, std::span(colours).first(2)); }) ==
          counts);
    CHECK(error_of([&] { scene.set_segments("x", starts, ends, colours, 0.0); }) ==
          "the segments' width must be above 0");
    const std::string ends_bad = "a segment's ends must be numbers, their latitudes -90 to 90";
    std::vector<go::GeoPoint> beyond = ends;
    beyond[1][1] = 90.5;
    CHECK(error_of([&] { scene.set_segments("x", starts, beyond, colours); }) == ends_bad);
    beyond[1] = {std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
    CHECK(error_of([&] { scene.set_segments("x", starts, beyond, colours); }) == ends_bad);
    beyond[1] = {0.0, 0.0, std::numeric_limits<double>::infinity()};
    CHECK(error_of([&] { scene.set_segments("x", starts, beyond, colours); }) == ends_bad);
    CHECK(scene.objects.count("x") == 0);

    // Three hundred given again at each tick
    std::vector<go::GeoPoint> many_starts;
    std::vector<go::GeoPoint> many_ends;
    std::vector<std::string> many_colours;
    for (int k = 0; k < 300; ++k) {
        many_starts.push_back({-170.0 + k, -60.0 + 0.4 * k, 50.0});
        many_ends.push_back({-160.0 + k, -50.0 + 0.4 * k, 5.0e5 + 1000.0 * k});
        many_colours.push_back(k % 3 == 0 ? "#00ff00" : "#ffa000");
    }
    std::vector<double> ticks;
    for (int tick = 0; tick < 20; ++tick) {
        for (go::GeoPoint& p : many_ends) {
            p[0] += 0.01;
        }
        const auto start = std::chrono::steady_clock::now();
        scene.set_segments("access", many_starts, many_ends, many_colours);
        ticks.push_back(seconds_since(start));
    }
    CHECK(scene.objects.at("access").parts.size() == 2);
    MESSAGE("300 segments given again: " << median(ticks) * 1e6 / 300.0 << " us a segment");
#ifndef __EMSCRIPTEN__
    CHECK(median(ticks) / 300.0 < 20e-6);
#endif
}

TEST_CASE("segments: line colours on a shape, with their measures") {
    go::ShapeItem shape;
    shape.rings = {{{10.0, 60.0, 100.0}, {11.0, 60.0, 100.0}, {12.0, 60.0, 100.0}},
                   {{10.0, 61.0, 100.0}, {11.0, 61.0, 100.0}},
                   {{10.0, 62.0, 100.0}, {11.0, 62.0, 100.0}}};
    shape.measures = {0.0, 1.0, 2.0, 10.0, 11.0, 20.0, 21.0};
    shape.line_colours = {"#ff0000", "#0000ff", "#ff0000"};
    shape.extrude = true;
    std::vector<go::Part> parts = go::build_parts(shape, "t");
    std::vector<std::string> roles;
    for (const go::Part& p : parts) {
        roles.push_back(p.set->set_id.second);
    }
    CHECK(roles == std::vector<std::string>{"line", "wall", "line 2", "wall 2"});
    const auto& red = static_cast<const gl::LineSet&>(*parts[0].set);
    const auto& blue = static_cast<const gl::LineSet&>(*parts[2].set);
    CHECK(red.style.colour[0] == 1.0);
    CHECK(blue.style.colour[2] == 1.0);
    CHECK(red.point_starts.size() == 2);
    CHECK(blue.point_starts.size() == 1);
    REQUIRE(red.chunk_measures.size() == 1);
    CHECK(red.chunk_measures[0] == std::array<double, 2>{0.0, 21.0});
    REQUIRE(blue.chunk_measures.size() == 1);
    CHECK(blue.chunk_measures[0] == std::array<double, 2>{10.0, 11.0});

    // A range reaches every colour's line
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    scene.add_object(shape, "t");
    scene.set_object_range("t", 0.5, 10.5);
    for (const char* role : {"line", "line 2"}) {
        REQUIRE(part(scene, "t", role)->range);
        CHECK(part(scene, "t", role)->range->from == 0.5);
    }

    // Refused: a closed shape, a corridor, a colour short
    go::ShapeItem closed = shape;
    closed.measures.clear();
    closed.closed = true;
    CHECK(error_of([&] { go::validate(closed); }) ==
          "line_colours are for open lines: not a closed shape or a corridor");
    go::ShapeItem corridor = shape;
    corridor.measures.clear();
    corridor.corridor_width = 500.0;
    CHECK(error_of([&] { go::validate(corridor); }) ==
          "line_colours are for open lines: not a closed shape or a corridor");
    go::ShapeItem short_of = shape;
    short_of.line_colours.pop_back();
    CHECK(error_of([&] { go::validate(short_of); }) ==
          "line_colours need one colour for each ring");
}

TEST_CASE("point sets: their points given anew in one call") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    go::PointSetItem points;
    points.points = {{15.0, 67.9, 100.0}, {15.01, 67.91, 200.0}};
    points.symbol = "diamond";
    points.colour = "#00ff00";
    points.drop_lines = true;
    points.altitude_mode = "ellipsoid";
    scene.add_object(go::LabelItem{15.0, 67.9, "first"}, "first");
    scene.add_object(points, "p");
    const double z = scene.objects.at("p").z;
    scene.set_object_visible("p", false);
    const auto* set = static_cast<gpts::PointSet*>(part(scene, "p", "points"));
    REQUIRE(set != nullptr);
    const auto key = set->image_key;

    const double lons[] = {15.1, 15.2, 15.3};
    const double lats[] = {67.8, 67.81, 67.82};
    const double alts[] = {300.0, 0.0, 500.0};
    scene.set_object_points("p", lons, lats, alts);
    const auto& item = std::get<go::PointSetItem>(scene.objects.at("p").item);
    CHECK(item.points ==
          std::vector<go::GeoPoint>{{15.1, 67.8, 300.0}, {15.2, 67.81, 0.0}, {15.3, 67.82, 500.0}});
    CHECK(item.symbol == "diamond");
    CHECK(item.drop_lines);
    const auto* moved = static_cast<gpts::PointSet*>(part(scene, "p", "points"));
    REQUIRE(moved != nullptr);
    CHECK(moved->count == 3);
    CHECK(moved->image_key == key);
    CHECK(moved->lons[2] == 15.3);
    CHECK(moved->heights[2] == 500.0);
    CHECK_FALSE(moved->visible);
    CHECK(scene.objects.at("p").z == z);
    // A drop line from each point above the ground
    const auto* drops = static_cast<gl::LineSet*>(part(scene, "p", "drop"));
    REQUIRE(drops != nullptr);
    CHECK(drops->point_starts.size() == 2);
    // Without heights: all at 0
    scene.set_object_points("p", lons, lats);
    CHECK(std::get<go::PointSetItem>(scene.objects.at("p").item).points[1][2] == 0.0);

    // Refused
    CHECK(error_of([&] { scene.set_object_points("x", lons, lats); }) == "there is no object x");
    CHECK(error_of([&] { scene.set_object_points("first", lons, lats); }) ==
          "only a point set takes points");
    CHECK(error_of([&] { scene.set_object_points("p", lons, std::span(lats).first(2)); }) ==
          "set_object_points needs a latitude (and an alt, if any) for each longitude");
    CHECK(error_of([&] { scene.set_object_points("p", lons, lats, std::span(alts).first(2)); }) ==
          "set_object_points needs a latitude (and an alt, if any) for each longitude");
    const double beyond[] = {67.8, 91.0, 67.82};
    const std::string bad = "a point set's points must be numbers, their latitudes -90 to 90";
    CHECK(error_of([&] { scene.set_object_points("p", lons, beyond); }) == bad);
    const double nan_alts[] = {0.0, std::numeric_limits<double>::quiet_NaN(), 0.0};
    CHECK(error_of([&] { scene.set_object_points("p", lons, lats, nan_alts); }) == bad);
    CHECK(std::get<go::PointSetItem>(scene.objects.at("p").item).points.size() == 3);

    // Ten thousand given again (without drop lines, at heights above sea level)
    go::PointSetItem plain;
    plain.points = {{15.0, 67.9, 100.0}};
    scene.add_object(plain, "many");
    std::vector<double> many_lons(10000);
    std::vector<double> many_lats(10000);
    std::vector<double> many_alts(10000);
    for (std::size_t i = 0; i < many_lons.size(); ++i) {
        many_lons[i] = 14.0 + 0.0002 * static_cast<double>(i);
        many_lats[i] = 67.0 + 0.0001 * static_cast<double>(i % 997);
        many_alts[i] = 1000.0 + static_cast<double>(i % 13);
    }
    std::vector<double> ticks;
    for (int tick = 0; tick < 10; ++tick) {
        for (double& lon : many_lons) {
            lon += 0.001;
        }
        const auto start = std::chrono::steady_clock::now();
        scene.set_object_points("many", many_lons, many_lats, many_alts);
        ticks.push_back(seconds_since(start));
    }
    std::vector<double> sets;
    std::vector<double> ecef;
    for (int tick = 0; tick < 10; ++tick) {
        auto start = std::chrono::steady_clock::now();
        const gpts::PointSet set_only({"x", "points"}, many_lons, many_lats, many_alts, key);
        sets.push_back(seconds_since(start));
        start = std::chrono::steady_clock::now();
        const auto points_only = gm::geodetic_to_ecef(many_lons, many_lats, many_alts);
        ecef.push_back(seconds_since(start));
        CHECK(points_only.size() == set_only.count);
    }
    MESSAGE("10,000 points given again: " << median(ticks) * 1e3 << " ms; the point set alone "
                                          << median(sets) * 1e3 << " ms, its ECEF points "
                                          << median(ecef) * 1e3 << " ms");
#ifndef __EMSCRIPTEN__
    CHECK(median(ticks) < 10e-3);
#endif
}
