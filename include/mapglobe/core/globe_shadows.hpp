// GlobeShadows: shadow maps from the sun.
//
// The sun's view of the near part of the camera's view, in cascades: each covers a
// stretch of view depths with a square, orthographic view from the sun, drawn into its
// quarter of one depth texture (2 x 2 cascades). The surface's and the meshes' shaders
// look a fragment up in the first cascade that holds it (shadows.glsl).
//
// Light space has the sun's axes and the eye at its origin, as the views have, so the
// numbers the shaders get stay small. A cascade's size comes from a sphere round its
// stretch of the view, so it stays as the view turns, and steps by an eighth of an octave as
// the stretch grows; its centre is snapped to whole texels of light space with the Earth's
// centre at the origin, so its texels stay where they are on the ground as the eye moves.
// The edges of shadows keep still.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace mapglobe::globe_camera {
class GlobeCamera;
}

namespace mapglobe::globe_shadows {

constexpr int CASCADES = 4;
constexpr int CASCADE_SIZE = 1024;         // texels along a cascade's side
constexpr int MAP_SIZE = 2 * CASCADE_SIZE; // the depth texture: 2 x 2 cascades
constexpr int SHADOW_UNIFORM_FLOATS = 64;  // the Shadow block (shadows.glsl)
constexpr double SPLIT_BLEND = 0.8;        // the splits: logarithmic (1) or even (0)
/// The automatic shadow distance: this many times the height above the ground, within
/// these limits (m).
constexpr double DISTANCE_PER_HEIGHT = 40.0;
constexpr double MIN_DISTANCE = 5000.0;
constexpr double MAX_DISTANCE = 200000.0;
constexpr double FADE = 0.1;           // shadows fade out over the last tenth of the distance
constexpr double LOWEST_SUN = 0.02;    // the sine of the lowest sun casters are looked for at
constexpr double MAX_REACH = 300000.0; // how far towards the sun casters are looked for (m)

/// The view depth where shadows end for a camera this high above the ground (m), when the
/// distance is automatic.
double auto_distance(double above_ground);

/// How far towards the sun, from the lowest ground, a caster can stand that shades
/// anything: relief (the highest ground or object above the lowest ground, m) over the
/// sine of the sun's elevation (at least LOWEST_SUN), at most MAX_REACH.
double caster_reach(double relief, double sun_sine);

struct Cascade {
    double near_depth = 0.0; // the view depths it covers
    double far_depth = 0.0;
    double centre_x = 0.0; // its square's middle in light space, from the eye (m)
    double centre_y = 0.0;
    double half_size = 0.0;           // half its square's side (m)
    double z_top = 0.0;               // light space z (towards the sun) at depth 0, from the eye
    double z_bottom = 0.0;            // and at depth 1
    std::array<double, 4> viewport{}; // in the map: x, y (from its bottom left), width, height
    /// Light space (from the eye) to OpenGL clip space: its square to -1..1, depth 0 at
    /// z_top to 1 at z_bottom.
    Mat4 projection;

    double texel() const { return 2.0 * half_size / CASCADE_SIZE; }
};

struct Plan {
    Mat3 light;            // ECEF to light space: rows x, y and z (towards the sun)
    double distance = 0.0; // the view depth where shadows end
    std::vector<Cascade> cascades;
};

/// The cascades for this camera and sun direction (ECEF unit vector), over the view depths
/// from near_depth to distance. reach: how far towards the sun the casters can stand
/// above the receivers (caster_reach). Fewer cascades when the depths are close together.
Plan plan_cascades(const globe_camera::GlobeCamera& camera, Vec3 sun, double near_depth,
                   double distance, double reach);

/// The Shadow block (shadows.glsl), SHADOW_UNIFORM_FLOATS floats. y_up: the device's
/// framebuffers have y up (OpenGL), so the map's rows run from its bottom.
std::vector<float> uniforms(const Plan& plan, bool y_up);

/// Where a point (ECEF) falls in the plan's cascades: the first that holds it, with its
/// place in the map (0 to 1 from the bottom left) and its depth there; cascade -1 if
/// none does. For tests, as shadows.glsl looks it up.
struct MapPoint {
    int cascade = -1;
    double x = 0.0;
    double y = 0.0;
    double depth = 0.0;
};
MapPoint map_point(const Plan& plan, Vec3 eye, Vec3 point, double view_depth);

/// What casts shadows: a draw with a shadow pipeline (PIPELINE_SURFACE_SHADOW: a surface
/// tile's mesh, its positions from origin; PIPELINE_MESH_SHADOW: an opaque mesh's chunk,
/// its positions in ECEF high and low parts), and its bounding sphere (ECEF).
struct Caster {
    globe_device::DrawCommand draw;
    Vec3 centre;
    double radius = 0.0;
    Vec3 origin;
    std::optional<Motion> motion; // a mesh moved as a whole (globe_chunks::ChunkedSet)
    /// A measured mesh's cut: its row's 60..62 (globe_meshes::put_cut).
    std::optional<std::array<double, 3>> cut;
};

/// The pass that draws the casters into the map (target, a depth target of MAP_SIZE):
/// one slice a cascade, in its viewport, with the casters whose spheres reach its box.
/// clip_correction: the device's (DeviceCapabilities). The rows' layouts are surface.vert's
/// and mesh.vert's.
globe_device::RenderPass shadow_pass(const Plan& plan, int target, Vec3 eye,
                                     const std::vector<Caster>& casters,
                                     const Mat4& clip_correction);

/// A pass's draws and rows as one number (FNV-1a), to tell whether a shadow pass would
/// draw what the map already holds.
std::uint64_t signature(const globe_device::RenderPass& pass);

} // namespace mapglobe::globe_shadows
