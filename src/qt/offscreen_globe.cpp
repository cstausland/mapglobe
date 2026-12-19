#include <mapglobe/qt/offscreen_globe.hpp>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QTimer>
#include <algorithm>
#include <bit>
#include <cmath>
#include <rhi/qrhi.h>
#include <stdexcept>
#if QT_CONFIG(opengl)
#include <QOffscreenSurface>
#endif

namespace mapglobe::qt {

namespace {

constexpr int SAMPLES = 4;                 // as GlobeWidget's
constexpr int LARGEST_WITHOUT_GPU = 16384; // the largest side when there is no QRhi

/// The rows of a read-back texture, top row first: bytes_per_row bytes each.
std::vector<std::uint8_t> top_first(const QByteArray& data, int rows, std::size_t bytes_per_row,
                                    bool y_up) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(rows) * bytes_per_row);
    const auto* in = reinterpret_cast<const std::uint8_t*>(data.constData());
    for (int row = 0; row < rows; ++row) {
        const int from = y_up ? rows - 1 - row : row;
        std::copy_n(in + static_cast<std::size_t>(from) * bytes_per_row, bytes_per_row,
                    out.data() + static_cast<std::size_t>(row) * bytes_per_row);
    }
    return out;
}

} // namespace

QImage OffscreenFrame::image() const {
    if (rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        return {};
    }
    return QImage(rgba.data(), width, height, width * 4, QImage::Format_RGBA8888).copy();
}

/// The QRhi and the render target the frames are drawn into. Released in this order.
struct OffscreenGlobe::Gpu {
#if QT_CONFIG(opengl)
    std::unique_ptr<QOffscreenSurface> surface; // OpenGL's, which the QRhi uses
#endif
    std::unique_ptr<QRhi> rhi;
    int samples = 1;
    std::unique_ptr<QRhiTexture> colour;           // resolved into, read back
    std::unique_ptr<QRhiRenderBuffer> multisample; // drawn into, when samples > 1
    std::unique_ptr<QRhiRenderBuffer> depth_stencil;
    std::unique_ptr<QRhiTextureRenderTarget> target;
    std::unique_ptr<QRhiRenderPassDescriptor> render_pass;

    ~Gpu() {
        target.reset();
        render_pass.reset();
        depth_stencil.reset();
        multisample.reset();
        colour.reset();
        rhi.reset();
#if QT_CONFIG(opengl)
        surface.reset();
#endif
    }
};

OffscreenGlobe::OffscreenGlobe(int width, int height, double pixel_ratio, const QString& tiles_dir,
                               const QString& tile_set_name)
    : view_(std::make_unique<GlobeView>(tiles_dir, tile_set_name)), gpu_(std::make_unique<Gpu>()) {
    make_rhi();
    set_size(width, height, pixel_ratio);
}

OffscreenGlobe::~OffscreenGlobe() {
    view_->shutdown();
    view_->release_resources(); // while the QRhi is there
    gpu_.reset();
}

bool OffscreenGlobe::is_valid() const {
    return gpu_->rhi != nullptr;
}

void OffscreenGlobe::make_rhi() {
    QRhi::Flags flags;
    if (qEnvironmentVariableIntValue("QSG_RHI_PREFER_SOFTWARE_RENDERER") != 0) {
        flags |= QRhi::PreferSoftwareRenderer;
    }
#if defined(Q_OS_WIN)
    QRhiD3D11InitParams params;
    gpu_->rhi.reset(QRhi::create(QRhi::D3D11, &params, flags));
    const char* api = "Direct3D 11";
#elif defined(Q_OS_MACOS) || defined(Q_OS_IOS)
    QRhiMetalInitParams params;
    gpu_->rhi.reset(QRhi::create(QRhi::Metal, &params, flags));
    const char* api = "Metal";
#elif QT_CONFIG(opengl)
    const char* api = "OpenGL";
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        gpu_->surface.reset(QRhiGles2InitParams::newFallbackSurface());
        QRhiGles2InitParams params;
        params.fallbackSurface = gpu_->surface.get();
        gpu_->rhi.reset(QRhi::create(QRhi::OpenGLES2, &params, flags));
    } else {
        error_ = "an offscreen globe on OpenGL needs a QGuiApplication";
        return;
    }
#else
    const char* api = "a graphics API";
#endif
    if (!gpu_->rhi) {
        error_ = std::string("could not draw with ") + api;
        return;
    }
    const QList<int> counts = gpu_->rhi->supportedSampleCounts();
    gpu_->samples = counts.contains(SAMPLES) ? SAMPLES : 1;
}

void OffscreenGlobe::set_size(int width, int height, double pixel_ratio) {
    const int largest =
        gpu_->rhi ? gpu_->rhi->resourceLimit(QRhi::TextureSizeMax) : LARGEST_WITHOUT_GPU;
    if (width < 1 || height < 1 || width > largest || height > largest ||
        !std::isfinite(pixel_ratio) || !(pixel_ratio > 0.0)) {
        throw std::invalid_argument("an offscreen globe's sides must be 1 to " +
                                    std::to_string(largest) +
                                    " pixels, and its pixel ratio above 0");
    }
    width_ = width;
    height_ = height;
    pixel_ratio_ = pixel_ratio;
    make_target();
}

void OffscreenGlobe::make_target() {
    Gpu& gpu = *gpu_;
    if (!gpu.rhi) {
        view_->scene().resize(width_ / pixel_ratio_, height_ / pixel_ratio_, pixel_ratio_);
        return;
    }
    const QSize size(width_, height_);
    if (!gpu.target) {
        // As QRhiWidget's: kept when the size changes, its buffers made again
        gpu.colour.reset(
            gpu.rhi->newTexture(QRhiTexture::RGBA8, size, 1,
                                QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
        if (gpu.samples > 1) {
            gpu.multisample.reset(gpu.rhi->newRenderBuffer(QRhiRenderBuffer::Color, size,
                                                           gpu.samples, {}, QRhiTexture::RGBA8));
        }
        gpu.depth_stencil.reset(
            gpu.rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, size, gpu.samples));
        QRhiColorAttachment attachment = gpu.multisample
                                             ? QRhiColorAttachment(gpu.multisample.get())
                                             : QRhiColorAttachment(gpu.colour.get());
        if (gpu.multisample) {
            attachment.setResolveTexture(gpu.colour.get());
        }
        QRhiTextureRenderTargetDescription description(attachment);
        description.setDepthStencilBuffer(gpu.depth_stencil.get());
        gpu.target.reset(gpu.rhi->newTextureRenderTarget(description));
        gpu.render_pass.reset(gpu.target->newCompatibleRenderPassDescriptor());
        gpu.target->setRenderPassDescriptor(gpu.render_pass.get());
    } else {
        gpu.colour->setPixelSize(size);
        if (gpu.multisample) {
            gpu.multisample->setPixelSize(size);
        }
        gpu.depth_stencil->setPixelSize(size);
    }
    gpu.colour->create();
    if (gpu.multisample) {
        gpu.multisample->create();
    }
    gpu.depth_stencil->create();
    gpu.target->create();
    // Attached the first time; the size in logical pixels as given, not rounded
    const double logical_width = width_ / pixel_ratio_;
    const double logical_height = height_ / pixel_ratio_;
    view_->set_device_pixel_ratio(pixel_ratio_);
    view_->initialize(gpu.rhi.get(), gpu.target.get(), gpu.samples,
                      std::max(1, static_cast<int>(std::lround(logical_width))),
                      std::max(1, static_cast<int>(std::lround(logical_height))));
    view_->scene().resize(logical_width, logical_height, pixel_ratio_);
}

void OffscreenGlobe::draw() {
    QRhi* rhi = gpu_->rhi.get();
    QRhiCommandBuffer* cb = nullptr;
    if (!rhi || rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
        return;
    }
    view_->render(cb, gpu_->target.get());
    rhi->endOffscreenFrame();
}

bool OffscreenGlobe::settle(int timeout_ms) {
    if (!gpu_->rhi) {
        return false;
    }
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        draw(); // asks for what the view needs, and uploads what has come
        if (!view_->is_busy()) {
            return true;
        }
        if (clock.hasExpired(timeout_ms)) {
            return false;
        }
        // The answers come through the event loop: a few milliseconds of it
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
}

OffscreenFrame OffscreenGlobe::render(bool ranges) {
    OffscreenFrame frame;
    QRhi* rhi = gpu_->rhi.get();
    if (!rhi) {
        return frame;
    }
    globe_scene::GlobeScene& scene = view_->scene();
    if (scene.range_image != ranges) {
        scene.set_range_image(ranges);
    }
    QRhiCommandBuffer* cb = nullptr;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
        return frame;
    }
    view_->render(cb, gpu_->target.get());
    QRhiReadbackResult colour;
    QRhiReadbackResult range;
    QRhiResourceUpdateBatch* readbacks = rhi->nextResourceUpdateBatch();
    readbacks->readBackTexture({gpu_->colour.get()}, &colour);
    QRhiTexture* range_texture =
        ranges ? view_->device().texture_of(scene.range_image_target()) : nullptr;
    if (range_texture) {
        readbacks->readBackTexture({range_texture}, &range);
    }
    cb->resourceUpdate(readbacks);
    if (rhi->endOffscreenFrame() != QRhi::FrameOpSuccess) {
        return frame;
    }
    const bool y_up = rhi->isYUpInFramebuffer();
    const auto bytes = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4;
    if (colour.pixelSize != QSize(width_, height_) ||
        static_cast<std::size_t>(colour.data.size()) < bytes) {
        return frame;
    }
    frame.width = width_;
    frame.height = height_;
    frame.rgba = top_first(colour.data, height_, static_cast<std::size_t>(width_) * 4, y_up);
    if (range_texture && range.pixelSize == QSize(width_, height_) &&
        static_cast<std::size_t>(range.data.size()) >= bytes) {
        // Each pixel's float32, red its lowest byte
        const std::vector<std::uint8_t> packed =
            top_first(range.data, height_, static_cast<std::size_t>(width_) * 4, y_up);
        frame.ranges.resize(packed.size() / 4);
        for (std::size_t i = 0; i < frame.ranges.size(); ++i) {
            const std::uint8_t* b = packed.data() + 4 * i;
            const std::uint32_t bits =
                static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
                (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
            frame.ranges[i] = std::bit_cast<float>(bits);
        }
    }
    return frame;
}

} // namespace mapglobe::qt
