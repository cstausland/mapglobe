// GlobePoints: point sets on and above the globe, drawn as billboards: images facing the
// screen at their size in pixels (symbols, icons and labels).
//
// - Every point of a set shows the same image from the atlas (GlobeAtlas): a symbol, an
//   icon or a label text. A label is a set with one point. The image's place in the atlas
//   and its size go in the draw's row, so a point's instance is only its position.
// - `anchor` is the place in the image that sits on the point (fractions from the top
//   left; the centre by default) and `offset` moves the image by pixels (x right, y down,
//   as on the 2D map).
// - Points are grouped into chunks by 10 degree cells (GlobeChunks). A chunk is one
//   instanced draw.
// - Points behind the Earth are hidden by a horizon test per point in the vertex shader,
//   not only by depth.
// - A highlighted set gets a halo: its image's shape in the halo colour, a few pixels
//   larger, drawn first.

#pragma once

#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_points {

constexpr std::size_t CHUNK_POINTS = 16384; // at most this many points per chunk
constexpr float CORNERS[] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f}; // a strip

/// A round symbol: the look of add_points.
struct PointStyle {
    globe_device::Rgba colour = {0.0, 0.0, 0.0, 1.0};
    double size = 1.0; // diameter, logical pixels
    globe_device::Rgba outline_colour = {0.0, 0.0, 0.0, 0.0};
    double outline_width = 0.0; // logical pixels; 0 = none

    globe_atlas::AtlasKey image_key(const std::string& symbol = "circle") const;
};

/// The points (float64 ECEF) of point instance rows (POINT_INSTANCE_FLOATS each).
std::vector<Vec3> point_positions(std::span<const float> instances);

/// The image's quad on the screen, in device pixels: its size, and its centre from the
/// point (x right, y up).
struct Quad {
    double width = 0.0;
    double height = 0.0;
    double cx = 0.0;
    double cy = 0.0;
};

/// Points with one image (an atlas key). Owner: PointSets.
class PointSet : public globe_chunks::ChunkedSet {
public:
    /// heights: one per point, or one for all.
    PointSet(globe_chunks::SetId id, std::span<const double> lons, std::span<const double> lats,
             std::span<const double> heights, globe_atlas::AtlasKey image_key,
             std::array<double, 2> anchor = {0.5, 0.5}, std::array<double, 2> offset = {0.0, 0.0});

    globe_atlas::AtlasKey image_key;
    std::shared_ptr<globe_atlas::AtlasImage> image; // while the set is in PointSets
    std::array<double, 2> anchor;
    std::array<double, 2> offset;
    std::size_t count = 0;
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> heights;
    // On terrain (a set on the ground): each chunk's points are on the ground drawn, as it
    // was when the surface had this signature (SurfaceTiles::drawn_signature)
    bool on_terrain = false;
    std::vector<std::uint64_t> ground_signatures;

    /// The quad, or nothing while the image is not ready.
    std::optional<Quad> quad(double ratio) const;
};

/// All point sets of the scene, drawn last. Owner: GlobeScene.
class PointSets : public globe_chunks::ChunkedSets {
public:
    explicit PointSets(globe_atlas::Atlas& atlas);

    globe_atlas::Atlas& atlas;
    /// On terrain: how steeply the ground may rise beside a point (height over distance)
    /// without covering its image (billboard.vert).
    double ground_rise = 1.0;

    void add(std::shared_ptr<globe_chunks::ChunkedSet> chunk_set) override;
    void remove(const globe_chunks::SetId& set_id) override;
    /// The set's current atlas image, looked up again after the atlas starts over. True
    /// when it is ready.
    bool ready(PointSet& point_set);
    /// The shown sets on the ground onto the terrain drawn: where the
    /// surface's last frame drew it, else the height store's ground. Chunks are placed
    /// again when the surface changes, at most `budget` points a frame; and back at their
    /// heights without terrain. True when some are still to be placed.
    bool follow_ground(globe_device::RenderDevice& device,
                       const globe_tiles::SurfaceTiles& surface,
                       const globe_terrain::HeightStore& heights, std::size_t budget);
    /// Add the culled chunks of the sets whose image is ready to each depth slice their
    /// bounding spheres touch. near_plane: the frame's; points nearer are not drawn.
    void build_draws(globe_device::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                     Vec3 eye, std::vector<globe_device::DepthSlice>& slices, double near_plane,
                     long long frame_no);
};

} // namespace mapglobe::globe_points
