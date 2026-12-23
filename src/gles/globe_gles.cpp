#include "gles/gles_shaders.hpp"

#include <mapglobe/gles/globe_gles.hpp>

#include <GLES3/gl3.h>
#include <algorithm>
#include <cstring>
#include <string_view>

namespace mapglobe::gles {

namespace gd = globe_device;

namespace {

constexpr int BLOCK_BYTES = 256; // a uniform block; also the largest offset alignment allowed
static_assert(gd::DRAW_UNIFORM_FLOATS * 4 == BLOCK_BYTES);
static_assert(gd::FRAME_UNIFORM_FLOATS * 4 == BLOCK_BYTES);
// The shadow pipelines push depths away by this many times their slope (against acne)
constexpr float SHADOW_SLOPE_BIAS = 1.5f;

// Where the shaders find their blocks and textures: the bindings in shaders/
constexpr GLuint BLOCK_FRAME = 0;
constexpr GLuint BLOCK_DRAW = 1;
constexpr GLuint BLOCK_SHADOW = 5;
constexpr int UNIT_UPLOAD = 0; // no shader reads it
constexpr int UNIT_TEXTURE = 2;
constexpr int UNIT_ATMOSPHERE = 3;
constexpr int UNIT_SHADOW = 4;
constexpr int UNIT_TABLE = 6;
constexpr int UNIT_DEPTH = 7;

struct NamedUnit {
    const char* name;
    int unit;
};
constexpr NamedUnit SAMPLERS[] = {
    {"tile_texture", UNIT_TEXTURE}, {"atlas", UNIT_TEXTURE},         {"base_texture", UNIT_TEXTURE},
    {"levels", UNIT_TEXTURE},       {"air_tables", UNIT_ATMOSPHERE}, {"shadow_map", UNIT_SHADOW},
    {"table", UNIT_TABLE},          {"scene_depth", UNIT_DEPTH},
};

/// One vertex input: instanced ones come from the instance buffer.
struct Attribute {
    int size;
    bool bytes; // unsigned bytes read as 0..1; else floats
    bool instanced;
    int stride;
    int offset;
};

constexpr int LINE_STRIDE = gd::LINE_INSTANCE_FLOATS * 4;
constexpr int POINT_STRIDE = gd::POINT_INSTANCE_FLOATS * 4;
constexpr int STAR_STRIDE = gd::STAR_INSTANCE_FLOATS * 4;
constexpr int MODEL_STRIDE = gd::MODEL_INSTANCE_FLOATS * 4;
constexpr int SURFACE_STRIDE = gd::SURFACE_VERTEX_FLOATS * 4;

enum Layout {
    LAYOUT_NONE,
    LAYOUT_SURFACE,
    LAYOUT_LINE,
    LAYOUT_BILLBOARD,
    LAYOUT_STARS,
    LAYOUT_MESH,
    LAYOUT_MODEL
};

constexpr Attribute floats(int size, int stride, int offset) {
    return {size, false, false, stride, offset};
}
constexpr Attribute per_instance(int size, int stride, int offset) {
    return {size, false, true, stride, offset};
}

// The inputs by location, from 0 on (the vertex shaders have them)
constexpr Attribute SURFACE_INPUTS[] = {floats(3, SURFACE_STRIDE, 0), floats(3, SURFACE_STRIDE, 12),
                                        floats(2, SURFACE_STRIDE, 24),
                                        floats(1, SURFACE_STRIDE, 32)};
// The instances start with a blank one: this segment is one stride in, the one before it at
// 0, the one after it two strides in.
constexpr Attribute LINE_INPUTS[] = {floats(2, 8, 0),
                                     per_instance(3, LINE_STRIDE, LINE_STRIDE),
                                     per_instance(3, LINE_STRIDE, LINE_STRIDE + 12),
                                     per_instance(3, LINE_STRIDE, LINE_STRIDE + 24),
                                     per_instance(3, LINE_STRIDE, LINE_STRIDE + 36),
                                     per_instance(2, LINE_STRIDE, LINE_STRIDE + 48),
                                     per_instance(3, LINE_STRIDE, 0),
                                     per_instance(3, LINE_STRIDE, 12),
                                     per_instance(3, LINE_STRIDE, 24),
                                     per_instance(3, LINE_STRIDE, 36),
                                     per_instance(3, LINE_STRIDE, 2 * LINE_STRIDE),
                                     per_instance(3, LINE_STRIDE, 2 * LINE_STRIDE + 12),
                                     per_instance(3, LINE_STRIDE, 2 * LINE_STRIDE + 24),
                                     per_instance(3, LINE_STRIDE, 2 * LINE_STRIDE + 36),
                                     per_instance(4, LINE_STRIDE, LINE_STRIDE + 56)};
constexpr Attribute BILLBOARD_INPUTS[] = {floats(2, 8, 0), per_instance(3, POINT_STRIDE, 0),
                                          per_instance(3, POINT_STRIDE, 12)};
constexpr Attribute STAR_INPUTS[] = {floats(2, 8, 0), per_instance(3, STAR_STRIDE, 0),
                                     per_instance(4, STAR_STRIDE, 12)};
constexpr Attribute MESH_INPUTS[] = {floats(3, gd::MESH_VERTEX_BYTES, 0),
                                     floats(3, gd::MESH_VERTEX_BYTES, 12),
                                     floats(3, gd::MESH_VERTEX_BYTES, 24),
                                     {4, true, false, gd::MESH_VERTEX_BYTES, 36},
                                     floats(1, gd::MESH_VERTEX_BYTES, 40)};
constexpr Attribute MODEL_INPUTS[] = {
    floats(3, gd::MODEL_VERTEX_BYTES, 0),  floats(3, gd::MODEL_VERTEX_BYTES, 12),
    floats(2, gd::MODEL_VERTEX_BYTES, 24), {4, true, false, gd::MODEL_VERTEX_BYTES, 32},
    per_instance(3, MODEL_STRIDE, 0),      per_instance(3, MODEL_STRIDE, 12),
    per_instance(3, MODEL_STRIDE, 24),     per_instance(3, MODEL_STRIDE, 36),
    per_instance(3, MODEL_STRIDE, 48),     per_instance(3, MODEL_STRIDE, 60),
    per_instance(3, MODEL_STRIDE, 72),     per_instance(4, MODEL_STRIDE, 84)};

std::span<const Attribute> inputs_of(int layout) {
    switch (layout) {
    case LAYOUT_SURFACE:
        return SURFACE_INPUTS;
    case LAYOUT_LINE:
        return LINE_INPUTS;
    case LAYOUT_BILLBOARD:
        return BILLBOARD_INPUTS;
    case LAYOUT_STARS:
        return STAR_INPUTS;
    case LAYOUT_MESH:
        return MESH_INPUTS;
    case LAYOUT_MODEL:
        return MODEL_INPUTS;
    default:
        return {};
    }
}

enum class Blend { none, alpha, add, premultiplied };

void set_blend(Blend blend) {
    if (blend == Blend::none) {
        glDisable(GL_BLEND);
        return;
    }
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    switch (blend) {
    case Blend::add: // the light added, the target's alpha kept
        glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case Blend::premultiplied:
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    default:
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
}

void set_on(GLenum what, bool on) {
    if (on) {
        glEnable(what);
    } else {
        glDisable(what);
    }
}

GLuint make_sampler(GLint min_filter, GLint mag_filter, GLint wrap, bool compare) {
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, min_filter);
    glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, mag_filter);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, wrap);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, wrap);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_R, wrap);
    if (compare) {
        glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    }
    return sampler;
}

/// A new texture, bound for its upload.
GLuint new_texture(GLenum target) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0 + UNIT_UPLOAD);
    glBindTexture(target, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    return texture;
}

GLuint make_depth_texture(int width, int height) {
    const GLuint texture = new_texture(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT,
                 GL_FLOAT, nullptr);
    return texture;
}

/// A framebuffer of one texture, or 0 where the driver cannot.
GLuint make_framebuffer(GLenum attachment, GLuint texture) {
    GLuint framebuffer = 0;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glDeleteFramebuffers(1, &framebuffer);
        return 0;
    }
    return framebuffer;
}

GLuint compile(GLenum stage, const std::string& name, std::string& error) {
    const char* text = shader_text(name);
    if (!text) {
        error = name + ": the shader is missing";
        return 0;
    }
    const GLuint shader = glCreateShader(stage);
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    return shader;
}

/// What the driver said of a shader that did not compile, or "".
std::string compile_error(GLuint shader, const std::string& name) {
    GLint done = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &done);
    if (done == GL_TRUE) {
        return "";
    }
    char log[2048] = "";
    glGetShaderInfoLog(shader, sizeof log, nullptr, log);
    return name + ": " + log + "\n";
}

std::string gl_text(GLenum name) {
    const GLubyte* text = glGetString(name);
    return text ? reinterpret_cast<const char*>(text) : "";
}

} // namespace

struct GlesRenderDevice::PipelineState {
    int pipeline;
    const char* vertex;
    const char* fragment;
    int layout;
    bool depth_test;
    bool depth_write;
    Blend blend;
    bool biased = false;
};

const GlesRenderDevice::PipelineState& GlesRenderDevice::pipeline_state(int pipeline) {
    static constexpr PipelineState STATES[] = {
        // Layers are drawn bottom to top on the same mesh (equal depth passes)
        {gd::PIPELINE_SURFACE, "surface", "surface", LAYOUT_SURFACE, true, true, Blend::alpha},
        {gd::PIPELINE_LINE, "line", "line", LAYOUT_LINE, true, false, Blend::alpha},
        {gd::PIPELINE_BILLBOARD, "billboard", "billboard", LAYOUT_BILLBOARD, true, false,
         Blend::alpha},
        {gd::PIPELINE_SKY, "sky", "sky", LAYOUT_NONE, false, false, Blend::none},
        {gd::PIPELINE_MESH, "mesh", "mesh", LAYOUT_MESH, true, true, Blend::alpha},
        {gd::PIPELINE_MESH_TRANSLUCENT, "mesh", "mesh", LAYOUT_MESH, true, false, Blend::alpha},
        {gd::PIPELINE_OVERLAY, "overlay", "overlay", LAYOUT_NONE, false, false, Blend::alpha},
        {gd::PIPELINE_STARS, "stars", "stars", LAYOUT_STARS, false, false, Blend::add},
        {gd::PIPELINE_SURFACE_SHADOW, "surface", "shadow", LAYOUT_SURFACE, true, true, Blend::none,
         true},
        {gd::PIPELINE_MESH_SHADOW, "mesh", "mesh_shadow", LAYOUT_MESH, true, true, Blend::none,
         true},
        {gd::PIPELINE_MODEL, "model", "model", LAYOUT_MODEL, true, true, Blend::alpha},
        {gd::PIPELINE_MODEL_TRANSLUCENT, "model", "model", LAYOUT_MODEL, true, false, Blend::alpha},
        {gd::PIPELINE_MODEL_SHADOW, "model", "shadow", LAYOUT_MODEL, true, true, Blend::none, true},
        {gd::PIPELINE_VOLUME, "volume", "volume", LAYOUT_NONE, false, false, Blend::premultiplied},
        {gd::PIPELINE_SURFACE_DEPTH, "surface", "shadow", LAYOUT_SURFACE, true, true, Blend::none},
        {gd::PIPELINE_MESH_DEPTH, "mesh", "mesh_shadow", LAYOUT_MESH, true, true, Blend::none},
        {gd::PIPELINE_MODEL_DEPTH, "model", "shadow", LAYOUT_MODEL, true, true, Blend::none},
        {gd::PIPELINE_RANGE, "range", "range", LAYOUT_NONE, false, false, Blend::none},
    };
    for (const PipelineState& state : STATES) {
        if (state.pipeline == pipeline) {
            return state;
        }
    }
    return STATES[0];
}

GlesRenderDevice::GlesRenderDevice() = default;

GlesRenderDevice::~GlesRenderDevice() {
    release();
}

bool GlesRenderDevice::attach(const std::string& backend, const std::string& device) {
    release();
    error.clear();
    caps_ = gd::DeviceCapabilities();
    caps_.backend = backend;
    caps_.device = device.empty() ? gl_text(GL_RENDERER) : device;
    caps_.device_type = "unknown";
    for (const char* software : {"SwiftShader", "llvmpipe", "Basic Render"}) {
        if (caps_.device.find(software) != std::string::npos) {
            caps_.device_type = "software";
        }
    }
    GLint size = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
    if (size <= 0) {
        error = "no OpenGL ES 3.0 context is current";
        return false;
    }
    caps_.max_texture_size = size;
    caps_.y_up_in_framebuffer = true;
    // The rest is in every OpenGL ES 3.0: 16-bit float textures filtered linearly, depth
    // textures and 3D textures, OpenGL's own clip space
    attached_ = true;

    glGenVertexArrays(1, &vertex_array_);
    glGenBuffers(1, &frame_buffer_);
    glGenBuffers(1, &draw_buffer_);
    glGenBuffers(1, &shadow_buffer_);
    mipmap_sampler_ = make_sampler(GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE, false);
    flat_sampler_ = make_sampler(GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE, false);
    repeat_sampler_ = make_sampler(GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, false);
    compare_sampler_ = make_sampler(GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE, true);
    nearest_sampler_ = make_sampler(GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);
    const std::uint8_t white[4] = {255, 255, 255, 255};
    white_ = new_texture(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    const std::uint8_t none[4] = {0, 0, 0, 255};
    blank_3d_ = new_texture(GL_TEXTURE_3D);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, none);
    const float far_depth = 1.0f;
    no_shadow_ = new_texture(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 1, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT,
                 &far_depth);
    // The globe is nothing without its surface; the others are made when first drawn
    return program_for(pipeline_state(gd::PIPELINE_SURFACE)) != 0;
}

void GlesRenderDevice::release() {
    if (attached_) {
        for (const auto& [handle, buffer] : buffers_) {
            glDeleteBuffers(1, &buffer.name);
        }
        for (const auto& [handle, texture] : textures_) {
            glDeleteFramebuffers(1, &texture.framebuffer); // 0 is passed over
            glDeleteTextures(1, &texture.name);
        }
        for (const auto& [name, program] : programs_) {
            glDeleteProgram(program);
        }
        for (const unsigned* buffer : {&frame_buffer_, &draw_buffer_, &shadow_buffer_}) {
            glDeleteBuffers(1, buffer);
        }
        glDeleteVertexArrays(1, &vertex_array_);
        for (const unsigned* sampler : {&mipmap_sampler_, &flat_sampler_, &repeat_sampler_,
                                        &compare_sampler_, &nearest_sampler_}) {
            glDeleteSamplers(1, sampler);
        }
        for (const unsigned* texture : {&white_, &blank_3d_, &no_shadow_}) {
            glDeleteTextures(1, texture);
        }
    }
    forget();
}

void GlesRenderDevice::forget() {
    buffers_.clear();
    textures_.clear();
    programs_.clear();
    frame_buffer_ = draw_buffer_ = shadow_buffer_ = vertex_array_ = 0;
    mipmap_sampler_ = flat_sampler_ = repeat_sampler_ = compare_sampler_ = nearest_sampler_ = 0;
    white_ = blank_3d_ = no_shadow_ = 0;
    enabled_attributes_ = 0;
    input_ = Input();
    attached_ = false;
}

unsigned GlesRenderDevice::program_for(const PipelineState& state) {
    const std::string key = std::string(state.vertex) + "+" + state.fragment;
    const auto found = programs_.find(key);
    if (found != programs_.end()) {
        return found->second;
    }
    const std::string vertex_name = std::string(state.vertex) + ".vert";
    const std::string fragment_name = std::string(state.fragment) + ".frag";
    // Both are handed over before either is asked about: a driver may compile them at once
    const GLuint vertex = compile(GL_VERTEX_SHADER, vertex_name, error);
    const GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_name, error);
    GLuint program = 0;
    if (vertex != 0 && fragment != 0) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            error = compile_error(vertex, vertex_name) + compile_error(fragment, fragment_name);
            if (error.empty()) {
                char log[2048] = "";
                glGetProgramInfoLog(program, sizeof log, nullptr, log);
                error = key + ": " + log;
            }
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(vertex); // with the program they are part of
    glDeleteShader(fragment);
    if (program != 0) {
        constexpr std::pair<const char*, GLuint> BLOCKS[] = {
            {"Frame", BLOCK_FRAME}, {"Draw", BLOCK_DRAW}, {"Shadow", BLOCK_SHADOW}};
        for (const auto& [name, binding] : BLOCKS) {
            const GLuint index = glGetUniformBlockIndex(program, name);
            if (index != GL_INVALID_INDEX) {
                glUniformBlockBinding(program, index, binding);
            }
        }
        glUseProgram(program);
        for (const NamedUnit& sampler : SAMPLERS) {
            const GLint location = glGetUniformLocation(program, sampler.name);
            if (location >= 0) {
                glUniform1i(location, sampler.unit);
            }
        }
    }
    programs_[key] = program;
    return program;
}

// ----------------------------------------------------------------- RenderDevice

int GlesRenderDevice::create_buffer(int kind, std::span<const std::uint8_t> data) {
    if (!attached_) {
        return 0;
    }
    Buffer buffer;
    buffer.index = kind == gd::BUFFER_INDEX || kind == gd::BUFFER_INDEX32;
    buffer.index32 = kind == gd::BUFFER_INDEX32;
    glGenBuffers(1, &buffer.name);
    // An index buffer is part of the vertex array bound: this device's own
    glBindVertexArray(vertex_array_);
    const GLenum target = buffer.index ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    glBindBuffer(target, buffer.name);
    glBufferData(target, static_cast<GLsizeiptr>(data.size()), data.data(), GL_STATIC_DRAW);
    input_ = Input();
    const int handle = next_handle_++;
    buffers_[handle] = buffer;
    return handle;
}

void GlesRenderDevice::destroy_buffer(int handle) {
    const auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        glDeleteBuffers(1, &it->second.name);
        buffers_.erase(it);
        input_ = Input();
    }
}

int GlesRenderDevice::add_texture(const Texture& texture) {
    const int handle = next_handle_++;
    textures_[handle] = texture;
    return handle;
}

int GlesRenderDevice::create_texture(int width, int height, std::span<const std::uint8_t> rgba,
                                     bool mipmaps) {
    if (!attached_) {
        return 0;
    }
    Texture texture{new_texture(GL_TEXTURE_2D), 0, width, height, mipmaps};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 rgba.data());
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    return add_texture(texture);
}

void GlesRenderDevice::update_texture(int handle, int x, int y, int width, int height,
                                      std::span<const std::uint8_t> rgba) {
    const Texture* texture = find_texture(handle);
    if (!texture) {
        return;
    }
    glActiveTexture(GL_TEXTURE0 + UNIT_UPLOAD);
    glBindTexture(GL_TEXTURE_2D, texture->name);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

int GlesRenderDevice::create_float_texture(int width, int height, std::span<const float> rgba) {
    if (!attached_) {
        return 0;
    }
    Texture texture{new_texture(GL_TEXTURE_2D), 0, width, height};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_FLOAT, rgba.data());
    return add_texture(texture);
}

int GlesRenderDevice::create_depth_target(int width, int height) {
    if (!attached_) {
        return 0;
    }
    Texture texture{make_depth_texture(width, height), 0, width, height};
    texture.depth = true;
    texture.framebuffer = make_framebuffer(GL_DEPTH_ATTACHMENT, texture.name);
    if (texture.framebuffer == 0) {
        glDeleteTextures(1, &texture.name);
        return 0;
    }
    return add_texture(texture);
}

int GlesRenderDevice::create_colour_target(int width, int height) {
    if (!attached_ || width < 1 || height < 1) {
        return 0;
    }
    Texture texture{new_texture(GL_TEXTURE_2D), 0, width, height};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    texture.framebuffer = make_framebuffer(GL_COLOR_ATTACHMENT0, texture.name);
    if (texture.framebuffer == 0) {
        glDeleteTextures(1, &texture.name);
        return 0;
    }
    return add_texture(texture);
}

int GlesRenderDevice::create_texture_3d(int width, int height, int depth,
                                        std::span<const std::uint8_t> rgba) {
    GLint most = 0;
    if (attached_) {
        glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &most);
    }
    if (width < 1 || height < 1 || depth < 1 || std::max({width, height, depth}) > most ||
        rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                           static_cast<std::size_t>(depth) * 4) {
        return 0;
    }
    Texture texture{new_texture(GL_TEXTURE_3D), 0, width, height};
    texture.volume = true;
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, width, height, depth, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 rgba.data());
    return add_texture(texture);
}

void GlesRenderDevice::destroy_texture(int handle) {
    const auto it = textures_.find(handle);
    if (it != textures_.end()) {
        glDeleteFramebuffers(1, &it->second.framebuffer);
        glDeleteTextures(1, &it->second.name);
        textures_.erase(it);
    }
}

const GlesRenderDevice::Texture* GlesRenderDevice::find_texture(int handle) const {
    const auto it = handle != 0 ? textures_.find(handle) : textures_.end();
    return it != textures_.end() ? &it->second : nullptr;
}

unsigned GlesRenderDevice::buffer_name(int handle) const {
    const auto it = buffers_.find(handle);
    return it != buffers_.end() ? it->second.name : 0;
}

// ----------------------------------------------------------------- drawing

void GlesRenderDevice::bind_texture(int unit, unsigned target, unsigned name, unsigned sampler) {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
    glBindTexture(target, name);
    glBindSampler(static_cast<GLuint>(unit), sampler);
}

void GlesRenderDevice::set_input(const Input& input) {
    if (input == input_) {
        return;
    }
    const std::span<const Attribute> attributes = inputs_of(input.layout);
    int bound = -1; // the buffer bound: 0 the vertices, 1 the instances
    for (std::size_t i = 0; i < attributes.size(); ++i) {
        const Attribute& a = attributes[i];
        const GLuint location = static_cast<GLuint>(i);
        if (bound != (a.instanced ? 1 : 0)) {
            bound = a.instanced ? 1 : 0;
            glBindBuffer(GL_ARRAY_BUFFER,
                         buffer_name(a.instanced ? input.instances : input.vertices));
        }
        if (static_cast<int>(i) >= enabled_attributes_) {
            glEnableVertexAttribArray(location);
        }
        glVertexAttribPointer(location, a.size, a.bytes ? GL_UNSIGNED_BYTE : GL_FLOAT,
                              a.bytes ? GL_TRUE : GL_FALSE, a.stride,
                              reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a.offset)));
        glVertexAttribDivisor(location, a.instanced ? 1 : 0);
    }
    for (int i = static_cast<int>(attributes.size()); i < enabled_attributes_; ++i) {
        glDisableVertexAttribArray(static_cast<GLuint>(i));
    }
    enabled_attributes_ = static_cast<int>(attributes.size());
    if (input.indices != 0) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer_name(input.indices));
    }
    input_ = input;
}

void GlesRenderDevice::render(const gd::Frame& frame, unsigned framebuffer, int width, int height) {
    if (!attached_ || frame.passes.empty()) {
        return;
    }
    // The screen's pass: its frame block, atmosphere and shadows are every pass's
    const gd::RenderPass* screen = &frame.passes.back();
    for (const gd::RenderPass& pass : frame.passes) {
        if (pass.target == 0) {
            screen = &pass;
        }
    }
    // The blocks: the frame's, the shadows' (all zero: none) and a slot for each draw
    std::array<float, BLOCK_BYTES / 4> block{};
    const auto upload_block = [&block](GLuint buffer, GLuint binding, const std::vector<float>& v) {
        block.fill(0.0f);
        std::copy_n(v.begin(), std::min(v.size(), block.size()), block.begin());
        glBindBufferBase(GL_UNIFORM_BUFFER, binding, buffer);
        glBufferData(GL_UNIFORM_BUFFER, BLOCK_BYTES, block.data(), GL_DYNAMIC_DRAW);
    };
    upload_block(frame_buffer_, BLOCK_FRAME, screen->frame_uniforms);
    upload_block(shadow_buffer_, BLOCK_SHADOW, screen->shadow_uniforms);
    rows_.clear();
    for (const gd::RenderPass& pass : frame.passes) {
        for (const gd::DepthSlice& slice : pass.slices) {
            const std::size_t at = rows_.size();
            const std::size_t bytes = slice.draws.size() * BLOCK_BYTES;
            rows_.resize(at + bytes);
            std::memcpy(rows_.data() + at, slice.draw_uniforms.data(),
                        std::min(bytes, slice.draw_uniforms.size() * sizeof(float)));
        }
    }
    if (!rows_.empty()) {
        glBindBuffer(GL_UNIFORM_BUFFER, draw_buffer_);
        glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(rows_.size()), rows_.data(),
                     GL_DYNAMIC_DRAW);
    }

    // The state every draw shares, whoever used the context since the last frame
    glBindVertexArray(vertex_array_);
    input_ = Input();
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_COVERAGE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glPolygonOffset(SHADOW_SLOPE_BIAS, 0.0f);
    const Texture* atmosphere = find_texture(screen->atmosphere);
    bind_texture(UNIT_ATMOSPHERE, GL_TEXTURE_2D, atmosphere ? atmosphere->name : white_,
                 flat_sampler_);
    const Texture* shadow_map = find_texture(screen->shadow_map);
    bind_texture(UNIT_SHADOW, GL_TEXTURE_2D,
                 shadow_map && shadow_map->depth ? shadow_map->name : no_shadow_, compare_sampler_);

    std::size_t slot = 0; // the slice's first draw's, over all passes
    for (const gd::RenderPass& pass : frame.passes) {
        const Texture* target = pass.target != 0 ? find_texture(pass.target) : nullptr;
        if (pass.target != 0 && (!target || target->framebuffer == 0)) {
            slot += pass.draw_count();
            continue;
        }
        const int pass_width = target ? target->width : width;
        const int pass_height = target ? target->height : height;
        glBindFramebuffer(GL_FRAMEBUFFER, target ? target->framebuffer : framebuffer);
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        const gd::Rgba& c = pass.clear_color;
        glClearColor(static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2]),
                     static_cast<float>(c[3]));
        const bool has_colour = !target || !target->depth;
        const bool has_depth = !target || target->depth;
        glClear((has_colour ? GL_COLOR_BUFFER_BIT : 0u) | (has_depth ? GL_DEPTH_BUFFER_BIT : 0u));
        for (const gd::DepthSlice& slice : pass.slices) {
            if (slice.clear_depth && pass.target == 0) {
                glDepthMask(GL_TRUE);
                glClear(GL_DEPTH_BUFFER_BIT);
            }
            const auto& port = slice.viewport;
            if (port[2] > 0.0 && port[3] > 0.0) {
                glViewport(static_cast<GLint>(port[0]), static_cast<GLint>(port[1]),
                           static_cast<GLsizei>(port[2]), static_cast<GLsizei>(port[3]));
            } else {
                glViewport(0, 0, pass_width, pass_height);
            }
            glDepthRangef(static_cast<float>(slice.depth_range[0]),
                          static_cast<float>(slice.depth_range[1]));
            run_draws(slice.draws, slot);
            slot += slice.draws.size();
        }
    }
    // Nothing of this device's stays bound for other code to change
    glBindVertexArray(0);
    for (const int unit : {UNIT_TEXTURE, UNIT_ATMOSPHERE, UNIT_SHADOW, UNIT_TABLE, UNIT_DEPTH}) {
        glBindSampler(static_cast<GLuint>(unit), 0);
    }
    glDepthMask(GL_TRUE);
    glDepthRangef(0.0f, 1.0f);
}

void GlesRenderDevice::run_draws(const std::vector<gd::DrawCommand>& draws,
                                 std::size_t first_slot) {
    const PipelineState* state = nullptr;
    int texture_bound = -1; // the last draw's, in this pipeline
    bool usable = false;    // its program is
    for (std::size_t i = 0; i < draws.size(); ++i) {
        const gd::DrawCommand& draw = draws[i];
        if (!state || draw.pipeline != state->pipeline) {
            state = &pipeline_state(draw.pipeline);
            texture_bound = -1;
            const unsigned program = program_for(*state);
            usable = program != 0;
            if (!usable) {
                continue;
            }
            glUseProgram(program);
            set_on(GL_DEPTH_TEST, state->depth_test);
            glDepthMask(state->depth_write ? GL_TRUE : GL_FALSE);
            set_blend(state->blend);
            set_on(GL_POLYGON_OFFSET_FILL, state->biased);
        }
        if (!usable) {
            continue;
        }
        const bool instanced = state->layout == LAYOUT_LINE || state->layout == LAYOUT_BILLBOARD ||
                               state->layout == LAYOUT_STARS || state->layout == LAYOUT_MODEL;
        const bool indexed = state->layout == LAYOUT_SURFACE || state->layout == LAYOUT_MESH ||
                             state->layout == LAYOUT_MODEL;
        if ((state->layout != LAYOUT_NONE && buffer_name(draw.vertex_buffer) == 0) ||
            (instanced && buffer_name(draw.instance_buffer) == 0) ||
            (indexed && buffer_name(draw.index_buffer) == 0)) {
            continue;
        }
        glBindBufferRange(GL_UNIFORM_BUFFER, BLOCK_DRAW, draw_buffer_,
                          static_cast<GLintptr>((first_slot + i) * BLOCK_BYTES), BLOCK_BYTES);
        // The draw's own textures
        switch (draw.pipeline) {
        case gd::PIPELINE_SURFACE:
        case gd::PIPELINE_BILLBOARD:
        case gd::PIPELINE_OVERLAY:
        case gd::PIPELINE_MODEL:
        case gd::PIPELINE_MODEL_TRANSLUCENT:
            if (draw.texture != texture_bound) {
                texture_bound = draw.texture;
                const Texture* texture = find_texture(draw.texture);
                const unsigned mipmapped =
                    state->layout == LAYOUT_MODEL ? repeat_sampler_ : mipmap_sampler_;
                bind_texture(UNIT_TEXTURE, GL_TEXTURE_2D, texture ? texture->name : white_,
                             texture && texture->mipmaps ? mipmapped : flat_sampler_);
            }
            break;
        case gd::PIPELINE_VOLUME: {
            const Texture* values = find_texture(draw.texture);
            const Texture* table = find_texture(draw.table_texture);
            bind_texture(UNIT_TEXTURE, GL_TEXTURE_3D,
                         values && values->volume ? values->name : blank_3d_, flat_sampler_);
            bind_texture(UNIT_TABLE, GL_TEXTURE_2D, table ? table->name : white_, flat_sampler_);
            [[fallthrough]];
        }
        case gd::PIPELINE_RANGE: {
            const Texture* depth = find_texture(draw.depth_texture);
            bind_texture(UNIT_DEPTH, GL_TEXTURE_2D, depth ? depth->name : white_, nearest_sampler_);
            break;
        }
        default:
            break;
        }
        set_input({state->layout, state->layout != LAYOUT_NONE ? draw.vertex_buffer : 0,
                   instanced ? draw.instance_buffer : 0, indexed ? draw.index_buffer : 0});
        if (indexed) {
            // The tiles' indices are uint16; an image's or a grid's in the air, the meshes'
            // and the models' uint32
            const GLenum type =
                buffers_.at(draw.index_buffer).index32 || state->layout != LAYOUT_SURFACE
                    ? GL_UNSIGNED_INT
                    : GL_UNSIGNED_SHORT;
            if (instanced) {
                glDrawElementsInstanced(GL_TRIANGLES, draw.index_count, type, nullptr,
                                        draw.instance_count);
            } else {
                glDrawElements(GL_TRIANGLES, draw.index_count, type, nullptr);
            }
        } else if (instanced) {
            glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, draw.instance_count);
        } else if (draw.pipeline == gd::PIPELINE_OVERLAY || draw.pipeline == gd::PIPELINE_VOLUME) {
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); // a rectangle
        } else {
            glDrawArrays(GL_TRIANGLES, 0, 3); // the whole view
        }
    }
}

} // namespace mapglobe::gles
