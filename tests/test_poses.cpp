// Object poses: a rigid motion and a rotation as a quaternion; a sphere given a new pose drawn
// there without being built again (its rows, its bounds, picking, the shadow casters); a
// cone's footprint made again where it is now; a label moved, and made again when its
// height becomes 0 or stops being so; what is refused. Models: test_models.cpp.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_volumes.hpp>
#include <mapglobe/core/vec.hpp>

#include <doctest/doctest.h>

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
namespace gpts = mapglobe::globe_points;
namespace gs = mapglobe::globe_scene;
namespace gvol = mapglobe::globe_volumes;
using mapglobe::Mat3;
using mapglobe::Motion;
using mapglobe::Quaternion;
using mapglobe::Vec3;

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

/// A vector turned by a quaternion, as mesh.vert turns it.
Vec3 turned(const Quaternion& q, Vec3 v) {
    const Vec3 u = {q.x, q.y, q.z};
    return v + 2.0 * cross(u, cross(u, v) + q.w * v);
}

/// The columns right, front and up of a frame, as a rotation.
Mat3 axes_of(const gvol::Frame& f) {
    return transpose(Mat3::rows(f.right, f.front, f.up));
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

std::string error_of(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("poses: a rigid motion, and a rotation as a quaternion") {
    const gvol::Frame f = gvol::local_frame(10.0, 60.0, 0.0, 30.0, 20.0, -10.0);
    const Mat3 turns[] = {
        axes_of(f),
        Mat3::identity(),
        Mat3::rows({1.0, 0.0, 0.0}, {0.0, -1.0, 0.0}, {0.0, 0.0, -1.0}), // half turns: about x,
        Mat3::rows({-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}), // y,
        Mat3::rows({-1.0, 0.0, 0.0}, {0.0, -1.0, 0.0}, {0.0, 0.0, 1.0}), // and z
    };
    for (const Mat3& r : turns) {
        const Quaternion q = mapglobe::quaternion_of(r);
        CHECK(std::abs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.0) < 1e-12);
        for (const Vec3 v : {Vec3{1.0, 0.0, 0.0}, Vec3{0.0, 2.0, 0.0}, Vec3{0.3, -0.4, 5.0}}) {
            CHECK(norm(turned(q, v) - r * v) < 1e-12);
        }
    }
    // No turn: 0 in x, y and z, which the shader leaves a vector as it is, to the bit
    const Quaternion none = mapglobe::quaternion_of(Mat3::identity());
    CHECK(none.x == 0.0);
    CHECK(none.y == 0.0);
    CHECK(none.z == 0.0);
    CHECK(none.w == 1.0);

    const Motion m{{1.0, 2.0, 3.0}, {-4.0, 5.0, 6.0}, axes_of(f)};
    CHECK(norm(m.apply({1.0, 2.0, 3.0}) - Vec3{-4.0, 5.0, 6.0}) == 0.0);
    const Vec3 p = {7.0, -8.0, 9.0};
    CHECK(norm(m.back(m.apply(p)) - p) < 1e-12);
}

TEST_CASE("poses: a sphere given a new pose is drawn there, not built again") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    gd::RecordingDevice device;
    go::SphereItem sphere;
    sphere.lon = 15.0;
    sphere.lat = 67.9;
    sphere.alt = 1000.0;
    sphere.altitude_mode = "ellipsoid";
    sphere.radii = std::array<double, 3>{400.0, 250.0, 120.0};
    sphere.fill_colour = "#ff808080";
    scene.add_object(sphere, "s");
    scene.render(device);
    scene.render(device);
    auto* fill = static_cast<gmesh::MeshPart*>(part(scene, "s", "fill"));
    auto* outline = static_cast<gl::LineSet*>(part(scene, "s", "outline"));
    REQUIRE(fill != nullptr);
    REQUIRE(outline != nullptr);
    const std::uint64_t serials[2] = {fill->serial, outline->serial};
    const int handles = device.next_handle;

    const go::Pose pose = {15.01, 67.905, 1200.0, 40.0, 10.0, 5.0};
    scene.set_object_pose("s", pose);
    const gd::Frame frame = scene.render(device);
    // The same parts, nothing uploaded; the item has the pose
    CHECK(part(scene, "s", "fill") == fill);
    CHECK(part(scene, "s", "outline") == outline);
    CHECK(fill->serial == serials[0]);
    CHECK(outline->serial == serials[1]);
    CHECK(device.next_handle == handles);
    const auto& item = std::get<go::SphereItem>(scene.objects.at("s").item);
    CHECK(item.lon == 15.01);
    CHECK(item.heading == 40.0);
    REQUIRE(fill->motion);
    REQUIRE(outline->motion);

    // Its points drawn where a sphere built there has them
    go::SphereItem there = item;
    std::vector<Vec3> built;
    std::vector<Vec3> wanted;
    for (const go::Part& p : go::build_parts(there, "there", 0.0, &scene.heights)) {
        if (p.set->set_id.second == "fill") {
            wanted = static_cast<const gmesh::MeshPart&>(*p.set).mesh_chunk(0).positions();
        }
    }
    built = fill->mesh_chunk(0).positions();
    REQUIRE(built.size() == wanted.size());
    const Mat3 view = scene.camera.view_rotation();
    const Vec3 eye = scene.camera.eye();
    const std::vector<float> mesh_row =
        row_of(frame, gd::PIPELINE_MESH, fill->mesh_chunk(0).vertex_buffer);
    REQUIRE(!mesh_row.empty());
    double worst = 0.0;
    double worst_drawn = 0.0;
    for (std::size_t i = 0; i < built.size(); i += 7) {
        worst = std::max(worst, norm(fill->motion->apply(built[i]) - wanted[i]));
        worst_drawn =
            std::max(worst_drawn, norm(drawn_at(mesh_row, built[i]) - view * (wanted[i] - eye)));
    }
    CHECK(worst < 1e-3);
    CHECK(worst_drawn < 0.01);
    // Its normals turned (mesh.vert): the row's quaternion is the motion's turn
    const Quaternion q = {mesh_row[56], mesh_row[57], mesh_row[58], mesh_row[59]};
    for (const Vec3 v : {Vec3{1.0, 0.0, 0.0}, Vec3{0.0, 1.0, 0.0}, Vec3{0.0, 0.0, 1.0}}) {
        CHECK(norm(turned(q, v) - fill->motion->turn * v) < 1e-6);
    }
    // Its outline too (the line rows: no quaternion)
    const std::vector<float> line_row =
        row_of(frame, gd::PIPELINE_LINE, outline->chunks[0]->buffer);
    REQUIRE(!line_row.empty());
    const Vec3 rim = outline->points[0];
    CHECK(norm(drawn_at(line_row, rim) - view * (outline->motion->apply(rim) - eye)) < 0.01);

    // Its bounds moved: culled and picked where it is now
    const gm::Geodetic centre = gm::point_to_geodetic(fill->centres[0]);
    CHECK(std::abs(centre.lon - 15.01) < 1e-4);
    CHECK(std::abs(centre.lat - 67.905) < 1e-4);
    CHECK(std::abs(centre.height - 1200.0) < 1.0);
    CHECK(fill->low < 1200.0);
    CHECK(fill->high > 1200.0);
    const auto now = scene.camera.project(gm::geodetic_point(15.01, 67.905, 1200.0));
    const auto before = scene.camera.project(gm::geodetic_point(15.0, 67.9, 1000.0));
    REQUIRE(now.in_front);
    REQUIRE(before.in_front);
    CHECK(scene.object_at(now.x, now.y).first == "s");
    CHECK(scene.object_at(before.x, before.y).first.empty());
    // Its shadows: the casters carry the motion
    bool cast = false;
    for (const auto& caster : scene.meshes.shadow_casters()) {
        cast = cast || (caster.draw.vertex_buffer == fill->mesh_chunk(0).vertex_buffer &&
                        caster.motion.has_value());
    }
    CHECK(cast);

    // Made again (as when better heights arrive), it is built at its pose
    scene.add_object(scene.objects.at("s").item, "s");
    auto* rebuilt = static_cast<gmesh::MeshPart*>(part(scene, "s", "fill"));
    CHECK_FALSE(rebuilt->motion);
    CHECK(norm(rebuilt->centres[0] - fill->centres[0]) < 1e-3);
}

TEST_CASE("poses: a cone's footprint is made again where the cone is now") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    gd::RecordingDevice device;
    go::ConeItem cone;
    cone.lon = 15.0;
    cone.lat = 67.9;
    cone.alt = 2000.0;
    cone.altitude_mode = "ellipsoid";
    cone.elevation = -90.0; // straight down
    cone.half_angle = 20.0;
    cone.range = 5000.0;
    cone.footprint = true;
    scene.add_object(cone, "c");
    scene.render(device);
    gc::ChunkedSet* fill = part(scene, "c", "fill");
    gc::ChunkedSet* foot = part(scene, "c", "footprint fill");
    REQUIRE(fill != nullptr);
    REQUIRE(foot != nullptr);
    const std::uint64_t foot_serial = foot->serial;
    const std::size_t parts = scene.objects.at("c").parts.size();
    const std::size_t mesh_sets = scene.meshes.sets.size();

    scene.set_object_pose("c", {15.05, 67.92, 2000.0, 0.0, -90.0, 0.0});
    scene.render(device);
    CHECK(part(scene, "c", "fill") == fill); // moved
    CHECK(fill->motion);
    gc::ChunkedSet* moved_foot = part(scene, "c", "footprint fill");
    REQUIRE(moved_foot != nullptr);
    CHECK(moved_foot->serial != foot_serial); // made again
    CHECK_FALSE(moved_foot->motion);
    CHECK(scene.objects.at("c").parts.size() == parts);
    CHECK(scene.meshes.sets.size() == mesh_sets); // the old one gone
    const gm::Geodetic under = gm::point_to_geodetic(moved_foot->centres[0]);
    CHECK(std::abs(under.lon - 15.05) < 0.01);
    CHECK(std::abs(under.lat - 67.92) < 0.01);
}

TEST_CASE("poses: a label moves, and is made again when its height becomes 0 or stops being so") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    go::LabelItem label;
    label.lon = 15.0;
    label.lat = 67.9;
    label.text = "Here";
    scene.add_object(label, "l");
    auto* point = static_cast<gpts::PointSet*>(part(scene, "l", "label"));
    REQUIRE(point != nullptr);
    CHECK(point->ground);

    scene.set_object_pose("l", {15.02, 67.91, 0.0, 30.0, 0.0, 0.0});
    CHECK(part(scene, "l", "label") == point);
    REQUIRE(point->motion);
    CHECK(norm(point->motion->turn * Vec3{0.3, 0.4, 0.5} - Vec3{0.3, 0.4, 0.5}) == 0.0); // no turn
    CHECK(point->lons[0] == 15.02);
    CHECK(point->lats[0] == 67.91);
    CHECK(norm(point->centres[0] - gm::geodetic_point(15.02, 67.91, 0.0)) < 1.5); // the chunk's

    // In the air: no longer on the ground, so made again
    scene.set_object_pose("l", {15.02, 67.91, 500.0, 0.0, 0.0, 0.0});
    auto* raised = static_cast<gpts::PointSet*>(part(scene, "l", "label"));
    CHECK(raised != point);
    CHECK_FALSE(raised->ground);
    CHECK_FALSE(raised->motion);
    CHECK(raised->heights[0] == 500.0);
    scene.set_object_pose("l", {15.0, 67.9, 600.0, 0.0, 0.0, 0.0});
    CHECK(part(scene, "l", "label") == raised);
    CHECK(raised->motion);
    scene.set_object_pose("l", {15.0, 67.9, 0.0, 0.0, 0.0, 0.0});
    CHECK(part(scene, "l", "label") != raised);
}

TEST_CASE("poses: what is refused, and none moves when one is") {
    StillHost host;
    gs::GlobeScene scene(host);
    look_north(scene);
    go::SphereItem sphere;
    sphere.lon = 15.0;
    sphere.lat = 67.9;
    sphere.alt = 1000.0;
    scene.add_object(sphere, "s");
    go::ShapeItem line;
    line.rings = {{{15.0, 67.9, 0.0}, {15.1, 67.9, 0.0}}};
    scene.add_object(line, "line");

    const go::Pose there = {15.1, 68.0, 500.0, 0.0, 0.0, 0.0};
    CHECK(error_of([&] { scene.set_object_pose("nobody", there); }) == "there is no object nobody");
    CHECK(error_of([&] { scene.set_object_pose("line", there); }) ==
          "only a model, a sphere, a cone or a label has a pose");
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(error_of([&] { scene.set_object_pose("s", {15.0, 91.0, 0.0, 0.0, 0.0, 0.0}); }) ==
          "a pose's values must be numbers, its latitude -90 to 90");
    CHECK(error_of([&] { scene.set_object_pose("s", {15.0, 67.0, 0.0, nan, 0.0, 0.0}); }) ==
          "a pose's values must be numbers, its latitude -90 to 90");
    const std::string ids[2] = {"s", "line"};
    const go::Pose poses[2] = {there, there};
    CHECK(error_of([&] { scene.set_object_poses(ids, poses); }) ==
          "only a model, a sphere, a cone or a label has a pose");
    CHECK(error_of([&] { scene.set_object_poses(ids, std::span<const go::Pose>(poses, 1)); }) ==
          "set_object_poses needs one pose for each object");
    CHECK(std::get<go::SphereItem>(scene.objects.at("s").item).lon == 15.0); // not moved
    CHECK_FALSE(part(scene, "s", "fill")->motion);
    CHECK(go::has_pose(go::Item{sphere}));
    CHECK_FALSE(go::has_pose(go::Item{line}));
}
