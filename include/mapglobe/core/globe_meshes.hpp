// GlobeMeshes: triangle meshes on and above the globe: walls under lines, polygon fills,
// prisms and free meshes.
// Pipeline `color_mesh`.
//
// - A mesh part is one draw: a vertex buffer and a uint32 index buffer. Vertices carry
//   their ECEF position as float32 high and low parts (made relative to the eye in the
//   shader, as for lines and points), a normal (ECEF), an RGBA colour and a measure
//   (MESH_VERTEX_BYTES each; GlobeDevice.py has the layout).
// - A measured part (the wall under a measured line) can be cut to a range of its
//   measures, as the line is (ChunkedSet::range): mesh.frag leaves out the rest. Its
//   measures are float32 from the part's measure origin, their middle: for a day of
//   seconds, to 2 ms (half a metre at an aircraft's speed).
// - Parts on the ground (draped fills) are pulled towards the eye like ground lines and do
//   not write depth, so they stack in z order, under all lines.
// - Opaque parts write depth. Translucent parts do not, and are drawn after the lines,
//   farthest first.
// - Lit (the sky and the sun, on the side in view) in the lit look; exact colours
//   otherwise.

#pragma once

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_shadows.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace mapglobe::globe_drape {
struct GroundFill;
}

namespace mapglobe::globe_meshes {

constexpr int LAYER_GROUND = 0;      // draped fills: after the surface, before the lines
constexpr int LAYER_OPAQUE = 1;      // after the ground lines
constexpr int LAYER_TRANSLUCENT = 2; // after all lines, farthest first
constexpr double SIDE_FAR = 1.0;     // draw row float 37: only the side facing away
constexpr double SIDE_NEAR = 2.0;    // only the side facing the eye (MeshPart::closed)

using Triangle = std::array<std::uint32_t, 3>;
using Rgba8 = std::array<std::uint8_t, 4>;

/// Unit normals per vertex: the area-weighted normals of the triangles around it.
/// Vertices with none get the radial direction.
std::vector<Vec3> vertex_normals(std::span<const Vec3> points, std::span<const Triangle> triangles);

/// (r, g, b, a) in 0..1, one for all or one per vertex, -> 8-bit colours (count of them).
std::vector<Rgba8> rgba8(std::span<const globe_device::Rgba> colours, std::size_t count);

struct Mesh {
    std::vector<Vec3> points;
    std::vector<Triangle> triangles;
};
/// A wall between two polylines with the same points per part (ECEF each), such as a line
/// and the ground under it.
Mesh wall_mesh(std::span<const Vec3> tops, std::span<const Vec3> bottoms,
               std::span<const std::int64_t> starts);

/// One draw of a mesh part: the chunk's bounds, plus its vertex and index data. Owner:
/// MeshPart.
class MeshChunk : public globe_chunks::Chunk {
public:
    /// measures: one per point (from the part's measure origin), or none (0 each).
    MeshChunk(std::span<const Vec3> points, std::span<const Vec3> normals,
              std::span<const Rgba8> colours, std::span<const Triangle> triangles,
              std::span<const float> measures = {});

    std::vector<std::uint8_t> vertices; // MESH_VERTEX_BYTES each
    std::vector<std::uint32_t> indices;
    int index_count = 0;
    int vertex_buffer = 0;
    int index_buffer = 0;

    /// The vertices' positions (float32 high + low, in float64), as picking reads them.
    std::vector<Vec3> positions() const;
    /// The vertices' measures (from the part's measure origin).
    std::vector<float> measures() const;
};

/// A mesh: points (ECEF), triangles, colours (one for all, or one per point; 0..1).
/// heights: the points' geodetic heights (for the near and far planes). ground: draped
/// on the ground. lit: shaded in the lit look. normals: empty to compute them. measures:
/// one per point, or none. Owner: MeshSets.
class MeshPart : public globe_chunks::ChunkedSet {
public:
    MeshPart(globe_chunks::SetId id, std::span<const Vec3> points,
             std::span<const Triangle> triangles, std::span<const globe_device::Rgba> colours,
             std::span<const double> heights, bool ground = false, bool lit = true,
             std::span<const Vec3> normals = {}, std::span<const double> measures = {});

    bool lit = true;
    std::size_t triangle_count = 0;
    bool translucent = false;
    /// A closed surface with its normals pointing out (a volume: a sphere, a cone). Seen
    /// through (translucent), its far side is drawn before its near side: two draws, the
    /// shader keeping one side each by the normal (draw row float 37: 1 far, 2 near; 0, as
    /// for every other part, both).
    bool closed = false;
    Rgba8 fill_colour = {0, 0, 0, 0}; // on the ground: the first point's colour
    double measure_origin = 0.0;      // a measured part's: the middle of its measures

    const MeshChunk& mesh_chunk(std::size_t i) const;
    MeshChunk& mesh_chunk(std::size_t i);
    /// A part on the ground, as terrain drapes it (globe_drape): made when first asked for.
    const globe_drape::GroundFill& ground_fill() const;

private:
    mutable std::shared_ptr<const globe_drape::GroundFill> ground_fill_;
};

/// All mesh parts of the scene. Owner: GlobeScene. A frame draws them in three layers
/// (LAYER_*), each with build_draws.
/// A measured part's row: its range, from its measure origin (60, 61), and 1 at 62
/// (mesh.vert); nothing for the others.
void put_cut(globe_device::Row& row, const MeshPart& part);

class MeshSets : public globe_chunks::ChunkedSets {
public:
    /// Add the culled parts of one layer to each depth slice they touch.
    void build_draws(globe_device::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                     Vec3 eye, std::vector<globe_device::DepthSlice>& slices, double near_plane,
                     long long frame_no, int layer);
    /// The parts on the ground, draped on the terrain of the surface's last frame: one
    /// draw for each part and tile it has a piece in, in place of
    /// build_draws(..., LAYER_GROUND). Each part has one colour (its first point's).
    void build_drape_draws(globe_device::RenderDevice& device,
                           const globe_camera::GlobeCamera& camera, Vec3 eye,
                           std::vector<globe_device::DepthSlice>& slices, double near_plane,
                           long long frame_no, globe_tiles::SurfaceTiles& surface);
    /// The opaque parts in view (culled for this frame; not on the ground, not translucent)
    /// with their buffers, as shadow casters: one for each chunk. After
    /// build_draws(..., LAYER_OPAQUE), which makes the buffers.
    std::vector<globe_shadows::Caster> shadow_casters() const;
    void release_retired(globe_device::RenderDevice& device) override;
    void gpu_lost() override;
};

} // namespace mapglobe::globe_meshes
