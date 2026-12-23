// The RenderDevice on OpenGL ES 3.0, which is WebGL 2 in a browser: the same pipelines, the
// same shaders and the same pictures as the QRhi device's (mapglobe/qt/globe_rhi.hpp),
// without Qt.
//
// The program makes the context and has it current in every call, the destructor included.
// Between two frames other code may use the context: each frame sets all the state it needs.

#pragma once

#include <mapglobe/core/globe_device.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::gles {

class GlesRenderDevice : public globe_device::RenderDevice {
public:
    GlesRenderDevice();
    ~GlesRenderDevice() override;
    GlesRenderDevice(const GlesRenderDevice&) = delete;
    GlesRenderDevice& operator=(const GlesRenderDevice&) = delete;

    /// Start on the current context. backend and device: what capabilities() says of it
    /// ("" for device: the driver's own name). False, with error set, when the context
    /// cannot draw the globe.
    bool attach(const std::string& backend = "OpenGL ES", const std::string& device = "");
    /// Delete everything made; attach() starts again.
    void release();
    /// The context is lost, and all that was made with it: forget it, without a GL call.
    void forget();
    bool is_attached() const { return attached_; }

    /// Draw a frame into a framebuffer (0: the context's own) of this many pixels.
    void render(const globe_device::Frame& frame, unsigned framebuffer, int width, int height);

    /// What went wrong last (a shader the driver refuses, say), or "".
    std::string error;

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

private:
    struct Buffer {
        unsigned name = 0;
        bool index = false;
        bool index32 = false;
    };
    struct Texture {
        unsigned name = 0;
        unsigned framebuffer = 0; // a target's
        int width = 0;
        int height = 0;
        bool mipmaps = false;
        bool depth = false;  // a depth target
        bool volume = false; // a 3D texture
    };
    /// The vertex input set now, so that layers on one mesh set it once.
    struct Input {
        int layout = -1;
        int vertices = 0;
        int instances = 0;
        int indices = 0;
        bool operator==(const Input&) const = default;
    };
    struct PipelineState;

    bool attached_ = false;
    globe_device::DeviceCapabilities caps_;
    int next_handle_ = 1;
    std::map<int, Buffer> buffers_;
    std::map<int, Texture> textures_;
    std::map<std::string, unsigned> programs_; // by their shaders' names; 0: it failed
    unsigned frame_buffer_ = 0;                // the uniform blocks
    unsigned draw_buffer_ = 0;
    unsigned shadow_buffer_ = 0;
    unsigned vertex_array_ = 0;
    unsigned mipmap_sampler_ = 0; // mipmaps, clamped
    unsigned flat_sampler_ = 0;   // no mipmaps, clamped
    unsigned repeat_sampler_ = 0; // mipmaps, repeated (models)
    unsigned compare_sampler_ = 0;
    unsigned nearest_sampler_ = 0;
    unsigned white_ = 0;     // where a texture is missing
    unsigned blank_3d_ = 0;  // no value
    unsigned no_shadow_ = 0; // the far depth
    std::vector<std::uint8_t> rows_;
    int enabled_attributes_ = 0;
    Input input_;

    static const PipelineState& pipeline_state(int pipeline);
    unsigned program_for(const PipelineState& state);
    const Texture* find_texture(int handle) const;
    unsigned buffer_name(int handle) const;
    void bind_texture(int unit, unsigned target, unsigned name, unsigned sampler);
    void set_input(const Input& input);
    void run_draws(const std::vector<globe_device::DrawCommand>& draws, std::size_t first_slot);
    int add_texture(const Texture& texture);
};

} // namespace mapglobe::gles
