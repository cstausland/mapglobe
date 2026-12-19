// GlobeModels: glTF 2.0 models on the globe.
// Pipeline `lit_mesh` (model.vert, model.frag).
//
// - A file (.glb, or .gltf with its buffers and images in data URIs or beside it) is read
//   once while objects show it, through the Host: its bytes, then the buffers beside it
//   (Host::read_file_bytes), then it is parsed with cgltf on the Host's worker
//   (build_model), then its images are decoded (Host::decode_image for those inside it,
//   Host::read_image for files beside it). It is drawn when all of that is done; an image
//   that could not be decoded leaves its texture out.
// - What is taken: the default scene's node tree and its transforms; the
//   triangles of its meshes (strips and fans become triangles; points and lines are left
//   out) with their positions, normals (flat ones where a primitive has none), the base
//   colour texture's coordinates and COLOR_0, in any component type KHR_mesh_quantization
//   allows; each material's base colour and its texture (with the sampler's wrapping),
//   alpha (opaque, mask with its cutoff, blend), double-sided, the emissive colour (with
//   KHR_materials_emissive_strength; none where it has an emissive texture, which is not
//   read) and KHR_materials_unlit.
// - Not taken: metal and roughness, normal and occlusion textures, KHR_texture_transform,
//   animation, skins and morph targets, Draco and meshopt, KTX2 and WebP, cameras and lights.
// - A copy of a model is a ModelPart, placed in a local east-north-up frame kept in double:
//   glTF's +Z (its front) north at heading 0, +Y up, +X left. Its named nodes can be turned
//   and moved (NodeMove; STK's articulations).
// - Draws: each file's copies in view are drawn together: for each primitive, one instanced
//   draw of every copy, a row (MODEL_INSTANCE_FLOATS) a copy for its node. Opaque and masked
//   primitives write depth and cast shadows; blended ones, and every primitive of a copy
//   whose tint is seen through, are drawn with the translucent meshes.
// - The minimum pixel size (as Cesium's minimumPixelSize and maximumScale): a copy is drawn
//   size_factor times larger than its scale, worked out from the distance in the vertex
//   shader and the same way on the CPU (culling, picking).
// - A sphere with an image on it (globe_objects::SphereItem's image: the Moon) is a model
//   made here (sphere_model), not read: only its image is read, as a file beside a model's.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_shadows.hpp>
#include <mapglobe/core/globe_volumes.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::globe_models {

constexpr globe_device::RequestId REQUESTS = globe_device::RequestId{1} << 42; // images
constexpr int ALPHA_OPAQUE = 0;
constexpr int ALPHA_MASK = 1;
constexpr int ALPHA_BLEND = 2;
constexpr int WRAP_REPEAT = 0; // the sampler's (model.frag does the others)
constexpr int WRAP_CLAMP = 1;
constexpr int WRAP_MIRROR = 2;
// A file's state
constexpr int FILE_NEW = 0;
constexpr int FILE_READING = 1;  // the file and the buffers beside it
constexpr int FILE_BUILDING = 2; // parsed on the Host's worker
constexpr int FILE_IMAGES = 3;   // its images decoded, its buffers and textures made
constexpr int FILE_READY = 4;
constexpr int FILE_FAILED = 5;
// An image's state
constexpr int IMAGE_NEW = 0;
constexpr int IMAGE_ASKED = 1;
constexpr int IMAGE_DECODED = 2;
constexpr int IMAGE_LOADED = 3;
constexpr int IMAGE_FAILED = 4;
// A sphere with an image (sphere_model): this many quads round it and from pole to pole
constexpr int SPHERE_COLUMNS = 128;
constexpr int SPHERE_ROWS = 64;

/// A node in the model: its transform in its parent's space (translation, rotation as a
/// quaternion x, y, z, w, and scale; or a matrix, column by column), the primitives drawn at
/// it (ModelAsset::primitives), and where it is in the file (a pick's index).
struct ModelNode {
    std::string name;
    int index = -1;  // in the file
    int parent = -1; // in ModelAsset::nodes, which lists parents first
    std::array<double, 3> translation = {0.0, 0.0, 0.0};
    std::array<double, 4> rotation = {0.0, 0.0, 0.0, 1.0};
    std::array<double, 3> scale = {1.0, 1.0, 1.0};
    std::optional<std::array<double, 16>> matrix;
    std::vector<int> primitives;
};

/// A material, as drawn: colours linear (as glTF gives them).
struct ModelMaterial {
    std::array<double, 4> base_colour = {1.0, 1.0, 1.0, 1.0};
    int texture = -1; // ModelAsset::images, or none
    int texcoord = 0; // its TEXCOORD_n
    std::array<int, 2> wrap = {WRAP_REPEAT, WRAP_REPEAT};
    std::array<double, 3> emissive = {0.0, 0.0, 0.0};
    int alpha_mode = ALPHA_OPAQUE;
    double alpha_cutoff = 0.5;
    bool double_sided = false;
    bool unlit = false;
};

/// Triangles of one material. vertices: MODEL_VERTEX_BYTES each (position, normal, texture
/// coordinates in float32, COLOR_0 in 8 bits; model.vert). low, high: the bounds of its
/// positions, in its node's space.
struct ModelPrimitive {
    std::vector<std::uint8_t> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<std::array<float, 3>> positions;
    int material = 0; // ModelAsset::materials
    std::array<double, 3> low = {0.0, 0.0, 0.0};
    std::array<double, 3> high = {0.0, 0.0, 0.0};
};

/// An image of the model: its bytes, inside the file (a buffer view or a data URI), or a
/// file beside it.
struct ModelImage {
    std::vector<std::uint8_t> bytes;
    std::string path;
};

/// A model as read from its file.
struct ModelAsset {
    std::vector<ModelNode> nodes;
    std::vector<ModelPrimitive> primitives;
    std::vector<ModelMaterial> materials; // the last one: glTF's default material
    std::vector<ModelImage> images;
    std::size_t triangle_count = 0;
};

/// The buffers a file names that are files beside it: its folder joined with each URI (as
/// decoded), in the order of its buffers; none for a .glb's own buffer or a data URI.
/// Throws std::runtime_error for a file cgltf cannot parse.
std::vector<std::string> model_buffer_paths(std::span<const std::uint8_t> file,
                                            const std::string& path);
/// The model in a file, with the buffers beside it as read (by the paths model_buffer_paths
/// gives). Throws std::runtime_error with what is wrong: it cannot be parsed or is not valid,
/// a buffer is missing or short, it has no triangles.
ModelAsset build_model(std::span<const std::uint8_t> file, const std::string& path,
                       const std::map<std::string, std::vector<std::uint8_t>>& buffers);

/// A sphere or an ellipsoid with an image over it, as a model (a body: the Moon): radii
/// right, front and up (globe_objects::SphereItem's), about its origin; the image (a file,
/// as the Host reads it) an equirectangular map, its longitudes -180 to 180 left to right
/// round its up axis (+Y), longitude 0 at its front (+Z) and 90 east at its left (+X), as
/// on the Earth seen from outside; its latitudes 90 to -90 top to bottom. SPHERE_COLUMNS x
/// SPHERE_ROWS quads, opaque, single-sided; lit, or not (unlit: the Sun). One node, whose
/// index (a pick's) is -1.
ModelAsset sphere_model(const std::array<double, 3>& radii, const std::string& image, bool lit);
/// What names such a model among the files (ModelPart::path): its image, radii and light;
/// not a file's path.
std::string sphere_model_key(const std::array<double, 3>& radii, const std::string& image,
                             bool lit);

/// A named node turned and moved (an articulation): heading, pitch and roll in degrees about
/// the node's own up (+Y), left (+X) and front (+Z) axes, as a model is turned (heading
/// turns the front to the right, pitch raises it, roll lowers the right side), after its own
/// rotation; offset added to its translation, in its parent's axes and units.
struct NodeMove {
    double heading = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
    std::array<double, 3> offset = {0.0, 0.0, 0.0};
};
using NodeMoves = std::map<std::string, NodeMove>;

/// Each node's transform from its own space into the model's, moved as moves say (by name;
/// names it does not have are ignored).
std::vector<Mat4> node_transforms(const ModelAsset& asset, const NodeMoves& moves);
/// The bounds (low, high) in the model's space of every primitive where the transforms put it.
std::array<Vec3, 2> model_bounds(const ModelAsset& asset, std::span<const Mat4> transforms);
/// The linear map from glTF's axes (+X left, +Y up, +Z front) to ECEF at a frame
/// (globe_volumes::local_frame, turned), times scale.
Mat3 model_axes(const globe_volumes::Frame& frame, double scale);
/// How many times larger than its scale a copy is drawn (model.vert's size_factor): enough
/// for its bounding sphere (radius metres at factor 1) to span minimum_pixels device pixels
/// (0: no minimum) at distance metres, in a view height pixels high whose half field of view
/// has the tangent tan_half_fov; at most largest.
double size_factor(double radius, double distance, double minimum_pixels, double largest,
                   double tan_half_fov, double height);

/// One copy of a model (an object's part). Owner: ModelSets. frame: where it stands, turned
/// (glTF's axes as model_axes says); height: its origin's geodetic height. maximum_scale: 0
/// for no limit. tint: multiplies its colours (alpha below 1: seen through).
class ModelPart : public globe_chunks::ChunkedSet {
public:
    ModelPart(globe_chunks::SetId id, std::string path, const globe_volumes::Frame& frame,
              double height, double scale, double minimum_pixel_size, double maximum_scale,
              const globe_device::Rgba& tint, NodeMoves moves);

    std::string path;
    Vec3 origin;
    Mat3 axes; // model_axes
    double height = 0.0;
    double scale = 1.0;
    double minimum_pixel_size = 0.0;
    double maximum_scale = 0.0;
    globe_device::Rgba tint = {1.0, 1.0, 1.0, 1.0};
    NodeMoves moves;
    /// A model made here, not read (sphere_model): path only names it.
    std::shared_ptr<const ModelAsset> made;
    // Placed once its file is read (ModelSets::choose)
    std::shared_ptr<const ModelAsset> asset;
    std::vector<Mat4> transforms; // node_transforms
    std::array<Vec3, 2> bounds;   // model_bounds
    double radius = 0.0;          // of its bounding sphere about the origin, at factor 1
    std::vector<float> rows;      // MODEL_INSTANCE_FLOATS for each node that draws
    std::vector<int> drawing;     // those nodes (ModelAsset::nodes)
    double factor = 1.0;          // the last frame's size_factor
    std::uint64_t poses = 0;      // move_to's (its group's instances are made again)

    bool translucent() const { return tint[3] < 1.0; }
    /// The largest size factor (maximum_scale / scale; infinity for none).
    double largest_factor() const;
    /// Place it with its file's model: the transforms, bounds and instance rows.
    void place(std::shared_ptr<const ModelAsset> model);
    /// Stand it somewhere else (an object given a new pose): its instance rows are made
    /// again, nothing else.
    void move_to(const globe_volumes::Frame& frame, double height);
    /// Its chunk (where it is, for culling) at a size factor.
    void resize(double size);

private:
    void make_rows();
};

/// A file and what is made from it, shared by the copies that show it.
struct ModelFile {
    struct Image {
        int state = IMAGE_NEW;
        globe_images::Pixels pixels; // decoded, until its texture is made
        int texture = 0;
    };
    std::string path;
    int state = FILE_NEW;
    std::string error;
    std::vector<std::uint8_t> bytes;                          // while reading
    std::map<std::string, std::vector<std::uint8_t>> buffers; // the buffers beside it
    std::size_t buffers_wanted = 0;
    std::shared_ptr<const ModelAsset> asset;
    std::vector<Image> images;
    std::vector<std::array<int, 2>> buffers_made; // a primitive's vertex and index buffers
    int generation = 0;                           // a new asset (the copies are placed again)
    long long reading = 0; // its reading for the program's scenes (ModelAssets::begin), or 0
};

/// The files parsed, which the scenes of a program share (the Qt views' QtLoader gives
/// them one): a file parsed for one scene is not read or parsed again for another while
/// any of them shows it, and scenes that want a file another one is reading wait for it.
/// On the thread the scenes run on.
class ModelAssets {
public:
    /// What a scene that waits for a file hears: its model, or why there is none; neither
    /// when the scene that read it stopped (the one waiting then reads it itself).
    using Waiter =
        std::function<void(const std::shared_ptr<const ModelAsset>&, const std::string& error)>;

    /// The file's model, while a scene has it; else nothing.
    std::shared_ptr<const ModelAsset> find(const std::string& path) const;
    /// A scene is to read the file: the reading's number (for done), or 0 when another
    /// scene reads it already, and `waiter` then hears what comes of that.
    long long begin(const std::string& path, Waiter waiter);
    /// What came of a reading (begin's number; another's is ignored): the model, or the error,
    /// or neither (the reading stopped). Kept, and handed to the scenes waiting.
    void done(const std::string& path, long long reading, std::shared_ptr<const ModelAsset> asset,
              const std::string& error);

private:
    struct Entry {
        std::weak_ptr<const ModelAsset> asset;
        long long reading = 0;
        std::vector<Waiter> waiting;
    };
    std::map<std::string, Entry> by_path_;
    long long next_reading_ = 1;
};

/// The copies of one file drawn together this frame: those with an opaque tint, or those
/// seen through; their instance buffers (one for each node that draws) are kept while the
/// same copies are drawn.
struct ModelGroup {
    std::vector<std::uint64_t> serials; // and each copy's poses
    int generation = -1;
    std::vector<int> buffers;
    int count = 0;
    Vec3 centre;
    double radius = 0.0;
    double nearest = 0.0; // view depths
    double farthest = 0.0;
    bool drawn = false; // this frame
};

/// All model copies of the scene, and their files. Owner: GlobeScene.
class ModelSets : public globe_chunks::ChunkedSets {
public:
    std::map<std::string, std::shared_ptr<ModelFile>> files; // by path
    // Images asked for: their file's path and the image's number
    std::map<globe_device::RequestId, std::pair<std::string, int>> requests;
    globe_device::RequestId next_request = REQUESTS;
    std::map<std::pair<std::string, bool>, ModelGroup> groups; // by path, seen through
    /// The files parsed that it shares with other scenes (none: its own only).
    std::shared_ptr<ModelAssets> assets;

    /// Also notes its file (one that failed is read again; a model made here is taken as
    /// it is, and only its images are read).
    void add(std::shared_ptr<globe_chunks::ChunkedSet> chunk_set) override;
    const ModelFile* file(const std::string& path) const;

    // the Host
    bool owns(globe_device::RequestId request_id) const;
    /// Read the files of the visible copies that are new, and ask for their images once
    /// they are parsed.
    void issue_requests(globe_device::Host& host);
    bool image_ready(globe_device::RequestId request_id, int width, int height,
                     std::span<const std::uint8_t> rgba);
    bool image_failed(globe_device::RequestId request_id);
    /// A file is being read, parsed or made.
    bool loading() const;

    // a frame
    /// Make the buffers and textures of the files parsed (textures fitted to the device's
    /// largest); a file is ready when it has them all.
    void upload(globe_device::RenderDevice& device);
    /// The shown copies, placed once their file is ready, and their chunks sized for the
    /// camera (the size factor).
    void choose(const globe_camera::GlobeCamera& camera, double centre_range) override;
    /// The culled copies grouped (ModelGroup), their instance buffers made, after
    /// begin_draws.
    void prepare(globe_device::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                 Vec3 eye, long long frame_no);
    /// Each group's draws of one layer (globe_meshes::LAYER_OPAQUE: opaque and masked
    /// primitives; LAYER_TRANSLUCENT: blended ones, and every primitive of a group seen
    /// through) into the depth slices it touches.
    void build_draws(const globe_camera::GlobeCamera& camera, Vec3 eye,
                     std::vector<globe_device::DepthSlice>& slices, double near_plane, int layer);
    /// The opaque groups' opaque and masked primitives, as shadow casters (after prepare).
    std::vector<globe_shadows::Caster> shadow_casters() const;

    // memory
    /// The files no copy uses any more, and the groups of files gone.
    void release_retired(globe_device::RenderDevice& device) override;
    /// Every buffer and texture is gone: they are made again (the images decoded again).
    void gpu_lost() override;

private:
    void start_build(const std::shared_ptr<ModelFile>& entry, globe_device::Host& host);
};

/// The model row floats of a draw (model.frag's Draw block, 32 to 39 and 56 to 63) for a
/// material: its base colour; alpha mode, cutoff, double-sided, unlit; emissive, textured;
/// the wrapping.
void material_row(globe_device::Row& row, const ModelMaterial& material, bool textured);

} // namespace mapglobe::globe_models
