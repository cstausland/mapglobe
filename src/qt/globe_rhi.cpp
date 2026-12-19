#include <mapglobe/qt/globe_rhi.hpp>

#include <QColor>
#include <QFile>
#include <QImage>
#include <QtCore/qfloat16.h>
#include <algorithm>
#include <cstring>
#include <tuple>
#include <rhi/qrhi.h>

namespace mapglobe::qt {

namespace gd = globe_device;

namespace {

constexpr int DRAW_BLOCK_BYTES = gd::DRAW_UNIFORM_FLOATS * 4;
constexpr int LINE_STRIDE = gd::LINE_INSTANCE_FLOATS * 4;   // bytes per line instance
constexpr int POINT_STRIDE = gd::POINT_INSTANCE_FLOATS * 4; // bytes per point instance
constexpr int STAR_STRIDE = gd::STAR_INSTANCE_FLOATS * 4;   // bytes per star instance
constexpr int MODEL_STRIDE = gd::MODEL_INSTANCE_FLOATS * 4; // bytes per model instance
// The shadow pipelines push depths away by this many times their slope (against acne)
constexpr float SHADOW_SLOPE_BIAS = 1.5f;

QShader load_shader(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QShader::fromSerialized(file.readAll());
}

QRhiShaderResourceBinding::StageFlags both_stages() {
    return QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage;
}

/// Blending by alpha: layers drawn bottom to top, lines, symbols and translucent meshes.
QRhiGraphicsPipeline::TargetBlend alpha_blend() {
    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    return blend;
}

/// lit_mesh's vertices (position, normal, texture coordinates, colour) and instances
/// (model.vert).
QRhiVertexInputLayout model_layout() {
    QRhiVertexInputLayout layout;
    layout.setBindings(
        {{gd::MODEL_VERTEX_BYTES}, {MODEL_STRIDE, QRhiVertexInputBinding::PerInstance}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                          {0, 1, QRhiVertexInputAttribute::Float3, 12},
                          {0, 2, QRhiVertexInputAttribute::Float2, 24},
                          {0, 3, QRhiVertexInputAttribute::UNormByte4, 32},
                          {1, 4, QRhiVertexInputAttribute::Float3, 0},
                          {1, 5, QRhiVertexInputAttribute::Float3, 12},
                          {1, 6, QRhiVertexInputAttribute::Float3, 24},
                          {1, 7, QRhiVertexInputAttribute::Float3, 36},
                          {1, 8, QRhiVertexInputAttribute::Float3, 48},
                          {1, 9, QRhiVertexInputAttribute::Float3, 60},
                          {1, 10, QRhiVertexInputAttribute::Float3, 72},
                          {1, 11, QRhiVertexInputAttribute::Float4, 84}});
    return layout;
}

QImage rgba_image(std::span<const std::uint8_t> rgba, int width, int height) {
    // A copy: the bytes are the core's and may go away before the upload is made.
    return QImage(rgba.data(), width, height, width * 4, QImage::Format_RGBA8888).copy();
}

} // namespace

RhiRenderDevice::RhiRenderDevice() = default;

RhiRenderDevice::~RhiRenderDevice() {
    release();
}

QRhiResourceUpdateBatch* RhiRenderDevice::batch() {
    if (!updates_) {
        updates_ = rhi_->nextResourceUpdateBatch();
    }
    return updates_;
}

void RhiRenderDevice::delete_all(std::vector<QRhiResource*>& resources) {
    for (QRhiResource* resource : resources) {
        delete resource;
    }
    resources.clear();
}

QRhiGraphicsPipeline* RhiRenderDevice::make_pipeline(const char* name,
                                                     QRhiRenderPassDescriptor* render_pass,
                                                     int sample_count, const char* fragment_name) {
    const QString base = QStringLiteral(":/mapglobe/shaders/");
    const QShader vertex =
        load_shader(base + QString::fromLatin1(name) + QStringLiteral(".vert.qsb"));
    const QShader fragment =
        load_shader(base + QString::fromLatin1(fragment_name ? fragment_name : name) +
                    QStringLiteral(".frag.qsb"));
    if (!vertex.isValid() || !fragment.isValid()) {
        error = std::string(name) + " shaders missing";
        return nullptr;
    }
    QRhiGraphicsPipeline* pipeline = rhi_->newGraphicsPipeline();
    pipeline->setShaderStages(
        {{QRhiShaderStage::Vertex, vertex}, {QRhiShaderStage::Fragment, fragment}});
    pipeline->setRenderPassDescriptor(render_pass);
    pipeline->setSampleCount(sample_count);
    return pipeline;
}

bool RhiRenderDevice::attach(QRhi* rhi, QRhiRenderPassDescriptor* render_pass, int sample_count) {
    rhi_ = rhi;
    caps_ = gd::DeviceCapabilities();
    caps_.backend = rhi->backendName();
    const QRhiDriverInfo info = rhi->driverInfo();
    caps_.device = info.deviceName.toStdString();
    switch (info.deviceType) {
    case QRhiDriverInfo::IntegratedDevice:
        caps_.device_type = "integrated";
        break;
    case QRhiDriverInfo::DiscreteDevice:
        caps_.device_type = "discrete";
        break;
    case QRhiDriverInfo::ExternalDevice:
        caps_.device_type = "external";
        break;
    case QRhiDriverInfo::VirtualDevice:
        caps_.device_type = "virtual";
        break;
    case QRhiDriverInfo::CpuDevice:
        caps_.device_type = "software";
        break;
    default:
        caps_.device_type = "unknown";
    }
    caps_.max_texture_size = rhi->resourceLimit(QRhi::TextureSizeMax);
    caps_.float_textures = rhi->isTextureFormatSupported(QRhiTexture::RGBA16F);
    caps_.y_up_in_framebuffer = rhi->isYUpInFramebuffer();
    caps_.textures_3d = rhi->isFeatureSupported(QRhi::ThreeDimensionalTextures);
    caps_.depth_targets = false;
    for (const QRhiTexture::Format format :
         {QRhiTexture::D32F, QRhiTexture::D24, QRhiTexture::D16}) {
        if (rhi->isTextureFormatSupported(format)) {
            depth_format_ = format;
            caps_.depth_targets = true;
            break;
        }
    }
    const QMatrix4x4 correction = rhi->clipSpaceCorrMatrix();
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            caps_.clip_correction.m[r][c] = correction(r, c);
        }
    }

    frame_buffer_ = rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, SLOT_BYTES);
    frame_buffer_->create();
    draw_slots_ = DRAW_SLOTS;
    draw_buffer_ =
        rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, SLOT_BYTES * DRAW_SLOTS);
    draw_buffer_->create();
    sampler_ = rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
                               QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    sampler_->create();
    flat_sampler_ = rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                    QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    flat_sampler_->create();
    repeat_sampler_ = rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
                                      QRhiSampler::Repeat, QRhiSampler::Repeat);
    repeat_sampler_->create();
    layout_texture_ = rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1));
    layout_texture_->create();
    QImage white(1, 1, QImage::Format_RGBA8888);
    white.fill(QColor(255, 255, 255));
    batch()->uploadTexture(layout_texture_, white);
    atmosphere_ = layout_texture_;
    // Shadow maps: sampled with comparison, linearly (four texels at once where the GPU
    // can); without one, a 1 x 1 depth texture, cleared by the first frame. Its pass
    // descriptor stays for the shadow pipelines, which every depth target's fits.
    compare_sampler_ = rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                       QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    compare_sampler_->setTextureCompareOp(QRhiSampler::LessOrEqual);
    compare_sampler_->create();
    // Depth targets read as values (the volumes' and the range image's)
    depth_sampler_ = rhi->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                                     QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    depth_sampler_->create();
    shadow_buffer_ = rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, SLOT_BYTES);
    shadow_buffer_->create();
    shadow_map_ = layout_texture_;
    if (caps_.depth_targets) {
        std::tie(no_shadow_, no_shadow_target_) = make_depth_target(1, 1);
        shadow_map_ = no_shadow_;
    }
    no_shadow_cleared_ = false;
    shadow_srb_ = rhi->newShaderResourceBindings();
    shadow_srb_->setBindings(
        {QRhiShaderResourceBinding::uniformBuffer(0, both_stages(), frame_buffer_),
         QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, both_stages(), draw_buffer_,
                                                                   DRAW_BLOCK_BYTES)});
    shadow_srb_->create();
    layout_srb_ = make_srb(layout_texture_, flat_sampler_);
    symbol_srb_ = make_srb(layout_texture_, flat_sampler_);
    line_srb_ = make_srb(nullptr, nullptr);
    sky_srb_ = make_srb(nullptr, nullptr);
    stars_srb_ = make_srb(nullptr, nullptr);
    mesh_srb_ = make_srb(nullptr, nullptr);
    model_srb_ = make_srb(layout_texture_, flat_sampler_);
    clear_srb_ = rhi->newShaderResourceBindings();
    clear_srb_->create();
    const QRhiGraphicsPipeline::TargetBlend blend = alpha_blend();

    // Surface: indexed triangles with one texture; layers are drawn bottom to top on the
    // same mesh (equal depth passes), blended by their opacity and the fade beyond the Web
    // Mercator limit.
    surface_pipeline_ = make_pipeline("surface", render_pass, sample_count);
    if (!surface_pipeline_) {
        return false;
    }
    {
        QRhiVertexInputLayout layout;
        layout.setBindings({{gd::SURFACE_VERTEX_FLOATS * 4}});
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                              {0, 1, QRhiVertexInputAttribute::Float3, 12},
                              {0, 2, QRhiVertexInputAttribute::Float2, 24},
                              {0, 3, QRhiVertexInputAttribute::Float, 32}});
        surface_pipeline_->setVertexInputLayout(layout);
    }
    surface_pipeline_->setShaderResourceBindings(layout_srb_);
    surface_pipeline_->setDepthTest(true);
    surface_pipeline_->setDepthWrite(true);
    surface_pipeline_->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    surface_pipeline_->setTargetBlends({blend});
    if (!surface_pipeline_->create()) {
        error = "could not create the surface pipeline";
        return false;
    }

    // Polyline: a triangle strip of four corners, once per segment; blended and
    // depth-tested, without depth writes. Bindings: the corners, then the instance buffer
    // three times (this segment, the one before, the one after; see run_draws).
    line_pipeline_ = make_pipeline("line", render_pass, sample_count);
    if (!line_pipeline_) {
        return false;
    }
    {
        QRhiVertexInputLayout layout;
        layout.setBindings({{8},
                            {LINE_STRIDE, QRhiVertexInputBinding::PerInstance},
                            {LINE_STRIDE, QRhiVertexInputBinding::PerInstance},
                            {LINE_STRIDE, QRhiVertexInputBinding::PerInstance}});
        // The corner; this segment's start and end (high and low parts), distances and
        // measures; the start and end of the segments before and after (line.vert).
        std::vector<QRhiVertexInputAttribute> attributes = {
            {0, 0, QRhiVertexInputAttribute::Float2, 0}};
        for (int k = 0; k < 4; ++k) {
            attributes.push_back(
                {1, 1 + k, QRhiVertexInputAttribute::Float3, static_cast<quint32>(12 * k)});
        }
        attributes.push_back({1, 5, QRhiVertexInputAttribute::Float2, 48});
        attributes.push_back({1, 14, QRhiVertexInputAttribute::Float4, 56});
        for (const auto& [binding, first] : {std::pair{2, 6}, std::pair{3, 10}}) {
            for (int k = 0; k < 4; ++k) {
                attributes.push_back({binding, first + k, QRhiVertexInputAttribute::Float3,
                                      static_cast<quint32>(12 * k)});
            }
        }
        layout.setAttributes(attributes.begin(), attributes.end());
        line_pipeline_->setVertexInputLayout(layout);
    }
    line_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    line_pipeline_->setShaderResourceBindings(line_srb_);
    line_pipeline_->setDepthTest(true);
    line_pipeline_->setDepthWrite(false);
    line_pipeline_->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    line_pipeline_->setTargetBlends({blend});
    if (!line_pipeline_->create()) {
        error = "could not create the line pipeline";
        return false;
    }

    // Billboard: four corners once per point, with the atlas page as its texture.
    // Blended and depth-tested, without depth writes, like lines.
    billboard_pipeline_ = make_pipeline("billboard", render_pass, sample_count);
    if (!billboard_pipeline_) {
        return false;
    }
    {
        QRhiVertexInputLayout layout;
        layout.setBindings({{8}, {POINT_STRIDE, QRhiVertexInputBinding::PerInstance}});
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                              {1, 1, QRhiVertexInputAttribute::Float3, 0},
                              {1, 2, QRhiVertexInputAttribute::Float3, 12}});
        billboard_pipeline_->setVertexInputLayout(layout);
    }
    billboard_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    billboard_pipeline_->setShaderResourceBindings(symbol_srb_);
    billboard_pipeline_->setDepthTest(true);
    billboard_pipeline_->setDepthWrite(false);
    billboard_pipeline_->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    billboard_pipeline_->setTargetBlends({blend});
    if (!billboard_pipeline_->create()) {
        error = "could not create the billboard pipeline";
        return false;
    }

    // Sky: a full-screen triangle from the vertex index, without depth test, depth writes
    // or blending.
    sky_pipeline_ = make_pipeline("sky", render_pass, sample_count);
    if (!sky_pipeline_) {
        return false;
    }
    sky_pipeline_->setVertexInputLayout(QRhiVertexInputLayout());
    sky_pipeline_->setShaderResourceBindings(sky_srb_);
    sky_pipeline_->setDepthTest(false);
    sky_pipeline_->setDepthWrite(false);
    if (!sky_pipeline_->create()) {
        error = "could not create the sky pipeline";
        return false;
    }

    // Stars: four corners once per star, their light added to the sky (the colour is
    // added, the target's alpha kept), without depth test or depth writes.
    stars_pipeline_ = make_pipeline("stars", render_pass, sample_count);
    if (!stars_pipeline_) {
        return false;
    }
    {
        QRhiVertexInputLayout layout;
        layout.setBindings({{8}, {STAR_STRIDE, QRhiVertexInputBinding::PerInstance}});
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                              {1, 1, QRhiVertexInputAttribute::Float3, 0},
                              {1, 2, QRhiVertexInputAttribute::Float4, 12}});
        stars_pipeline_->setVertexInputLayout(layout);
    }
    stars_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    stars_pipeline_->setShaderResourceBindings(stars_srb_);
    stars_pipeline_->setDepthTest(false);
    stars_pipeline_->setDepthWrite(false);
    {
        QRhiGraphicsPipeline::TargetBlend add;
        add.enable = true;
        add.srcColor = QRhiGraphicsPipeline::One;
        add.dstColor = QRhiGraphicsPipeline::One;
        add.srcAlpha = QRhiGraphicsPipeline::Zero;
        add.dstAlpha = QRhiGraphicsPipeline::One;
        stars_pipeline_->setTargetBlends({add});
    }
    if (!stars_pipeline_->create()) {
        error = "could not create the stars pipeline";
        return false;
    }

    // Overlay: an image in screen pixels from the atlas, blended, without depth test.
    overlay_pipeline_ = make_pipeline("overlay", render_pass, sample_count);
    if (!overlay_pipeline_) {
        return false;
    }
    overlay_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    overlay_pipeline_->setVertexInputLayout(QRhiVertexInputLayout());
    overlay_pipeline_->setShaderResourceBindings(symbol_srb_);
    overlay_pipeline_->setDepthTest(false);
    overlay_pipeline_->setDepthWrite(false);
    overlay_pipeline_->setTargetBlends({blend});
    if (!overlay_pipeline_->create()) {
        error = "could not create the overlay pipeline";
        return false;
    }

    // color_mesh: indexed triangles, both sides drawn, blended; depth writes on (opaque)
    // or off (translucent and on the ground).
    for (const bool depth_write : {true, false}) {
        QRhiGraphicsPipeline* pipeline = make_pipeline("mesh", render_pass, sample_count);
        if (!pipeline) {
            return false;
        }
        QRhiVertexInputLayout layout;
        layout.setBindings({{gd::MESH_VERTEX_BYTES}});
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                              {0, 1, QRhiVertexInputAttribute::Float3, 12},
                              {0, 2, QRhiVertexInputAttribute::Float3, 24},
                              {0, 3, QRhiVertexInputAttribute::UNormByte4, 36},
                              {0, 4, QRhiVertexInputAttribute::Float, 40}});
        pipeline->setVertexInputLayout(layout);
        pipeline->setShaderResourceBindings(mesh_srb_);
        pipeline->setCullMode(QRhiGraphicsPipeline::None);
        pipeline->setDepthTest(true);
        pipeline->setDepthWrite(depth_write);
        pipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        pipeline->setTargetBlends({blend});
        if (!pipeline->create()) {
            delete pipeline;
            error = "could not create the mesh pipeline";
            return false;
        }
        (depth_write ? mesh_pipeline_ : mesh_translucent_pipeline_) = pipeline;
    }

    // lit_mesh (glTF models): indexed triangles drawn once per copy, both sides (model.frag
    // leaves out the backs of single-sided materials), blended; depth writes on (opaque and
    // masked) or off (blended, or a copy seen through).
    for (const bool depth_write : {true, false}) {
        QRhiGraphicsPipeline* pipeline = make_pipeline("model", render_pass, sample_count);
        if (!pipeline) {
            return false;
        }
        pipeline->setVertexInputLayout(model_layout());
        pipeline->setShaderResourceBindings(model_srb_);
        pipeline->setCullMode(QRhiGraphicsPipeline::None);
        pipeline->setDepthTest(true);
        pipeline->setDepthWrite(depth_write);
        pipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        pipeline->setTargetBlends({blend});
        if (!pipeline->create()) {
            delete pipeline;
            error = "could not create the model pipeline";
            return false;
        }
        (depth_write ? model_pipeline_ : model_translucent_pipeline_) = pipeline;
    }

    // A full-screen triangle that writes the far depth and no colour: clears depth between
    // two depth slices (depth_clear.vert).
    clear_pipeline_ = make_pipeline("depth_clear", render_pass, sample_count);
    if (!clear_pipeline_) {
        return false;
    }
    clear_pipeline_->setVertexInputLayout(QRhiVertexInputLayout());
    clear_pipeline_->setShaderResourceBindings(clear_srb_);
    clear_pipeline_->setDepthTest(true);
    clear_pipeline_->setDepthWrite(true);
    clear_pipeline_->setDepthOp(QRhiGraphicsPipeline::Always);
    QRhiGraphicsPipeline::TargetBlend no_colour;
    no_colour.colorWrite = {};
    clear_pipeline_->setTargetBlends({no_colour});
    if (!clear_pipeline_->create()) {
        error = "could not create the depth clear pipeline";
        return false;
    }
    if (caps_.depth_targets && !make_shadow_pipelines(no_shadow_target_.pass)) {
        return false;
    }
    if (caps_.textures_3d && !make_volume_pipeline(render_pass, sample_count)) {
        return false;
    }
    return true;
}

bool RhiRenderDevice::make_volume_pipeline(QRhiRenderPassDescriptor* render_pass,
                                           int sample_count) {
    volume_sampler_ = rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                       QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge,
                                       QRhiSampler::ClampToEdge);
    volume_sampler_->create();
    blank_3d_ = rhi_->newTexture(QRhiTexture::RGBA8, 1, 1, 1, 1, QRhiTexture::ThreeDimensional);
    blank_3d_->create();
    const std::uint8_t none[4] = {0, 0, 0, 255}; // no value
    batch()->uploadTexture(blank_3d_, QRhiTextureUploadDescription(QRhiTextureUploadEntry(
                                          0, 0, QRhiTextureSubresourceUploadDescription(none, 4))));
    volume_layout_srb_ = make_volume_srb(volume_textures({0, 0, 0}));
    // A rectangle from the vertex index; the colour the ray gathered is premultiplied
    volume_pipeline_ = make_pipeline("volume", render_pass, sample_count);
    if (!volume_pipeline_) {
        return false;
    }
    volume_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    volume_pipeline_->setVertexInputLayout(QRhiVertexInputLayout());
    volume_pipeline_->setShaderResourceBindings(volume_layout_srb_);
    volume_pipeline_->setDepthTest(false);
    volume_pipeline_->setDepthWrite(false);
    QRhiGraphicsPipeline::TargetBlend premultiplied;
    premultiplied.enable = true;
    premultiplied.srcColor = QRhiGraphicsPipeline::One;
    premultiplied.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    premultiplied.srcAlpha = QRhiGraphicsPipeline::One;
    premultiplied.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    volume_pipeline_->setTargetBlends({premultiplied});
    if (!volume_pipeline_->create()) {
        error = "could not create the volume pipeline";
        return false;
    }
    return true;
}

void RhiRenderDevice::set_volume_bindings(QRhiShaderResourceBindings* srb,
                                          const std::array<QRhiTexture*, 3>& textures) const {
    const auto [values, table, depth] = textures;
    srb->setBindings(
        {QRhiShaderResourceBinding::uniformBuffer(0, both_stages(), frame_buffer_),
         QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, both_stages(), draw_buffer_,
                                                                   DRAW_BLOCK_BYTES),
         QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage,
                                                   values, volume_sampler_),
         QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage,
                                                   atmosphere_, flat_sampler_),
         QRhiShaderResourceBinding::sampledTexture(6, QRhiShaderResourceBinding::FragmentStage,
                                                   table, flat_sampler_),
         QRhiShaderResourceBinding::sampledTexture(7, QRhiShaderResourceBinding::FragmentStage,
                                                   depth, depth_sampler_)});
}

QRhiShaderResourceBindings*
RhiRenderDevice::make_volume_srb(const std::array<QRhiTexture*, 3>& textures) {
    QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
    set_volume_bindings(srb, textures);
    srb->create();
    return srb;
}

std::array<QRhiTexture*, 3>
RhiRenderDevice::volume_textures(const std::tuple<int, int, int>& handles) const {
    auto texture_or = [&](int handle, QRhiTexture* none) {
        const auto it = handle != 0 ? textures_.find(handle) : textures_.end();
        return it != textures_.end() ? it->second : none;
    };
    const auto [values, table, depth] = handles;
    return {texture_or(values, blank_3d_), texture_or(table, layout_texture_),
            texture_or(depth, layout_texture_)};
}

QRhiShaderResourceBindings* RhiRenderDevice::volume_srb_for(const gd::DrawCommand& draw) {
    const auto key = std::make_tuple(draw.texture, draw.table_texture, draw.depth_texture);
    const auto found = volume_srbs_.find(key);
    if (found != volume_srbs_.end()) {
        return found->second;
    }
    QRhiShaderResourceBindings* srb = make_volume_srb(volume_textures(key));
    volume_srbs_[key] = srb;
    return srb;
}

std::pair<QRhiTexture*, RhiRenderDevice::TextureTarget>
RhiRenderDevice::make_depth_target(int width, int height) {
    QRhiTexture* texture = rhi_->newTexture(static_cast<QRhiTexture::Format>(depth_format_),
                                            QSize(width, height), 1, QRhiTexture::RenderTarget);
    texture->create();
    QRhiTextureRenderTargetDescription description;
    description.setDepthTexture(texture);
    TextureTarget made;
    made.target = rhi_->newTextureRenderTarget(description);
    made.pass = made.target->newCompatibleRenderPassDescriptor();
    made.target->setRenderPassDescriptor(made.pass);
    made.target->create();
    return {texture, made};
}

bool RhiRenderDevice::make_shadow_pipelines(QRhiRenderPassDescriptor* render_pass) {
    // Depth only: the surface's, the meshes' and the models' vertices as their pipelines place
    // them (from the sun, or from the camera); both sides. The shadow pipelines push depths
    // away a little where they slope, against shadow acne; the depth pipelines do not.
    for (const bool biased : {true, false}) {
        for (const bool mesh : {false, true}) {
            QRhiGraphicsPipeline* pipeline = make_pipeline(mesh ? "mesh" : "surface", render_pass,
                                                           1, mesh ? "mesh_shadow" : "shadow");
            if (!pipeline) {
                return false;
            }
            QRhiVertexInputLayout layout;
            if (mesh) {
                layout.setBindings({{gd::MESH_VERTEX_BYTES}});
                layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                      {0, 1, QRhiVertexInputAttribute::Float3, 12},
                                      {0, 2, QRhiVertexInputAttribute::Float3, 24},
                                      {0, 3, QRhiVertexInputAttribute::UNormByte4, 36},
                                      {0, 4, QRhiVertexInputAttribute::Float, 40}});
            } else {
                layout.setBindings({{gd::SURFACE_VERTEX_FLOATS * 4}});
                layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                      {0, 1, QRhiVertexInputAttribute::Float3, 12},
                                      {0, 2, QRhiVertexInputAttribute::Float2, 24},
                                      {0, 3, QRhiVertexInputAttribute::Float, 32}});
            }
            pipeline->setVertexInputLayout(layout);
            pipeline->setShaderResourceBindings(shadow_srb_);
            pipeline->setCullMode(QRhiGraphicsPipeline::None);
            pipeline->setDepthTest(true);
            pipeline->setDepthWrite(true);
            pipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
            if (biased) {
                pipeline->setSlopeScaledDepthBias(SHADOW_SLOPE_BIAS);
            }
            if (!pipeline->create()) {
                delete pipeline;
                error = "could not create the shadow pipelines";
                return false;
            }
            if (mesh) {
                (biased ? mesh_shadow_pipeline_ : mesh_depth_pipeline_) = pipeline;
            } else {
                (biased ? surface_shadow_pipeline_ : surface_depth_pipeline_) = pipeline;
            }
        }
        // The models' copies, as model.vert places them
        QRhiGraphicsPipeline* pipeline = make_pipeline("model", render_pass, 1, "shadow");
        if (!pipeline) {
            return false;
        }
        pipeline->setVertexInputLayout(model_layout());
        pipeline->setShaderResourceBindings(shadow_srb_);
        pipeline->setCullMode(QRhiGraphicsPipeline::None);
        pipeline->setDepthTest(true);
        pipeline->setDepthWrite(true);
        pipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        if (biased) {
            pipeline->setSlopeScaledDepthBias(SHADOW_SLOPE_BIAS);
        }
        if (!pipeline->create()) {
            delete pipeline;
            error = "could not create the shadow pipelines";
            return false;
        }
        (biased ? model_shadow_pipeline_ : model_depth_pipeline_) = pipeline;
    }
    return true;
}

std::pair<QRhiTexture*, RhiRenderDevice::TextureTarget>
RhiRenderDevice::make_colour_target(int width, int height) {
    QRhiTexture* texture =
        rhi_->newTexture(QRhiTexture::RGBA8, QSize(width, height), 1,
                         QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource);
    if (!texture->create()) {
        delete texture;
        return {nullptr, TextureTarget()};
    }
    QRhiTextureRenderTargetDescription description{QRhiColorAttachment(texture)};
    TextureTarget made;
    made.target = rhi_->newTextureRenderTarget(description);
    made.pass = made.target->newCompatibleRenderPassDescriptor();
    made.target->setRenderPassDescriptor(made.pass);
    made.target->create();
    return {texture, made};
}

QRhiShaderResourceBindings* RhiRenderDevice::make_range_srb(QRhiTexture* depth) {
    QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
    srb->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, both_stages(), frame_buffer_),
                      QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                          1, both_stages(), draw_buffer_, DRAW_BLOCK_BYTES),
                      QRhiShaderResourceBinding::sampledTexture(
                          7, QRhiShaderResourceBinding::FragmentStage, depth, depth_sampler_)});
    srb->create();
    return srb;
}

bool RhiRenderDevice::make_range_pipeline() {
    if (range_pipeline_) {
        return true;
    }
    if (!range_layout_texture_) {
        std::tie(range_layout_texture_, range_layout_target_) = make_colour_target(1, 1);
        if (!range_layout_texture_) {
            error = "could not create a colour target";
            return false;
        }
    }
    if (!range_layout_srb_) {
        range_layout_srb_ = make_range_srb(layout_texture_);
    }
    // A full-screen triangle from the vertex index, writing each pixel as it is
    QRhiGraphicsPipeline* pipeline = make_pipeline("range", range_layout_target_.pass, 1);
    if (!pipeline) {
        return false;
    }
    pipeline->setVertexInputLayout(QRhiVertexInputLayout());
    pipeline->setShaderResourceBindings(range_layout_srb_);
    pipeline->setDepthTest(false);
    pipeline->setDepthWrite(false);
    if (!pipeline->create()) {
        delete pipeline;
        error = "could not create the range pipeline";
        return false;
    }
    range_pipeline_ = pipeline;
    return true;
}

QRhiShaderResourceBindings* RhiRenderDevice::range_srb_for(int depth_handle) {
    const auto found = range_srbs_.find(depth_handle);
    if (found != range_srbs_.end()) {
        return found->second;
    }
    const auto texture = textures_.find(depth_handle);
    if (texture == textures_.end()) {
        return range_layout_srb_; // the white pixel: a depth of 1, nothing drawn
    }
    QRhiShaderResourceBindings* srb = make_range_srb(texture->second);
    range_srbs_[depth_handle] = srb;
    return srb;
}

void RhiRenderDevice::release() {
    if (updates_) {
        updates_->release();
        updates_ = nullptr;
    }
    delete_all(doomed_);
    delete_all(dying_);
    for (auto& [handle, srb] : srbs_) {
        delete srb;
    }
    for (auto& [handle, srb] : model_srbs_) {
        delete srb;
    }
    model_srbs_.clear();
    for (auto& [key, srb] : volume_srbs_) {
        delete srb;
    }
    volume_srbs_.clear();
    for (auto& [handle, buffer] : buffers_) {
        delete buffer;
    }
    for (auto& [handle, texture] : textures_) {
        delete texture;
    }
    for (auto& [handle, target] : depth_targets_) {
        delete target.target;
        delete target.pass;
    }
    depth_targets_.clear();
    for (auto& [handle, target] : colour_targets_) {
        delete target.target;
        delete target.pass;
    }
    colour_targets_.clear();
    for (auto& [handle, srb] : range_srbs_) {
        delete srb;
    }
    range_srbs_.clear();
    srbs_.clear();
    buffers_.clear();
    textures_.clear();
    index32_.clear();
    mipmapped_.clear();
    // QRhi resources are deleted with delete (their destructors call destroy()).
    QRhiResource* resources[] = {clear_pipeline_,
                                 clear_srb_,
                                 mesh_pipeline_,
                                 mesh_translucent_pipeline_,
                                 sky_pipeline_,
                                 stars_pipeline_,
                                 billboard_pipeline_,
                                 overlay_pipeline_,
                                 line_pipeline_,
                                 line_srb_,
                                 surface_pipeline_,
                                 layout_srb_,
                                 symbol_srb_,
                                 sky_srb_,
                                 stars_srb_,
                                 mesh_srb_,
                                 surface_shadow_pipeline_,
                                 mesh_shadow_pipeline_,
                                 surface_depth_pipeline_,
                                 mesh_depth_pipeline_,
                                 model_depth_pipeline_,
                                 range_pipeline_,
                                 range_layout_srb_,
                                 range_layout_target_.target,
                                 range_layout_target_.pass,
                                 range_layout_texture_,
                                 shadow_srb_,
                                 no_shadow_target_.target,
                                 no_shadow_target_.pass,
                                 no_shadow_,
                                 compare_sampler_,
                                 shadow_buffer_,
                                 layout_texture_,
                                 sampler_,
                                 flat_sampler_,
                                 draw_buffer_,
                                 frame_buffer_,
                                 model_pipeline_,
                                 model_translucent_pipeline_,
                                 model_shadow_pipeline_,
                                 model_srb_,
                                 repeat_sampler_,
                                 volume_pipeline_,
                                 volume_layout_srb_,
                                 blank_3d_,
                                 volume_sampler_,
                                 depth_sampler_};
    for (QRhiResource* resource : resources) {
        delete resource;
    }
    volume_pipeline_ = nullptr;
    volume_layout_srb_ = nullptr;
    blank_3d_ = nullptr;
    volume_sampler_ = nullptr;
    depth_sampler_ = nullptr;
    model_pipeline_ = nullptr;
    model_translucent_pipeline_ = nullptr;
    model_shadow_pipeline_ = nullptr;
    model_srb_ = nullptr;
    repeat_sampler_ = nullptr;
    surface_shadow_pipeline_ = nullptr;
    mesh_shadow_pipeline_ = nullptr;
    surface_depth_pipeline_ = nullptr;
    mesh_depth_pipeline_ = nullptr;
    model_depth_pipeline_ = nullptr;
    range_pipeline_ = nullptr;
    range_layout_srb_ = nullptr;
    range_layout_target_ = TextureTarget();
    range_layout_texture_ = nullptr;
    shadow_srb_ = nullptr;
    no_shadow_target_ = TextureTarget();
    no_shadow_ = nullptr;
    no_shadow_cleared_ = false;
    shadow_map_ = nullptr;
    compare_sampler_ = nullptr;
    shadow_buffer_ = nullptr;
    clear_pipeline_ = nullptr;
    clear_srb_ = nullptr;
    mesh_pipeline_ = nullptr;
    mesh_translucent_pipeline_ = nullptr;
    sky_pipeline_ = nullptr;
    stars_pipeline_ = nullptr;
    billboard_pipeline_ = nullptr;
    overlay_pipeline_ = nullptr;
    line_pipeline_ = nullptr;
    line_srb_ = nullptr;
    surface_pipeline_ = nullptr;
    layout_srb_ = nullptr;
    symbol_srb_ = nullptr;
    sky_srb_ = nullptr;
    stars_srb_ = nullptr;
    mesh_srb_ = nullptr;
    layout_texture_ = nullptr;
    atmosphere_ = nullptr;
    sampler_ = nullptr;
    flat_sampler_ = nullptr;
    draw_buffer_ = nullptr;
    frame_buffer_ = nullptr;
    rhi_ = nullptr;
}

// ----------------------------------------------------------------- RenderDevice

int RhiRenderDevice::create_buffer(int kind, std::span<const std::uint8_t> data) {
    const QRhiBuffer::UsageFlags usage = kind == gd::BUFFER_INDEX || kind == gd::BUFFER_INDEX32
                                             ? QRhiBuffer::IndexBuffer
                                             : QRhiBuffer::VertexBuffer;
    QRhiBuffer* buffer =
        rhi_->newBuffer(QRhiBuffer::Immutable, usage, static_cast<quint32>(data.size()));
    buffer->create();
    batch()->uploadStaticBuffer(buffer, data.data());
    const int handle = new_handle();
    buffers_[handle] = buffer;
    if (kind == gd::BUFFER_INDEX32) {
        index32_.insert(handle);
    }
    return handle;
}

void RhiRenderDevice::destroy_buffer(int handle) {
    index32_.erase(handle);
    const auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        doomed_.push_back(it->second); // its upload may still be in the batch
        buffers_.erase(it);
    }
}

int RhiRenderDevice::create_texture(int width, int height, std::span<const std::uint8_t> rgba,
                                    bool mipmaps) {
    QRhiTexture* texture =
        mipmaps ? rhi_->newTexture(QRhiTexture::RGBA8, QSize(width, height), 1,
                                   QRhiTexture::MipMapped | QRhiTexture::UsedWithGenerateMips)
                : rhi_->newTexture(QRhiTexture::RGBA8, QSize(width, height));
    texture->create();
    QRhiResourceUpdateBatch* updates = batch();
    updates->uploadTexture(texture, rgba_image(rgba, width, height));
    if (mipmaps) {
        updates->generateMips(texture);
    }
    const int handle = new_handle();
    textures_[handle] = texture;
    if (mipmaps) {
        mipmapped_.insert(handle);
    }
    return handle;
}

void RhiRenderDevice::update_texture(int handle, int x, int y, int width, int height,
                                     std::span<const std::uint8_t> rgba) {
    const auto it = textures_.find(handle);
    if (it == textures_.end()) {
        return;
    }
    QRhiTextureSubresourceUploadDescription region(rgba_image(rgba, width, height));
    region.setDestinationTopLeft(QPoint(x, y));
    batch()->uploadTexture(it->second,
                           QRhiTextureUploadDescription(QRhiTextureUploadEntry(0, 0, region)));
}

int RhiRenderDevice::create_float_texture(int width, int height, std::span<const float> rgba) {
    QRhiTexture* texture = rhi_->newTexture(QRhiTexture::RGBA16F, QSize(width, height));
    texture->create();
    std::vector<qfloat16> halves(rgba.size());
    qFloatToFloat16(halves.data(), rgba.data(), static_cast<qsizetype>(rgba.size()));
    // The description copies the bytes
    const QRhiTextureSubresourceUploadDescription pixels(
        halves.data(), static_cast<quint32>(halves.size() * sizeof(qfloat16)));
    batch()->uploadTexture(texture,
                           QRhiTextureUploadDescription(QRhiTextureUploadEntry(0, 0, pixels)));
    const int handle = new_handle();
    textures_[handle] = texture;
    return handle;
}

int RhiRenderDevice::create_depth_target(int width, int height) {
    if (!caps_.depth_targets) {
        return 0;
    }
    const auto [texture, target] = make_depth_target(width, height);
    const int handle = new_handle();
    textures_[handle] = texture;
    depth_targets_[handle] = target;
    return handle;
}

int RhiRenderDevice::create_colour_target(int width, int height) {
    if (width < 1 || height < 1 || !make_range_pipeline()) {
        return 0;
    }
    const auto [texture, target] = make_colour_target(width, height);
    if (!texture) {
        return 0;
    }
    const int handle = new_handle();
    textures_[handle] = texture;
    colour_targets_[handle] = target;
    return handle;
}

int RhiRenderDevice::create_texture_3d(int width, int height, int depth,
                                       std::span<const std::uint8_t> rgba) {
    if (!caps_.textures_3d || width < 1 || height < 1 || depth < 1 ||
        rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                           static_cast<std::size_t>(depth) * 4) {
        return 0;
    }
    QRhiTexture* texture = rhi_->newTexture(QRhiTexture::RGBA8, width, height, depth, 1,
                                            QRhiTexture::ThreeDimensional);
    if (!texture->create()) {
        delete texture;
        return 0;
    }
    // A slice is a layer; the descriptions copy the bytes
    const std::size_t slice =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    std::vector<QRhiTextureUploadEntry> entries;
    entries.reserve(static_cast<std::size_t>(depth));
    for (int z = 0; z < depth; ++z) {
        entries.emplace_back(
            z, 0,
            QRhiTextureSubresourceUploadDescription(
                rgba.data() + static_cast<std::size_t>(z) * slice, static_cast<quint32>(slice)));
    }
    QRhiTextureUploadDescription description;
    description.setEntries(entries.begin(), entries.end());
    batch()->uploadTexture(texture, description);
    const int handle = new_handle();
    textures_[handle] = texture;
    return handle;
}

void RhiRenderDevice::destroy_texture(int handle) {
    mipmapped_.erase(handle);
    for (auto it = volume_srbs_.begin(); it != volume_srbs_.end();) {
        const auto& [values, table, depth] = it->first;
        if (values == handle || table == handle || depth == handle) {
            doomed_.push_back(it->second);
            it = volume_srbs_.erase(it);
        } else {
            ++it;
        }
    }
    const auto srb = srbs_.find(handle);
    if (srb != srbs_.end()) {
        doomed_.push_back(srb->second);
        srbs_.erase(srb);
    }
    const auto model_srb = model_srbs_.find(handle);
    if (model_srb != model_srbs_.end()) {
        doomed_.push_back(model_srb->second);
        model_srbs_.erase(model_srb);
    }
    const auto range_srb = range_srbs_.find(handle);
    if (range_srb != range_srbs_.end()) {
        doomed_.push_back(range_srb->second);
        range_srbs_.erase(range_srb);
    }
    for (auto* targets : {&depth_targets_, &colour_targets_}) {
        const auto target = targets->find(handle);
        if (target != targets->end()) {
            doomed_.push_back(target->second.target);
            doomed_.push_back(target->second.pass);
            targets->erase(target);
        }
    }
    const auto it = textures_.find(handle);
    if (it != textures_.end()) {
        // No srb may keep it
        if (it->second == atmosphere_) {
            bind_textures(nullptr, shadow_map_);
        }
        if (it->second == shadow_map_) {
            bind_textures(atmosphere_, nullptr);
        }
        doomed_.push_back(it->second); // its upload may still be in the batch
        textures_.erase(it);
    }
}

QRhiTexture* RhiRenderDevice::texture_of(int handle) const {
    const auto it = textures_.find(handle);
    return it == textures_.end() ? nullptr : it->second;
}

// ----------------------------------------------------------------- drawing

void RhiRenderDevice::set_bindings(QRhiShaderResourceBindings* srb, QRhiTexture* texture,
                                   QRhiSampler* sampler) const {
    std::vector<QRhiShaderResourceBinding> bindings = {
        QRhiShaderResourceBinding::uniformBuffer(0, both_stages(), frame_buffer_),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, both_stages(), draw_buffer_,
                                                                  DRAW_BLOCK_BYTES)};
    if (texture) {
        bindings.push_back(QRhiShaderResourceBinding::sampledTexture(
            2, QRhiShaderResourceBinding::FragmentStage, texture, sampler));
    }
    bindings.push_back(
        QRhiShaderResourceBinding::sampledTexture(3, both_stages(), atmosphere_, flat_sampler_));
    bindings.push_back(QRhiShaderResourceBinding::sampledTexture(
        4, QRhiShaderResourceBinding::FragmentStage, shadow_map_, compare_sampler_));
    bindings.push_back(QRhiShaderResourceBinding::uniformBuffer(
        5, QRhiShaderResourceBinding::FragmentStage, shadow_buffer_));
    srb->setBindings(bindings.begin(), bindings.end());
}

QRhiShaderResourceBindings* RhiRenderDevice::make_srb(QRhiTexture* texture, QRhiSampler* sampler) {
    QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
    set_bindings(srb, texture, sampler);
    srb->create();
    return srb;
}

void RhiRenderDevice::bind_textures(QRhiTexture* atmosphere, QRhiTexture* shadow_map) {
    atmosphere_ = atmosphere ? atmosphere : layout_texture_;
    shadow_map_ = shadow_map ? shadow_map : (no_shadow_ ? no_shadow_ : layout_texture_);
    // The same layout with other textures at 3 and 4: each srb takes them in place
    for (QRhiShaderResourceBindings* srb : {layout_srb_, symbol_srb_}) {
        set_bindings(srb, layout_texture_, flat_sampler_);
        srb->updateResources();
    }
    for (QRhiShaderResourceBindings* srb : {line_srb_, sky_srb_, stars_srb_, mesh_srb_}) {
        set_bindings(srb, nullptr, nullptr);
        srb->updateResources();
    }
    for (auto& [handle, srb] : srbs_) {
        set_bindings(srb, textures_.at(handle),
                     mipmapped_.contains(handle) ? sampler_ : flat_sampler_);
        srb->updateResources();
    }
    set_bindings(model_srb_, layout_texture_, flat_sampler_);
    model_srb_->updateResources();
    for (auto& [handle, srb] : model_srbs_) {
        set_bindings(srb, textures_.at(handle),
                     mipmapped_.contains(handle) ? repeat_sampler_ : flat_sampler_);
        srb->updateResources();
    }
    // The volumes' (the atmosphere only; they sample no shadow map)
    if (volume_layout_srb_) {
        set_volume_bindings(volume_layout_srb_, volume_textures({0, 0, 0}));
        volume_layout_srb_->updateResources();
    }
    for (auto& [handles, srb] : volume_srbs_) {
        set_volume_bindings(srb, volume_textures(handles));
        srb->updateResources();
    }
}

QRhiShaderResourceBindings* RhiRenderDevice::srb_for(int texture_handle,
                                                     QRhiShaderResourceBindings* without_texture) {
    const auto found = srbs_.find(texture_handle);
    if (found != srbs_.end()) {
        return found->second;
    }
    const auto texture = textures_.find(texture_handle);
    if (texture == textures_.end()) {
        return without_texture;
    }
    QRhiSampler* sampler = mipmapped_.contains(texture_handle) ? sampler_ : flat_sampler_;
    QRhiShaderResourceBindings* srb = make_srb(texture->second, sampler);
    srbs_[texture_handle] = srb;
    return srb;
}

QRhiShaderResourceBindings* RhiRenderDevice::model_srb_for(int texture_handle) {
    const auto found = model_srbs_.find(texture_handle);
    if (found != model_srbs_.end()) {
        return found->second;
    }
    const auto texture = textures_.find(texture_handle);
    if (texture == textures_.end()) {
        return model_srb_;
    }
    QRhiShaderResourceBindings* srb = make_srb(
        texture->second, mipmapped_.contains(texture_handle) ? repeat_sampler_ : flat_sampler_);
    model_srbs_[texture_handle] = srb;
    return srb;
}

bool RhiRenderDevice::make_draw_room(std::size_t draws) {
    constexpr std::size_t MOST_SLOTS = std::size_t{1} << 20; // 256 MB of uniforms
    std::size_t slots = static_cast<std::size_t>(draw_slots_);
    while (slots < draws && slots < MOST_SLOTS) {
        slots *= 2;
    }
    if (slots == static_cast<std::size_t>(draw_slots_)) {
        return false;
    }
    // The same buffer, rebuilt larger: the bindings that use it are brought up to date when
    // they are next set (QRhi keeps a generation for each resource). Only render() writes it,
    // once a frame, after this.
    draw_buffer_->setSize(static_cast<quint32>(slots * SLOT_BYTES));
    if (draw_buffer_->create()) {
        draw_slots_ = static_cast<int>(slots);
        return true;
    }
    draw_buffer_->setSize(static_cast<quint32>(draw_slots_) * SLOT_BYTES);
    draw_buffer_->create();
    return false;
}

void RhiRenderDevice::render(QRhiCommandBuffer* cb, QRhiRenderTarget* render_target,
                             const gd::Frame& frame) {
    if (!surface_pipeline_ || frame.passes.empty()) {
        return;
    }
    QRhiResourceUpdateBatch* updates = batch();
    updates_ = nullptr;
    // This frame takes the batch: what was destroyed before the last frame took its batch is
    // in no batch now, and that frame has ended. What was destroyed since may be in this one.
    delete_all(dying_);
    dying_.swap(doomed_);
    // The screen's pass: its frame block, atmosphere and shadows are every pass's
    const gd::RenderPass* screen = &frame.passes.back();
    for (const gd::RenderPass& p : frame.passes) {
        if (p.target == 0) {
            screen = &p;
        }
    }
    auto texture_or = [&](int handle, QRhiTexture* none) {
        const auto found = handle != 0 ? textures_.find(handle) : textures_.end();
        return found != textures_.end() ? found->second : none;
    };
    QRhiTexture* atmosphere = texture_or(screen->atmosphere, layout_texture_);
    QRhiTexture* shadow_map =
        texture_or(screen->shadow_map, no_shadow_ ? no_shadow_ : layout_texture_);
    if (atmosphere != atmosphere_ || shadow_map != shadow_map_) {
        bind_textures(atmosphere, shadow_map);
    }
    updates->updateDynamicBuffer(frame_buffer_, 0,
                                 static_cast<quint32>(screen->frame_uniforms.size() * 4),
                                 screen->frame_uniforms.data());
    std::array<float, SLOT_BYTES / 4> shadow_block{}; // all zero: no shadows
    std::copy_n(screen->shadow_uniforms.begin(),
                std::min(screen->shadow_uniforms.size(), shadow_block.size()),
                shadow_block.begin());
    updates->updateDynamicBuffer(shadow_buffer_, 0, SLOT_BYTES, shadow_block.data());
    // Every pass's slices' rows go into the draw buffer, one slice after the other, a slot
    // each.
    std::size_t draws = 0;
    for (const gd::RenderPass& render_pass : frame.passes) {
        draws += render_pass.draw_count();
    }
    if (draws > static_cast<std::size_t>(draw_slots_)) {
        make_draw_room(draws); // or, if it cannot grow, the draws past its slots are left out
    }
    std::vector<int> firsts;
    std::vector<int> counts;
    std::vector<std::uint8_t> uniform_rows;
    int total = 0;
    for (const gd::RenderPass& render_pass : frame.passes) {
        for (const gd::DepthSlice& slice : render_pass.slices) {
            const int count = std::min(static_cast<int>(slice.draws.size()), draw_slots_ - total);
            firsts.push_back(total);
            counts.push_back(count);
            uniform_rows.resize(static_cast<std::size_t>(total + count) * SLOT_BYTES);
            for (int i = 0; i < count; ++i) {
                std::memcpy(uniform_rows.data() + static_cast<std::size_t>(total + i) * SLOT_BYTES,
                            slice.draw_uniforms.data() +
                                static_cast<std::size_t>(i) * gd::DRAW_UNIFORM_FLOATS,
                            DRAW_BLOCK_BYTES);
            }
            total += count;
        }
    }
    if (total > 0) {
        updates->updateDynamicBuffer(draw_buffer_, 0, static_cast<quint32>(uniform_rows.size()),
                                     uniform_rows.data());
    }
    if (no_shadow_ && !no_shadow_cleared_) {
        // The depth texture bound where there is no shadow map: cleared to the far depth
        cb->beginPass(no_shadow_target_.target, Qt::black, {1.0f, 0}, updates);
        cb->endPass();
        updates = nullptr;
        no_shadow_cleared_ = true;
    }
    std::size_t at = 0; // the slice, over all passes
    for (const gd::RenderPass& render_pass : frame.passes) {
        QRhiRenderTarget* target = render_target;
        if (render_pass.target != 0) {
            auto found = depth_targets_.find(render_pass.target);
            if (found == depth_targets_.end()) {
                found = colour_targets_.find(render_pass.target);
                if (found == colour_targets_.end()) {
                    at += render_pass.slices.size();
                    continue;
                }
            }
            target = found->second.target;
        }
        const QSize size = target->pixelSize();
        const std::array<double, 4> whole = {0.0, 0.0, static_cast<double>(size.width()),
                                             static_cast<double>(size.height())};
        const gd::Rgba& c = render_pass.clear_color;
        cb->beginPass(target,
                      QColor::fromRgbF(static_cast<float>(c[0]), static_cast<float>(c[1]),
                                       static_cast<float>(c[2]), static_cast<float>(c[3])),
                      {1.0f, 0}, updates);
        updates = nullptr;
        for (const gd::DepthSlice& slice : render_pass.slices) {
            const bool own = slice.viewport[2] > 0.0 && slice.viewport[3] > 0.0;
            if (slice.clear_depth && render_pass.target == 0) {
                cb->setGraphicsPipeline(clear_pipeline_);
                cb->setViewport(QRhiViewport(0.0f, 0.0f, static_cast<float>(whole[2]),
                                             static_cast<float>(whole[3])));
                cb->setShaderResources(clear_srb_);
                cb->draw(3);
            }
            run_draws(cb, slice.draws, firsts[at], counts[at], own ? slice.viewport : whole,
                      slice.depth_range);
            ++at;
        }
        cb->endPass();
    }
    if (updates) {
        cb->resourceUpdate(updates); // no pass took it
    }
}

void RhiRenderDevice::run_draws(QRhiCommandBuffer* cb, const std::vector<gd::DrawCommand>& draws,
                                int first_slot, int count, const std::array<double, 4>& viewport,
                                const std::array<double, 2>& depth_range) {
    const QRhiViewport port(static_cast<float>(viewport[0]), static_cast<float>(viewport[1]),
                            static_cast<float>(viewport[2]), static_cast<float>(viewport[3]),
                            static_cast<float>(depth_range[0]), static_cast<float>(depth_range[1]));
    int current = 0;
    for (int i = 0; i < count; ++i) {
        const gd::DrawCommand& draw = draws[static_cast<std::size_t>(i)];
        const QRhiCommandBuffer::DynamicOffset slot = {
            1, static_cast<quint32>((first_slot + i) * SLOT_BYTES)};
        if (draw.pipeline != current) {
            current = draw.pipeline;
            switch (current) {
            case gd::PIPELINE_LINE:
                cb->setGraphicsPipeline(line_pipeline_);
                break;
            case gd::PIPELINE_BILLBOARD:
                cb->setGraphicsPipeline(billboard_pipeline_);
                break;
            case gd::PIPELINE_OVERLAY:
                cb->setGraphicsPipeline(overlay_pipeline_);
                break;
            case gd::PIPELINE_SKY:
                cb->setGraphicsPipeline(sky_pipeline_);
                break;
            case gd::PIPELINE_STARS:
                cb->setGraphicsPipeline(stars_pipeline_);
                break;
            case gd::PIPELINE_MESH:
                cb->setGraphicsPipeline(mesh_pipeline_);
                break;
            case gd::PIPELINE_MESH_TRANSLUCENT:
                cb->setGraphicsPipeline(mesh_translucent_pipeline_);
                break;
            case gd::PIPELINE_SURFACE_SHADOW:
                cb->setGraphicsPipeline(surface_shadow_pipeline_);
                break;
            case gd::PIPELINE_MESH_SHADOW:
                cb->setGraphicsPipeline(mesh_shadow_pipeline_);
                break;
            case gd::PIPELINE_MODEL:
                cb->setGraphicsPipeline(model_pipeline_);
                break;
            case gd::PIPELINE_MODEL_TRANSLUCENT:
                cb->setGraphicsPipeline(model_translucent_pipeline_);
                break;
            case gd::PIPELINE_MODEL_SHADOW:
                cb->setGraphicsPipeline(model_shadow_pipeline_);
                break;
            case gd::PIPELINE_VOLUME:
                if (volume_pipeline_) {
                    cb->setGraphicsPipeline(volume_pipeline_);
                }
                break;
            case gd::PIPELINE_SURFACE_DEPTH:
                cb->setGraphicsPipeline(surface_depth_pipeline_);
                break;
            case gd::PIPELINE_MESH_DEPTH:
                cb->setGraphicsPipeline(mesh_depth_pipeline_);
                break;
            case gd::PIPELINE_MODEL_DEPTH:
                cb->setGraphicsPipeline(model_depth_pipeline_);
                break;
            case gd::PIPELINE_RANGE:
                if (range_pipeline_) {
                    cb->setGraphicsPipeline(range_pipeline_);
                }
                break;
            default:
                cb->setGraphicsPipeline(surface_pipeline_);
            }
            cb->setViewport(port);
        }
        if (current == gd::PIPELINE_LINE) {
            cb->setShaderResources(line_srb_, 1, &slot);
            // The buffer starts with a blank instance: this segment is one stride in, the
            // one before it at 0, the one after it two strides in.
            QRhiBuffer* instances = buffers_.at(draw.instance_buffer);
            const QRhiCommandBuffer::VertexInput inputs[] = {{buffers_.at(draw.vertex_buffer), 0},
                                                             {instances, LINE_STRIDE},
                                                             {instances, 0},
                                                             {instances, 2 * LINE_STRIDE}};
            cb->setVertexInput(0, 4, inputs);
            cb->draw(4, static_cast<quint32>(draw.instance_count));
        } else if (current == gd::PIPELINE_SKY) {
            cb->setShaderResources(sky_srb_, 1, &slot);
            cb->draw(3);
        } else if (current == gd::PIPELINE_STARS) {
            cb->setShaderResources(stars_srb_, 1, &slot);
            const QRhiCommandBuffer::VertexInput inputs[] = {
                {buffers_.at(draw.vertex_buffer), 0}, {buffers_.at(draw.instance_buffer), 0}};
            cb->setVertexInput(0, 2, inputs);
            cb->draw(4, static_cast<quint32>(draw.instance_count));
        } else if (current == gd::PIPELINE_MESH || current == gd::PIPELINE_MESH_TRANSLUCENT) {
            cb->setShaderResources(mesh_srb_, 1, &slot);
            const QRhiCommandBuffer::VertexInput input = {buffers_.at(draw.vertex_buffer), 0};
            cb->setVertexInput(0, 1, &input, buffers_.at(draw.index_buffer), 0,
                               QRhiCommandBuffer::IndexUInt32);
            cb->drawIndexed(static_cast<quint32>(draw.index_count));
        } else if (current == gd::PIPELINE_MODEL || current == gd::PIPELINE_MODEL_TRANSLUCENT ||
                   current == gd::PIPELINE_MODEL_SHADOW || current == gd::PIPELINE_MODEL_DEPTH) {
            const bool depth_only =
                current == gd::PIPELINE_MODEL_SHADOW || current == gd::PIPELINE_MODEL_DEPTH;
            cb->setShaderResources(depth_only ? shadow_srb_ : model_srb_for(draw.texture), 1,
                                   &slot);
            const QRhiCommandBuffer::VertexInput inputs[] = {
                {buffers_.at(draw.vertex_buffer), 0}, {buffers_.at(draw.instance_buffer), 0}};
            cb->setVertexInput(0, 2, inputs, buffers_.at(draw.index_buffer), 0,
                               QRhiCommandBuffer::IndexUInt32);
            cb->drawIndexed(static_cast<quint32>(draw.index_count),
                            static_cast<quint32>(draw.instance_count));
        } else if (current == gd::PIPELINE_VOLUME) {
            if (volume_pipeline_) {
                cb->setShaderResources(volume_srb_for(draw), 1, &slot);
                cb->draw(4);
            }
        } else if (current == gd::PIPELINE_RANGE) {
            if (range_pipeline_) {
                cb->setShaderResources(range_srb_for(draw.depth_texture), 1, &slot);
                cb->draw(3);
            }
        } else if (current == gd::PIPELINE_SURFACE_SHADOW || current == gd::PIPELINE_MESH_SHADOW ||
                   current == gd::PIPELINE_SURFACE_DEPTH || current == gd::PIPELINE_MESH_DEPTH) {
            cb->setShaderResources(shadow_srb_, 1, &slot);
            const QRhiCommandBuffer::VertexInput input = {buffers_.at(draw.vertex_buffer), 0};
            // The tiles' indices are uint16; an image's or a grid's in the air (the camera's
            // depth pass draws them too) and the meshes' uint32
            const bool mesh =
                current == gd::PIPELINE_MESH_SHADOW || current == gd::PIPELINE_MESH_DEPTH;
            const auto indices = mesh || index32_.contains(draw.index_buffer)
                                     ? QRhiCommandBuffer::IndexUInt32
                                     : QRhiCommandBuffer::IndexUInt16;
            cb->setVertexInput(0, 1, &input, buffers_.at(draw.index_buffer), 0, indices);
            cb->drawIndexed(static_cast<quint32>(draw.index_count));
        } else if (current == gd::PIPELINE_OVERLAY) {
            cb->setShaderResources(srb_for(draw.texture, symbol_srb_), 1, &slot);
            cb->draw(4);
        } else if (current == gd::PIPELINE_BILLBOARD) {
            cb->setShaderResources(srb_for(draw.texture, symbol_srb_), 1, &slot);
            const QRhiCommandBuffer::VertexInput inputs[] = {
                {buffers_.at(draw.vertex_buffer), 0}, {buffers_.at(draw.instance_buffer), 0}};
            cb->setVertexInput(0, 2, inputs);
            cb->draw(4, static_cast<quint32>(draw.instance_count));
        } else {
            cb->setShaderResources(srb_for(draw.texture, layout_srb_), 1, &slot);
            const QRhiCommandBuffer::VertexInput input = {buffers_.at(draw.vertex_buffer), 0};
            // The tiles' indices are uint16, an image's or a grid's in the air uint32
            const auto indices = index32_.contains(draw.index_buffer)
                                     ? QRhiCommandBuffer::IndexUInt32
                                     : QRhiCommandBuffer::IndexUInt16;
            cb->setVertexInput(0, 1, &input, buffers_.at(draw.index_buffer), 0, indices);
            cb->drawIndexed(static_cast<quint32>(draw.index_count));
        }
    }
}

} // namespace mapglobe::qt
