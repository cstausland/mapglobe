// GlobeDevice: the two seams of the globe core, and the plain-data frame.
//
// - RenderDevice: the GPU. Buffers, textures and a short list of fixed pipelines. It knows
//   nothing about lon/lat, tiles or objects. RecordingDevice implements it for tests.
// - Host: the platform. Reading files, decoding images, redraw requests, the clock.
//
// Only plain numbers, strings, flat arrays and bytes cross these seams. Resources are
// named by integer handles; 0 means "none". The binary layouts of the vertex, instance
// and uniform data are documented in GlobeDevice.py, field by field.

#pragma once

#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace mapglobe::globe_device {

// Pipelines.
constexpr int PIPELINE_SURFACE = 1;
constexpr int PIPELINE_LINE = 2;
constexpr int PIPELINE_BILLBOARD = 3;        // atlas images facing the screen
constexpr int PIPELINE_SKY = 4;              // a full-screen gradient; no buffers, 3 vertices
constexpr int PIPELINE_MESH = 5;             // color_mesh, opaque: writes depth
constexpr int PIPELINE_MESH_TRANSLUCENT = 6; // color_mesh without depth writes
constexpr int PIPELINE_OVERLAY = 7;          // an image in screen pixels; no buffers
constexpr int PIPELINE_STARS = 8;            // discs at infinity added to the sky
// Depth only, into a depth target (shadow maps): the surface's and
// the opaque meshes' vertices, as their own pipelines place them.
constexpr int PIPELINE_SURFACE_SHADOW = 9;
constexpr int PIPELINE_MESH_SHADOW = 10;
// lit_mesh: glTF models (globe_models): indexed triangles of
// MODEL_VERTEX_BYTES vertices with a texture, drawn once per instance (MODEL_INSTANCE_FLOATS
// each); opaque (writes depth) or translucent, and depth only for shadow maps.
constexpr int PIPELINE_MODEL = 11;
constexpr int PIPELINE_MODEL_TRANSLUCENT = 12;
constexpr int PIPELINE_MODEL_SHADOW = 13;
// A 3D grid of values (globe_grids3d) seen as a cloud: a screen rectangle, no buffers, each
// pixel's ray marched through the volume (volume.frag); its values in a 3D texture
// (DrawCommand::texture), its colours in table_texture, stopped where depth_texture (a
// depth target the camera's depth pass drew) says. Blended premultiplied, no depth test.
constexpr int PIPELINE_VOLUME = 14;
// The camera's depth pass (globe_grids3d::camera_depth_pass): depth only, into a depth
// target, the surface's, the opaque meshes' and the models' vertices as their own pipelines
// place them, as the shadow pipelines do but without their slope bias, so that the depths
// are the ones drawn.
constexpr int PIPELINE_SURFACE_DEPTH = 15;
constexpr int PIPELINE_MESH_DEPTH = 16;
constexpr int PIPELINE_MODEL_DEPTH = 17;
// The distance from the eye of each pixel a slice's camera depth pass drew (range.frag),
// into a colour target: a full-screen triangle, no buffers, reading depth_texture at its
// pixel, its row the slice's depth constants (globe_depth::view_depth_constants). It writes
// the distance in metres as float32 bits, red the lowest byte, and leaves the pixels the
// slice did not draw as they were.
constexpr int PIPELINE_RANGE = 18;

constexpr int BUFFER_VERTEX = 1;
constexpr int BUFFER_INDEX = 2;   // uint16 indices
constexpr int BUFFER_INDEX32 = 3; // uint32 indices

constexpr int DRAW_UNIFORM_FLOATS = 64;
constexpr int SURFACE_MODE_GEOGRAPHIC = 0;
constexpr int SURFACE_MODE_MERCATOR = 1;
constexpr int SURFACE_MODE_FILL = 2;
constexpr int SURFACE_MODE_CAP = 3;   // a Web Mercator layer's colour beyond its limit
constexpr int SURFACE_MODE_POLAR = 4; // polar imagery at its cap
// An image (globe_images): fill, cap_north and cap_south hold a homography's rows from the
// draw's s, t to the image's (surface.frag).
constexpr int SURFACE_MODE_IMAGE = 5;
// A grid (globe_grids): the draw's s, t a cell position or a raster position in the grid's
// texture, clip to cap_south its constants (globe_grids::grid_constants).
constexpr int SURFACE_MODE_GRID = 6;
// A line instance: its start and end (high and low parts), the metres along the line at
// both, and the measures at both (high and low parts; 0 for a line without them). A mesh
// vertex: its position (high and low parts), normal, colour and measure (float32, from
// its part's measure origin). line.vert and mesh.vert have the layouts.
constexpr int LINE_INSTANCE_FLOATS = 18;
constexpr int POINT_INSTANCE_FLOATS = 6;
constexpr int STAR_INSTANCE_FLOATS = 7; // J2000 direction, tint (r, g, b), magnitude
constexpr int MESH_VERTEX_BYTES = 44;
constexpr int MODEL_VERTEX_BYTES = 36;    // position, normal, texture coordinates, colour
constexpr int MODEL_INSTANCE_FLOATS = 25; // model.vert has the layout
constexpr int FRAME_UNIFORM_FLOATS = 64;
constexpr int SURFACE_VERTEX_FLOATS = 9;

using Rgba = std::array<double, 4>;
/// A request to the Host. The tiles count from 1, the atlas from 2^40, images from 2^41,
/// models' images from 2^42.
using RequestId = std::int64_t;
/// One draw's uniform block, in float64 until the slice is finished.
using Row = std::array<double, DRAW_UNIFORM_FLOATS>;

struct DeviceCapabilities {
    std::string backend = "none";
    std::string device;      // the GPU's name, as the driver gives it
    std::string device_type; // integrated, discrete, external, virtual, software
    int max_texture_size = 4096;
    /// create_float_texture works (16-bit float RGBA textures, filtered linearly).
    bool float_textures = true;
    /// create_depth_target works (depth textures drawn into and sampled with comparison).
    bool depth_targets = true;
    /// create_texture_3d works.
    bool textures_3d = true;
    /// The framebuffers' rows run from the bottom (OpenGL): a depth target's first row is
    /// its bottom row, where a slice's viewport starts.
    bool y_up_in_framebuffer = false;
    /// The device's clip-space correction, multiplied in front of an OpenGL-style
    /// projection (QRhi::clipSpaceCorrMatrix).
    Mat4 clip_correction = Mat4::identity();
};

/// One draw. Surface: indexed triangles from one vertex buffer with one texture. Line:
/// the four quad corners (vertex_buffer) drawn once per segment, instance_count segments
/// from instance_buffer. Volume: texture the values (create_texture_3d), table_texture its
/// colours (create_texture), depth_texture where the camera's depth pass drew the slice
/// (create_depth_target; 0: none, nothing stops the rays).
struct DrawCommand {
    int pipeline = 0;
    int vertex_buffer = 0;
    int index_buffer = 0;
    int index_count = 0;
    int texture = 0;
    int instance_buffer = 0;
    int instance_count = 0;
    int table_texture = 0;
    int depth_texture = 0;
};

/// One depth slice of a pass: an ordered draw list with its own
/// projection. The device sets the viewport's depth range to depth_range and, when
/// clear_depth is set, clears depth before the slice. draw_uniforms: float32, one row of
/// DRAW_UNIFORM_FLOATS per draw.
class DepthSlice {
public:
    DepthSlice(double near_plane, double far_plane, double cut_near, double cut_far,
               const Mat4& projection, std::array<double, 2> depth_range, bool clear_depth);

    double near_plane;
    double far_plane;
    double cut_near;
    double cut_far;
    Mat4 projection;
    std::array<double, 2> depth_range;
    bool clear_depth;
    /// The part of the target drawn into, in its pixels: x, y (from its bottom left, as
    /// QRhi and OpenGL count), width, height. All zero: the whole target.
    std::array<double, 4> viewport = {0.0, 0.0, 0.0, 0.0};
    std::vector<DrawCommand> draws;
    std::vector<float> draw_uniforms;

    /// Append draws and their uniform rows. Call finish() after the last add().
    void add(const std::vector<DrawCommand>& more, const std::vector<Row>& rows);
    void finish();

private:
    std::vector<Row> pending_;
};

/// A target (0 = the screen; a depth target, for the shadow and depth pipelines only; or a
/// colour target, for the range pipeline only), the clear colour, the frame block, and its
/// depth slices, far first. Depth is cleared to 1 at the
/// start of the pass. A frame's passes are drawn in order; the screen's frame block is the
/// one every pass sees.
struct RenderPass {
    int target = 0;
    Rgba clear_color = {0.0, 0.0, 0.0, 1.0};
    std::vector<float> frame_uniforms;
    /// A float texture (create_float_texture) every pipeline's shaders see, at binding 3,
    /// in both stages: the atmosphere's tables (globe_atmosphere). 0: none (the shaders
    /// then see a white pixel).
    int atmosphere = 0;
    /// A depth target (create_depth_target) the screen's pipelines sample with comparison
    /// at binding 4, and the Shadow block they read at binding 5 (globe_shadows; shadows.glsl):
    /// the sun's shadows. 0 and empty: none (the block is then all zero).
    int shadow_map = 0;
    std::vector<float> shadow_uniforms;
    std::vector<DepthSlice> slices;

    std::size_t draw_count() const;
};

struct Frame {
    std::vector<RenderPass> passes;
};

/// The GPU seam. Resource calls may come at any time; they take effect before the next
/// frame is drawn. Owner: the widget shell.
class RenderDevice {
public:
    virtual ~RenderDevice() = default;
    virtual const DeviceCapabilities& capabilities() const = 0;
    /// kind: BUFFER_VERTEX, BUFFER_INDEX (uint16) or BUFFER_INDEX32. Returns a handle.
    virtual int create_buffer(int kind, std::span<const std::uint8_t> data) = 0;
    virtual void destroy_buffer(int handle) = 0;
    /// RGBA8 pixels, top row first. Returns a handle.
    virtual int create_texture(int width, int height, std::span<const std::uint8_t> rgba,
                               bool mipmaps) = 0;
    /// Replace a region of a texture (no mipmaps) with RGBA8 pixels, top row first.
    virtual void update_texture(int handle, int x, int y, int width, int height,
                                std::span<const std::uint8_t> rgba) = 0;
    /// RGBA float pixels (four values a pixel), top row first, kept as 16-bit floats and
    /// filtered linearly, without mipmaps: tables the shaders read (the atmosphere's).
    /// Only where capabilities().float_textures. Returns a handle; destroy_texture
    /// destroys it.
    virtual int create_float_texture(int width, int height, std::span<const float> rgba) = 0;
    /// A depth texture to draw into (a pass's target, with the shadow pipelines) and to
    /// sample with comparison (a pass's shadow_map), cleared to 1 by each pass into it. Only
    /// where capabilities().depth_targets. Returns a handle; destroy_texture destroys it.
    virtual int create_depth_target(int width, int height) = 0;
    /// An RGBA8 texture to draw into (a pass's target, with the range pipeline) and to read
    /// back, cleared to the pass's clear colour by each pass into it, without a depth
    /// buffer. Returns a handle, or 0 where the device cannot make one; destroy_texture
    /// destroys it.
    virtual int create_colour_target(int width, int height) = 0;
    /// RGBA8 texels of a width x height x depth 3D texture, slice by slice, each top row
    /// first, filtered linearly, clamped at its edges, without mipmaps. Only where
    /// capabilities().textures_3d; 0 when it cannot be made. destroy_texture destroys it.
    virtual int create_texture_3d(int width, int height, int depth,
                                  std::span<const std::uint8_t> rgba) = 0;
    virtual void destroy_texture(int handle) = 0;
};

/// What the host tells the core. GlobeScene implements it.
class HostListener {
public:
    virtual ~HostListener() = default;
    virtual void image_ready(RequestId request_id, int width, int height,
                             std::span<const std::uint8_t> rgba) = 0;
    /// missing: the file or URL does not exist (404, 410). retry_after: seconds the server
    /// asked to wait (Retry-After), or 0.
    virtual void image_failed(RequestId request_id, bool missing, double retry_after) = 0;
    /// A store file says the server does not have the tile (a 404 or 410 it recorded,
    /// docs/tile-store.md): it is not asked for.
    virtual void tile_missing(RequestId request_id) = 0;
};

/// A tile in a store file (docs/tile-store.md), for Host::read_tile and Host::fetch_tile.
struct StoreTile {
    std::string store; // the store file ("" for a download: nothing is kept)
    std::string name;  // the tile set's name: the table of a cache MapGlobe makes
    std::string entry; // the tile set's entry (JSON), to make the cache file
    int z = 0;
    int x = 0;
    int y = 0;
    std::optional<double> cache_days; // the tile set's (a cache's reads and its writer)
    std::optional<double> cache_mb;   // the cache's size limit (its writer)
};

/// How the values of a gridded coverage's tile become heights (GeoPackage's elevation
/// extension, as GDAL writes and reads it): (value x tile_scale + tile_offset) x scale +
/// offset, and a value equal to data_null, compared before any scaling, is no data. scale,
/// offset and data_null are the file's (gpkg_2d_gridded_coverage_ancillary), tile_scale and
/// tile_offset the tile's own (gpkg_2d_gridded_tile_ancillary; 1 and 0 when it has none).
struct CoverageValues {
    double scale = 1.0;
    double offset = 0.0;
    std::optional<double> data_null;
    double tile_scale = 1.0;
    double tile_offset = 0.0;
};

/// A tile's bytes, not decoded: the height layer decodes its tiles itself.
struct BytesAnswer {
    enum class Result {
        bytes,   // here they are
        absent,  // not in this file or folder: look further
        no_data, // the source does not have it: a 404 or 410, or a store file says so
        failed,  // could not be read or downloaded (error says why)
    };
    Result result = Result::absent;
    std::vector<std::uint8_t> data;
    std::optional<CoverageValues> coverage; // a gridded coverage's tile (docs/tile-store.md, 3.3)
    std::string error;
    bool downloaded = false; // the bytes came from the network
};
/// Called once with the answer, on the Host's thread.
using BytesCallback = std::function<void(BytesAnswer)>;

/// The platform seam. Results arrive later through the HostListener (or a callback);
/// nothing blocks.
class Host {
public:
    virtual ~Host() = default;
    virtual void request_redraw() {}
    /// A frame in this many seconds, when a download is to be tried again: a still view
    /// would draw none. Each call gets its own frame.
    virtual void request_redraw_after(double /*seconds*/) {}
    /// Monotonic time in seconds.
    virtual double now() { return 0.0; }
    /// Unix time in seconds (for the sun).
    virtual double wall_time() { return 0.0; }
    /// Read and decode an image file; answer with image_ready or image_failed. max_size >
    /// 0: scaled so that its longer side is that many pixels.
    virtual void read_image(const std::string& /*path*/, RequestId /*request_id*/,
                            double /*max_size*/) {}
    /// Decode an image's bytes (as read_image decodes a file), and answer with image_ready
    /// or image_failed. Returns false when the Host cannot (the default): nothing answers.
    virtual bool decode_image(std::vector<std::uint8_t> /*bytes*/, RequestId /*request_id*/,
                              double /*max_size*/) {
        return false;
    }
    /// Download and decode an image; when save_path is not empty, the downloaded bytes are
    /// also written there (a cache).
    virtual void fetch_image(const std::string& /*url*/, const std::string& /*user_agent*/,
                             const std::string& /*save_path*/, RequestId /*request_id*/) {}
    /// Read a tile from a store file and decode it. Answer with image_ready; with
    /// image_failed (missing) when the file does not have the tile, has it past
    /// cache_days, or does not exist; or with tile_missing when the file records that the
    /// server does not have it. A cache tile whose last use is old gets a new one.
    virtual void read_tile(const StoreTile& /*tile*/, RequestId /*request_id*/) {}
    /// Download and decode a tile, as fetch_image. The bytes go into the store file, with
    /// their time and the server's ETag and Expires; a 404 or 410 is recorded there.
    virtual void fetch_tile(const std::string& /*url*/, const std::string& /*user_agent*/,
                            const StoreTile& /*tile*/, RequestId /*request_id*/) {}
    /// Draw a symbol into an image, as the 2D map draws it. size and outline_width in
    /// device pixels; fill and outline (r, g, b, a) in 0..1.
    virtual void draw_symbol(RequestId /*request_id*/, const std::string& /*name*/, double /*size*/,
                             const Rgba& /*fill*/, const Rgba& /*outline*/,
                             double /*outline_width*/) {}
    /// Draw text (lines split at newlines) in an optional box, as the 2D map's labels.
    /// font_size and padding in device pixels; background alpha 0: no box.
    virtual void draw_label(RequestId /*request_id*/, const std::string& /*text*/,
                            double /*font_size*/, const Rgba& /*colour*/,
                            const Rgba& /*background*/, double /*padding*/) {}
    virtual void cancel_requests() {}

    // The height layer. Its answers go to the callback
    // given with each call, on the Host's thread, never inside the call. A Host without
    // them answers each with failed.

    /// Run the task later on the Host's thread. Any thread may call it.
    virtual void post(std::function<void()> task);
    /// Run job on a worker thread where the Host has them (decoding), then done on the
    /// Host's thread. The default runs both in one posted task.
    virtual void work(std::function<void()> job, std::function<void()> done);
    /// For a Host without a thread of its own (FileHost): run what is waiting, on the
    /// calling thread, until nothing is; true when anything ran. Others return false.
    virtual bool pump() { return false; }
    /// The Host can download (fetch_tile_bytes).
    virtual bool can_download() const { return false; }
    /// A tile's bytes from a store file (StoreTile::store), as read_tile without decoding:
    /// bytes; absent when the file does not have the tile, has it past cache_days, or does
    /// not exist; no_data when the file records that the server does not have it.
    virtual void read_tile_bytes(const StoreTile& tile, BytesCallback done);
    /// A file's bytes (a tile in a folder): bytes, or absent.
    virtual void read_file_bytes(const std::string& path, BytesCallback done);
    /// Download a tile's bytes, as fetch_tile without decoding: they go into the store file
    /// (StoreTile::store) when it is not empty. no_data for a 404 or 410.
    virtual void fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                                  const StoreTile& tile, BytesCallback done);
};

/// A RenderDevice that only records: for tests of the core without a GPU. It keeps the
/// buffers' bytes (frame summaries read them).
class RecordingDevice : public RenderDevice {
public:
    RecordingDevice();

    int next_handle = 1;
    std::map<int, std::pair<int, std::vector<std::uint8_t>>> buffers; // handle -> kind, bytes
    std::map<int, std::pair<int, int>> textures;                      // handle -> width, height
    std::vector<std::tuple<int, int, int, int, int>> updates;         // handle, x, y, width, height
    std::map<int, std::vector<float>> float_textures;                 // handle -> their values
    std::set<int> depth_targets;
    std::set<int> colour_targets;
    std::map<int, std::array<int, 3>> textures_3d; // handle -> width, height, depth
    DeviceCapabilities caps;

    const DeviceCapabilities& capabilities() const override { return caps; }
    int create_buffer(int kind, std::span<const std::uint8_t> data) override;
    void destroy_buffer(int handle) override;
    int create_texture(int width, int height, std::span<const std::uint8_t> rgba,
                       bool mipmaps) override;
    void update_texture(int handle, int x, int y, int width, int height,
                        std::span<const std::uint8_t> rgba) override;
    int create_float_texture(int width, int height, std::span<const float> rgba) override;
    int create_depth_target(int width, int height) override;
    int create_colour_target(int width, int height) override;
    int create_texture_3d(int width, int height, int depth,
                          std::span<const std::uint8_t> rgba) override;
    void destroy_texture(int handle) override;
};

/// The bytes of float32 values (little-endian on every target).
std::vector<std::uint8_t> float_bytes(std::span<const float> values);

} // namespace mapglobe::globe_device
