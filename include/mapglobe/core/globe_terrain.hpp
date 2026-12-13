// GlobeTerrain: the height store.
//
// Everything that touches the ground asks the height store: the camera limit, picking,
// `relative` altitudes, drop lines and handles. Without a height layer the ground is the
// ellipsoid, and ground_height() returns 0.
//
// With a layer it is the one part of terrain that knows what is on
// the screen. Each frame the scene tells it the surface tiles it draws. It prepares each
// tile's heights through the layer at the detail of the tile's mesh, with `coarser` and
// `download`, and releases those the view has left. ground_height() answers from the
// finest tile whose heights are ready, and revision() rises when better ones arrive. The
// surface's meshes take their heights from it (source(), sample() and bounds()). The
// heights themselves are the layer's: the store holds which prepares the view uses.
//
// Vertical exaggeration is the view's, so the store's: the heights it gives
// are those drawn, sea level + factor x (height - sea level). Sea level stays where it is,
// and the layer's own heights stay true.
//
// Past Web Mercator's limit (85.05 degrees), where sources in it end, the ground drawn does
// not fall to sea level: where the layer has no data there, it goes on each meridian from
// the height at the limit to the pole's (pole heights, below). The layer itself still has
// no data there.

#pragma once

#include <mapglobe/core/globe_device.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>

// Declared only: globe_heights.hpp includes the tiles, which include the camera, which
// includes this.
namespace mapglobe::globe_heights {
class Heights;
enum class Sea; // as there: { surface, floor }
} // namespace mapglobe::globe_heights

namespace mapglobe::globe_terrain {

/// A surface tile: its place in the surface's quadtree (EPSG:4326, two tiles at z 0) and
/// its area in degrees.
struct TileArea {
    int z = 0;
    int x = 0;
    int y = 0;
    double west = 0.0;
    double south = 0.0;
    double east = 0.0;
    double north = 0.0;
};

constexpr int MESH_STEPS = 32;          // a tile mesh's cells along an edge (globe_tiles GRID - 1)
constexpr std::size_t MAX_TILES = 512;  // tiles whose heights are kept; the least recently drawn go
constexpr int STARTS_PER_FRAME = 64;    // prepares started in one frame, coarsest first
constexpr double RETRY_SECONDS = 30.0;  // a tile with heights missing, or failed, is prepared again
// Sea level's range: EGM2008 on its 5' grid lies between them (bounds before a mesh is made)
constexpr double GEOID_LOWEST = -107.0;
constexpr double GEOID_HIGHEST = 86.0;
// Where the ground drawn past Web Mercator's limit ends, above sea level
constexpr double SOUTH_POLE_HEIGHT = 2835.0; // the ice's surface at the South Pole
constexpr double NORTH_POLE_HEIGHT = 0.0;    // the sea

/// The heights a surface tile's mesh asks for: metres on the ground between two of its
/// rows of vertices (north-south: east-west they are closer, away from the equator).
double tile_detail_m(const TileArea& tile);
/// The area prepared for a surface tile: the tile and one mesh step around it, for the
/// normals at its edges (west, south, east, north in degrees; an east below the west
/// crosses 180; at most to the poles). A tile past Web Mercator's limit reaches back over
/// it, for the heights there that the ground drawn keeps to the pole.
std::array<double, 4> prepared_area(const TileArea& tile);

/// The heights a surface tile is drawn with: those of the finest tile whose heights are
/// ready, the tile itself or an ancestor, else sea level.
struct TileSource {
    int generation = 0;  // rises when the layer or the sea changes
    int z = -1;          // the store's tile whose heights are used; -1: sea level (or, without
    int x = 0;           // a layer, the ellipsoid)
    int y = 0;
    long long stamp = 0; // which of that tile's prepares
    bool operator==(const TileSource&) const = default;
};
/// A mesh made from `had` is made again from `now`: another layer or sea, a finer tile, or
/// newer heights of the same tile. A coarser tile does not replace it (the store has let
/// the finer one go, and its heights were the better).
bool replaces(const TileSource& now, const TileSource& had);

class HeightStore {
public:
    HeightStore();
    ~HeightStore();
    HeightStore(const HeightStore&) = delete;
    HeightStore& operator=(const HeightStore&) = delete;

    /// Rises when better heights arrive, and when the layer changes.
    int revision() const;

    /// Height of the ground above the ellipsoid in metres, as drawn (exaggerated about sea
    /// level): from the finest tile whose heights are ready, else sea level (the layer's
    /// geoid), else 0. Without a layer, 0.
    double ground_height(double lon, double lat) const;
    /// ground_height() at many points: what `relative` heights count from.
    /// Without a layer, 0.
    void ground_heights(std::span<const double> lon, std::span<const double> lat,
                        std::span<double> out) const;
    /// Mean sea level above the ellipsoid (the layer's geoid) at points: what `msl` heights
    /// count from. 0 without a layer or without a geoid in it: the ground is then the
    /// ellipsoid, and so is the sea.
    void sea_level(std::span<const double> lon, std::span<const double> lat,
                   std::span<double> out) const;
    /// The highest and the lowest ground of the heights the last frame drew with (sea
    /// level's range included), as drawn, for near/far planes and depth; 0 without a layer.
    double max_height() const;
    double min_height() const;

    /// The meshes' heights. Rises when the layer or the sea changes.
    int generation() const;
    /// What the surface tile (z, x, y) is drawn with now.
    TileSource source(int z, int x, int y) const;
    /// Heights above the ellipsoid from a source (as source() gave it in this frame) at
    /// points of its surface tile and up to one mesh step around it, as drawn: sea level
    /// where the source has no data, and 0 where there is no geoid either.
    void sample(const TileSource& source, std::span<const double> lon,
                std::span<const double> lat, std::span<double> out) const;
    /// Bounds of those heights over an area of the tile (west, south, east, north), with
    /// sea level's range, as drawn, without sampling: for culling a tile before its mesh is
    /// made.
    std::array<double, 2> bounds(const TileSource& source, const std::array<double, 4>& area) const;
    /// The finest detail of the layer's sources (metres on the ground per pixel at their
    /// finest level, at the equator): the surface splits its tiles until their meshes are
    /// as fine. 0 without a layer.
    double finest_detail_m() const;

    /// Terrain from this height layer; nullptr (the default) for none: the ground is the
    /// ellipsoid. The prepares of the last layer are released (the same layer again changes
    /// nothing). host: asked for a frame when heights arrive.
    void set_layer(std::shared_ptr<globe_heights::Heights> layer, globe_device::Host* host);
    const std::shared_ptr<globe_heights::Heights>& layer() const;
    /// The sea: its surface (the default) or the floor. Prepared again.
    void set_sea(globe_heights::Sea sea);
    /// Off: tiles not on the disk are not downloaded (they stay missing, and coarser ones
    /// stand in). On by default.
    void set_download(bool on);
    /// The vertical exaggeration: the heights the store gives are drawn ones, sea level +
    /// factor x (height - sea level); 1 (the default) is the natural height. A new factor
    /// is a new generation (the meshes are made again); nothing is prepared again.
    void set_exaggeration(double factor);
    double exaggeration() const;
    /// A height as drawn (above the ellipsoid) at sea level `sea`, and back.
    double drawn(double height, double sea) const;
    double true_height(double drawn_height, double sea) const;

    /// The surface tiles drawn in this frame (on the Host's thread): prepares those not
    /// prepared yet, prepares again those with heights missing after RETRY_SECONDS, and
    /// releases the least recently drawn beyond MAX_TILES. now: the Host's clock.
    void update(std::span<const TileArea> tiles, long long frame_no, double now);

    /// A tile's lowest and highest ground, when its heights are ready, as drawn.
    std::optional<std::array<double, 2>> tile_bounds(int z, int x, int y) const;
    /// Tiles the store keeps (drawn lately), those whose heights are ready, and prepares
    /// under way or waiting to start (drawn, and due).
    int tile_count() const;
    int ready_count() const;
    int loading() const;
    /// Why the last prepare that failed did, or "".
    std::string last_error() const;

    struct State;

private:
    std::shared_ptr<State> state_;
};

} // namespace mapglobe::globe_terrain
