// GlobeRhi: the RenderDevice on Qt RHI. The only part
// that touches QRhi. It makes no decisions: it maps handles to
// QRhi resources and runs the draw lists.
//
// Per-draw uniforms live in one dynamic uniform buffer of 256-byte slots, bound with a
// dynamic offset per draw, so a frame needs one buffer update however many draws it has.
// The buffer grows when a frame has more draws than it has slots (a low, tilted view on a
// wide screen has about 5,000); the bindings that use it follow by themselves (QRhi notices
// a rebuilt buffer). Shader resource bindings are cached per texture.
//
// Every srb also binds the pass's atmosphere (RenderPass::atmosphere, a float texture) at
// 3, for both stages, or the white pixel when there is none. When it changes, the srbs are
// brought up to date in place (updateResources: the layout stays, so the pipelines made with
// the first ones still fit).
//
// A destroyed buffer or texture is deleted a frame later, not at once: the update batch
// may still hold its upload (the surface evicts tiles in the frame that uploaded them), and
// QRhi runs that batch only when a frame takes it and ends. Deleting it under the batch
// had Direct3D 11 write into freed memory.
//
// A pass's depth slices are drawn inside one QRhi pass: each slice sets the viewport's
// depth range, and a slice that asks for a depth clear gets a full-screen draw that writes
// the far depth (QRhi has no clear inside a pass, and a second pass would lose the
// multisampled colour).
//
// Shadow maps: a depth target is a depth texture with a render target of its
// own, drawn into by the two shadow pipelines (the surface's and the meshes' vertex shaders,
// shadow.frag writing nothing), each slice in its viewport. Every srb of the screen's
// pipelines binds the pass's shadow map at 4, sampled with comparison, and the Shadow block
// at 5; with no map, a 1 x 1 depth texture cleared once. The shadow pipelines' srb binds
// only the frame and draw blocks, so no pass samples the texture it draws into.
//
// Volumes: the volume pipeline's srbs bind, besides the frame and draw blocks, the values'
// 3D texture at 2 (linear, clamped on all three axes), the colour table at 6 and the depth
// target the camera's depth pass drew at 7 (nearest, without comparison: the shader reads
// it with texelFetch), one srb for each three; a texture the draw does not have is the
// white pixel there (a depth of 1: nothing stops the rays).
//
// The camera's depth pass draws with the depth pipelines: the shadow pipelines without
// their slope bias, into depth targets of the same format. The range image: a colour
// target is an RGBA8 texture with a render target of its own and no depth buffer, drawn
// into only by the range pipeline (range.frag), made with the first colour target from a
// 1 x 1 one kept for its pass descriptor; its srbs bind the frame and draw blocks and, at 7,
// the depth target the draw reads (nearest, without comparison), one srb a depth target.
//
// The shaders are compiled in (Qt resources under /mapglobe/shaders), from the GLSL
// sources in shaders/.

#pragma once

#include <mapglobe/core/globe_device.hpp>

#include <array>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

class QRhi;
class QRhiBuffer;
class QRhiCommandBuffer;
class QRhiGraphicsPipeline;
class QRhiRenderPassDescriptor;
class QRhiRenderTarget;
class QRhiResource;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;
class QRhiTextureRenderTarget;

namespace mapglobe::qt {

constexpr int SLOT_BYTES = 256;  // >= QRhi::ubufAlignment() on every backend
constexpr int DRAW_SLOTS = 4096; // draws per pass at first (1 MB of uniforms)

/// Owner: GlobeView. Attached to a QRhi in QRhiWidget::initialize().
class RhiRenderDevice : public globe_device::RenderDevice {
public:
    RhiRenderDevice();
    ~RhiRenderDevice() override;
    RhiRenderDevice(const RhiRenderDevice&) = delete;
    RhiRenderDevice& operator=(const RhiRenderDevice&) = delete;

    std::string error; // why attach() failed

    bool is_attached() const { return rhi_ != nullptr; }
    /// Create the fixed resources and pipelines. Returns false on failure (see error).
    bool attach(QRhi* rhi, QRhiRenderPassDescriptor* render_pass, int sample_count);
    /// Destroy everything (QRhiWidget::releaseResources, or a new QRhi).
    void release();

    // RenderDevice
    const globe_device::DeviceCapabilities& capabilities() const override { return caps_; }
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

    /// Run the frame's passes into the render target.
    void render(QRhiCommandBuffer* cb, QRhiRenderTarget* render_target,
                const globe_device::Frame& frame);

    /// The texture behind a handle (nullptr: none), to read it back (a colour target's, or
    /// in tests).
    QRhiTexture* texture_of(int handle) const;

private:
    QRhi* rhi_ = nullptr;
    globe_device::DeviceCapabilities caps_;
    int next_handle_ = 1;
    std::map<int, QRhiBuffer*> buffers_;
    std::map<int, QRhiTexture*> textures_;
    std::map<int, QRhiShaderResourceBindings*> srbs_;
    std::set<int> index32_;   // handles of uint32 index buffers
    std::set<int> mipmapped_; // textures with mipmaps (imagery)
    QRhiResourceUpdateBatch* updates_ = nullptr;
    std::vector<QRhiResource*> doomed_; // destroyed since a frame last took the batch
    std::vector<QRhiResource*> dying_;  // destroyed before that: deleted when the next frame
                                        // takes the batch (the one that took it has ended)
    QRhiBuffer* frame_buffer_ = nullptr;
    QRhiBuffer* draw_buffer_ = nullptr;
    int draw_slots_ = DRAW_SLOTS; // the draw buffer's slots: one a draw
    QRhiSampler* sampler_ = nullptr;      // textures with mipmaps
    QRhiSampler* flat_sampler_ = nullptr; // textures without (the atlas): OpenGL calls a
                                          // mipmap filter on those incomplete
    QRhiTexture* layout_texture_ = nullptr;   // white: binding 2 when a draw has no texture,
                                              // binding 3 when the pass has no atmosphere
    QRhiTexture* atmosphere_ = nullptr;       // what every srb binds at 3 now
    struct TextureTarget {
        QRhiTextureRenderTarget* target = nullptr;
        QRhiRenderPassDescriptor* pass = nullptr;
    };
    std::map<int, TextureTarget> depth_targets_;  // by their textures' handles
    std::map<int, TextureTarget> colour_targets_; // the same
    int depth_format_ = 0;                     // QRhiTexture::Format of depth targets
    QRhiTexture* no_shadow_ = nullptr;         // 1 x 1, cleared once: at 4 without a map
    TextureTarget no_shadow_target_;           // its pass descriptor: the shadow pipelines'
    bool no_shadow_cleared_ = false;
    QRhiTexture* shadow_map_ = nullptr;        // what every screen srb binds at 4 now
    QRhiSampler* compare_sampler_ = nullptr;
    QRhiBuffer* shadow_buffer_ = nullptr;      // the Shadow block, at 5
    QRhiShaderResourceBindings* shadow_srb_ = nullptr; // the shadow pipelines': 0 and 1 only
    QRhiGraphicsPipeline* surface_shadow_pipeline_ = nullptr;
    QRhiGraphicsPipeline* mesh_shadow_pipeline_ = nullptr;
    // The camera's depth pass's: the same without the bias
    QRhiGraphicsPipeline* surface_depth_pipeline_ = nullptr;
    QRhiGraphicsPipeline* mesh_depth_pipeline_ = nullptr;
    QRhiGraphicsPipeline* model_depth_pipeline_ = nullptr;
    // The range image's: the pipeline, made with the first colour target; the 1 x 1 target
    // whose pass descriptor it was made with; the layout's srb and one srb a depth target
    QRhiGraphicsPipeline* range_pipeline_ = nullptr;
    QRhiTexture* range_layout_texture_ = nullptr;
    TextureTarget range_layout_target_;
    QRhiShaderResourceBindings* range_layout_srb_ = nullptr;
    std::map<int, QRhiShaderResourceBindings*> range_srbs_;
    // Each pipeline whose shaders read their bindings from other registers (D3D11) has srbs
    // of its own: when a draw sets the srb the draw before it set, only with another
    // offset, QRhi's D3D11 backend binds the uniform buffers again but not the textures, so
    // a shader that reads a texture the one before did not would read none. The surface
    // has layout_srb_ (no texture) and one srb a texture (srbs_); the symbols (overlay and
    // billboards) symbol_srb_ and the atlas's own; the lines, the sky, the stars and the
    // meshes one each, without a texture at 2.
    QRhiShaderResourceBindings* layout_srb_ = nullptr;
    QRhiShaderResourceBindings* symbol_srb_ = nullptr;
    QRhiShaderResourceBindings* line_srb_ = nullptr;
    QRhiShaderResourceBindings* sky_srb_ = nullptr;
    QRhiShaderResourceBindings* stars_srb_ = nullptr;
    QRhiShaderResourceBindings* mesh_srb_ = nullptr; // both mesh pipelines' (the same shaders)
    // The models' (lit_mesh): model_srb_ without a texture (the white pixel), and one srb a
    // texture with repeat_sampler_ (glTF repeats by default; model.frag clamps and mirrors)
    QRhiShaderResourceBindings* model_srb_ = nullptr;
    std::map<int, QRhiShaderResourceBindings*> model_srbs_;
    QRhiSampler* repeat_sampler_ = nullptr;
    QRhiShaderResourceBindings* clear_srb_ = nullptr;
    // Volumes: their srbs by (values, table, depth) handles, the layout's, and a 1 x 1 x 1
    // texture for its values
    std::map<std::tuple<int, int, int>, QRhiShaderResourceBindings*> volume_srbs_;
    QRhiShaderResourceBindings* volume_layout_srb_ = nullptr;
    QRhiTexture* blank_3d_ = nullptr;
    QRhiSampler* volume_sampler_ = nullptr; // linear, clamped on three axes
    QRhiSampler* depth_sampler_ = nullptr;  // nearest, no comparison
    QRhiGraphicsPipeline* volume_pipeline_ = nullptr;
    QRhiGraphicsPipeline* surface_pipeline_ = nullptr;
    QRhiGraphicsPipeline* line_pipeline_ = nullptr;
    QRhiGraphicsPipeline* billboard_pipeline_ = nullptr;
    QRhiGraphicsPipeline* overlay_pipeline_ = nullptr;
    QRhiGraphicsPipeline* sky_pipeline_ = nullptr;
    QRhiGraphicsPipeline* stars_pipeline_ = nullptr;
    QRhiGraphicsPipeline* mesh_pipeline_ = nullptr;
    QRhiGraphicsPipeline* mesh_translucent_pipeline_ = nullptr;
    QRhiGraphicsPipeline* model_pipeline_ = nullptr;
    QRhiGraphicsPipeline* model_translucent_pipeline_ = nullptr;
    QRhiGraphicsPipeline* model_shadow_pipeline_ = nullptr;
    QRhiGraphicsPipeline* clear_pipeline_ = nullptr;

    QRhiResourceUpdateBatch* batch();
    static void delete_all(std::vector<QRhiResource*>& resources);
    int new_handle() { return next_handle_++; }
    QRhiShaderResourceBindings* make_srb(QRhiTexture* texture, QRhiSampler* sampler);
    /// An srb's bindings: the frame and draw blocks, the texture at 2 (none: the lines'),
    /// the atmosphere at 3, the shadow map at 4 and the Shadow block at 5.
    void set_bindings(QRhiShaderResourceBindings* srb, QRhiTexture* texture,
                      QRhiSampler* sampler) const;
    /// Bind these textures at 3 and 4 in every srb (nullptr: the white pixel, the 1 x 1
    /// depth texture).
    void bind_textures(QRhiTexture* atmosphere, QRhiTexture* shadow_map);
    /// A depth texture with its render target, of depth_format_.
    std::pair<QRhiTexture*, TextureTarget> make_depth_target(int width, int height);
    /// The srb of a texture, or this one if there is no such texture.
    QRhiShaderResourceBindings* srb_for(int texture_handle,
                                        QRhiShaderResourceBindings* without_texture);
    /// The models' srb of a texture (model_srb_ for none).
    QRhiShaderResourceBindings* model_srb_for(int texture_handle);
    /// A volume draw's srb, made the first time.
    QRhiShaderResourceBindings* volume_srb_for(const globe_device::DrawCommand& draw);
    /// The textures of a volume srb's handles (values, table, depth), or the blank ones.
    std::array<QRhiTexture*, 3> volume_textures(const std::tuple<int, int, int>& handles) const;
    QRhiShaderResourceBindings* make_volume_srb(const std::array<QRhiTexture*, 3>& textures);
    /// A volume srb's bindings: the frame and draw blocks, the values at 2, the atmosphere
    /// at 3, the table at 6 and the depth at 7.
    void set_volume_bindings(QRhiShaderResourceBindings* srb,
                             const std::array<QRhiTexture*, 3>& textures) const;
    /// The volume pipeline, where the device has 3D textures.
    bool make_volume_pipeline(QRhiRenderPassDescriptor* render_pass, int sample_count);
    /// Slots in the draw buffer for this many draws. False if it could not grow: it keeps
    /// the slots it had.
    bool make_draw_room(std::size_t draws);
    QRhiGraphicsPipeline* make_pipeline(const char* name, QRhiRenderPassDescriptor* render_pass,
                                        int sample_count, const char* fragment_name = nullptr);
    /// The shadow and depth pipelines, for depth targets of depth_format_.
    bool make_shadow_pipelines(QRhiRenderPassDescriptor* render_pass);
    /// An RGBA8 texture with its render target, without a depth buffer.
    std::pair<QRhiTexture*, TextureTarget> make_colour_target(int width, int height);
    /// The range pipeline (with its layout target and srb), the first time.
    bool make_range_pipeline();
    /// An srb of the range pipeline: the blocks, and this depth texture at 7.
    QRhiShaderResourceBindings* make_range_srb(QRhiTexture* depth);
    /// A range draw's srb, made the first time.
    QRhiShaderResourceBindings* range_srb_for(int depth_handle);
    /// viewport: x, y (from the bottom left), width, height, in the target's pixels.
    void run_draws(QRhiCommandBuffer* cb, const std::vector<globe_device::DrawCommand>& draws,
                   int first_slot, int count, const std::array<double, 4>& viewport,
                   const std::array<double, 2>& depth_range);
};

} // namespace mapglobe::qt
