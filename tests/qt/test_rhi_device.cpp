// The RHI device's resources: one destroyed while a frame still has work for it (its upload,
// in the update batch the frame takes) lives until that frame is done. The surface evicts
// tiles in the frame that uploaded them, when the view moves on before they are drawn; on
// Direct3D 11 deleting them under the batch wrote into freed memory and crashed.

#include <doctest/doctest.h>

#include "../../tools/gltf_writer.hpp"

#include <mapglobe/core/globe_atmosphere.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/qt/globe_rhi.hpp>
#include <mapglobe/qt/globe_view.hpp>

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtCore/qfloat16.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <rhi/qrhi.h>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gt = mapglobe::globe_tiles;
using mapglobe::qt::GlobeView;
using mapglobe::qt::RhiRenderDevice;

namespace {

/// A QRhi the way the app has one on this platform (Direct3D 11 on Windows), else the Null
/// backend, and a render target to draw into.
struct Offscreen {
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QRhiTexture> colour;
    std::unique_ptr<QRhiRenderBuffer> depth;
    std::unique_ptr<QRhiTextureRenderTarget> target;
    std::unique_ptr<QRhiRenderPassDescriptor> render_pass;

    explicit Offscreen(QSize size) {
#ifdef Q_OS_WIN
        QRhiD3D11InitParams d3d;
        rhi.reset(QRhi::create(QRhi::D3D11, &d3d));
#endif
        if (!rhi) {
            QRhiNullInitParams null_params;
            rhi.reset(QRhi::create(QRhi::Null, &null_params));
        }
        REQUIRE(rhi);
        colour.reset(rhi->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget));
        REQUIRE(colour->create());
        depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, size, 1));
        REQUIRE(depth->create());
        QRhiTextureRenderTargetDescription description{QRhiColorAttachment(colour.get())};
        description.setDepthStencilBuffer(depth.get());
        target.reset(rhi->newTextureRenderTarget(description));
        render_pass.reset(target->newCompatibleRenderPassDescriptor());
        target->setRenderPassDescriptor(render_pass.get());
        REQUIRE(target->create());
    }
    ~Offscreen() {
        // the render target's parts before the QRhi
        target.reset();
        render_pass.reset();
        depth.reset();
        colour.reset();
    }
};

/// A frame with one pass and nothing drawn: enough to take the update batch.
gd::Frame empty_frame() {
    gd::Frame frame;
    gd::RenderPass pass;
    pass.frame_uniforms.assign(gd::FRAME_UNIFORM_FLOATS, 0.0f);
    frame.passes.push_back(pass);
    return frame;
}

/// Other work in a frame takes freed memory, as the app's does.
void churn() {
    std::vector<std::unique_ptr<std::vector<std::uint8_t>>> blocks;
    for (int k = 0; k < 64; ++k) {
        blocks.push_back(std::make_unique<std::vector<std::uint8_t>>(
            static_cast<std::size_t>(64 + k * 8), static_cast<std::uint8_t>(0xAB)));
    }
}

} // namespace

TEST_CASE("RhiRenderDevice: a texture or buffer destroyed before its frame is drawn") {
    Offscreen offscreen(QSize(64, 64));
    QRhi* rhi = offscreen.rhi.get();
    {
        RhiRenderDevice device;
        REQUIRE_MESSAGE(device.attach(rhi, offscreen.render_pass.get(), 1), device.error);
        const gd::Frame frame = empty_frame();
        const std::vector<std::uint8_t> pixels(256 * 256 * 4, 128);
        const std::vector<std::uint8_t> vertices(4096, 0);
        int kept = 0;
        for (int i = 0; i < 300; ++i) {
            QRhiCommandBuffer* cb = nullptr;
            REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
            // As the surface does: tiles uploaded this frame, some evicted before it is drawn,
            // and one from the frame before.
            const int a = device.create_texture(256, 256, pixels, true);
            const int b = device.create_texture(256, 256, pixels, true);
            const int buffer = device.create_buffer(gd::BUFFER_VERTEX, vertices);
            device.destroy_texture(a);
            device.destroy_buffer(buffer);
            if (kept != 0) {
                device.destroy_texture(kept);
            }
            kept = b;
            churn();
            device.render(cb, offscreen.target.get(), frame);
            REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        }
        device.destroy_texture(kept);
        device.release();
    }
    CHECK(rhi->isDeviceLost() == false);
}

// The whole path on the app's backend: the camera moving on every frame, tiles uploaded and
// evicted in the same frames (on the old device, 141 textures in these 240 frames were
// deleted under the batch), lines built in between. Whether freed memory is taken again
// before the batch runs is luck, and the old device did not crash here in 12 runs; the test
// above crashed it in every run.
TEST_CASE("GlobeView: tiles evicted as the view moves, in the frames that upload them") {
    const QSize size(512, 512);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    std::set<std::tuple<int, int, int>> ever_loaded; // the evictable ones (above level 1)
    {
        GlobeView view; // the bundled Natural Earth, levels 0 to 2
        gt::SurfaceTiles& surface = view.scene().surface;
        surface.texture_budget = 4; // the levels 0 and 1 (never evicted) and a few more
        // lines are built after the eviction, in the same frame, as the app's objects are
        view.set_coastlines(true);
        view.set_graticule(true);
        view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
        for (int i = 0; i < 240; ++i) {
            const double lon = -180.0 + 37.0 * (i % 10) + 3.0 * (i / 10);
            const double lat = -60.0 + 13.0 * (i % 9);
            view.scene().fly_to(lon, lat, 2.5e6, 0.0, 0.0, 0.0);
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 8) { // decoded tiles come back through the event loop
                QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
            }
            QRhiCommandBuffer* cb = nullptr;
            REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
            view.render(cb, offscreen.target.get());
            REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
            for (const auto& layer : surface.layers) {
                for (const auto& tile : layer->tiles) {
                    if (tile->state == gt::STATE_LOADED && tile->z > 1) {
                        ever_loaded.insert({tile->z, tile->x, tile->y});
                    }
                }
            }
        }
        CHECK(surface.loaded_count <= surface.texture_budget + gt::UPLOADS_PER_FRAME);
        view.release_resources();
        view.shutdown();
    }
    // more tiles came and went than the budget keeps: they were evicted along the way
    CHECK(ever_loaded.size() > 8);
    CHECK(rhi->isDeviceLost() == false);
}

// A frame with more draws than the device's buffer had slots for (DRAW_SLOTS) drew only the
// first ones and left out the rest without a word. A low, tilted view on a 5120 x 1440
// screen has about 4,900 draws, and the tiles drawn last showed the sky through the ground
// (the user, 2026-12-08). The buffer grows instead.
TEST_CASE("RhiRenderDevice: every draw of a frame with more draws than the buffer's slots") {
    const QSize size(100, 60);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    RhiRenderDevice device;
    REQUIRE_MESSAGE(device.attach(rhi, offscreen.render_pass.get(), 1), device.error);
    const std::vector<std::uint8_t> white(4, 255);
    const int texture = device.create_texture(1, 1, white, false);
    // One white pixel a draw, row by row, on black
    constexpr int DRAWS = 5000;
    static_assert(DRAWS > mapglobe::qt::DRAW_SLOTS);
    gd::Frame frame = empty_frame();
    gd::RenderPass& pass = frame.passes[0];
    pass.clear_color = {0.0, 0.0, 0.0, 1.0};
    pass.frame_uniforms[0] = static_cast<float>(size.width());
    pass.frame_uniforms[1] = static_cast<float>(size.height());
    pass.frame_uniforms[2] = 1.0f;
    // the clip-space y sign, as the scene sets it
    pass.frame_uniforms[42] = device.capabilities().clip_correction.m[1][1] > 0.0 ? 1.0f : -1.0f;
    gd::DepthSlice slice(1.0, 10.0, 1.0, 10.0, mapglobe::Mat4{}, {0.0, 1.0}, false);
    std::vector<gd::DrawCommand> draws;
    std::vector<gd::Row> rows;
    for (int i = 0; i < DRAWS; ++i) {
        gd::Row row{};
        row[0] = i % size.width();
        row[1] = i / size.width();
        row[2] = 1.0;
        row[3] = 1.0;
        row[6] = 1.0;
        row[7] = 1.0;
        draws.push_back({gd::PIPELINE_OVERLAY, 0, 0, 0, texture, 0, 0});
        rows.push_back(row);
    }
    slice.add(draws, rows);
    slice.finish();
    pass.slices.push_back(std::move(slice));
    for (int round = 0; round < 2; ++round) { // the grown buffer, and the frame after it
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        device.render(cb, offscreen.target.get(), frame);
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        const QImage image(reinterpret_cast<const uchar*>(result.data.constData()),
                           result.pixelSize.width(), result.pixelSize.height(),
                           QImage::Format_RGBA8888);
        int lit = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                lit += qRed(image.pixel(x, y)) > 128 ? 1 : 0;
            }
        }
        CAPTURE(round);
        CHECK(lit == DRAWS);
    }
    device.destroy_texture(texture);
    device.release();
    CHECK(rhi->isDeviceLost() == false);
}

// The stars' pipeline draws each star where the core places it: Betelgeuse seen from Oslo
// on a December night, with the sky off, lands on the pixel GlobeCamera.project gives for
// its direction, tinted towards red. With the stars off the sky is the empty space colour.
TEST_CASE("GlobeView: the stars where the camera puts them") {
    const QSize size(300, 200);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_sky(false);
    view.set_time(1796859360.0); // 2026-12-09 23:36 UTC: Orion due south of Oslo
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.75;
    state.lat = 59.91;
    state.height = 200.0;
    state.heading = 180.0;
    state.tilt = 115.0;
    view.apply_view_state(state);
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image = QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                              result.pixelSize.width(), result.pixelSize.height(),
                              QImage::Format_RGBA8888)
                           .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    auto lit_pixels = [](const QImage& image) {
        int lit = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                lit += qGray(image.pixel(x, y)) > 40 ? 1 : 0;
            }
        }
        return lit;
    };

    CHECK(lit_pixels(frame_image()) == 0); // off by default

    view.set_stars(true);
    const QImage image = frame_image();
    CHECK(lit_pixels(image) > 100);
    // Betelgeuse (HR 2061), as the core turns it for the time; far out along its direction.
    const auto& camera = view.scene().camera;
    const mapglobe::Vec3 towards = mapglobe::globe_stars::j2000_to_ecef(1796859360.0) *
                                   mapglobe::globe_stars::direction(88.79292, 7.40694);
    const auto at = camera.project(camera.eye() + towards * 1.0e9);
    REQUIRE(at.in_front);
    const int x = static_cast<int>(at.x);
    const int y = static_cast<int>(at.y);
    REQUIRE(x > 2);
    REQUIRE(y > 2);
    REQUIRE(x < size.width() - 2);
    REQUIRE(y < size.height() - 2);
    const QRgb centre = image.pixel(x, y);
    CAPTURE(x);
    CAPTURE(y);
    CHECK(qRed(centre) > 200);
    CHECK(qRed(centre) > qBlue(centre) + 20);
    CHECK(qGray(image.pixel(x + 3, y + 3)) < 40); // a small disc

    view.set_stars(false);
    CHECK(lit_pixels(frame_image()) == 0);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// Float textures (the atmosphere's tables): the values come back
// as 16-bit floats. A pass that names one as its atmosphere has it bound at 3 in every srb,
// those made before it and after it, and they draw as before; destroyed while bound, the
// srbs let it go.
TEST_CASE("RhiRenderDevice: a float texture, and the pass's atmosphere at binding 3") {
    const QSize size(100, 60);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    RhiRenderDevice device;
    REQUIRE_MESSAGE(device.attach(rhi, offscreen.render_pass.get(), 1), device.error);
    REQUIRE(device.capabilities().float_textures);
    // 2 x 2 pixels, from a subnormal half to a thousand
    const std::vector<float> values = {0.0f,  1.0e-4f, 0.25f,  1.0f, 0.5f,   3.25f, 1000.0f, 1.0f,
                                       0.07f, 0.9f,    0.333f, 1.0f, 2.0e-3f, 6.0e-5f, 12.5f, 1.0f};
    const int floats = device.create_float_texture(2, 2, values);
    REQUIRE(device.texture_of(floats) != nullptr);
    const std::vector<std::uint8_t> white(4, 255);
    const int before = device.create_texture(1, 1, white, false);
    int after = 0;

    // Overlays drawing a white pixel each, at (10, 10) and, with the second texture, (20, 20)
    auto frame_with = [&](int atmosphere) {
        gd::Frame frame = empty_frame();
        gd::RenderPass& pass = frame.passes[0];
        pass.atmosphere = atmosphere;
        pass.frame_uniforms[0] = static_cast<float>(size.width());
        pass.frame_uniforms[1] = static_cast<float>(size.height());
        pass.frame_uniforms[2] = 1.0f;
        pass.frame_uniforms[42] = device.capabilities().clip_correction.m[1][1] > 0.0 ? 1.0f : -1.0f;
        gd::DepthSlice slice(1.0, 10.0, 1.0, 10.0, mapglobe::Mat4{}, {0.0, 1.0}, false);
        std::vector<gd::DrawCommand> draws;
        std::vector<gd::Row> rows;
        for (const auto& [texture, at] : {std::pair{before, 10}, std::pair{after, 20}}) {
            if (texture == 0) {
                continue;
            }
            gd::Row row{};
            row[0] = at;
            row[1] = at;
            row[2] = 1.0;
            row[3] = 1.0;
            row[6] = 1.0;
            row[7] = 1.0;
            draws.push_back({gd::PIPELINE_OVERLAY, 0, 0, 0, texture, 0, 0});
            rows.push_back(row);
        }
        slice.add(draws, rows);
        slice.finish();
        pass.slices.push_back(std::move(slice));
        return frame;
    };
    // A frame drawn, and what is read back after it: the target, and the float texture
    auto draw = [&](const gd::Frame& frame, QRhiTexture* to_read, QByteArray* read) {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        device.render(cb, offscreen.target.get(), frame);
        QRhiReadbackResult target;
        QRhiReadbackResult texture;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &target);
        if (to_read) {
            readback->readBackTexture({to_read}, &texture);
        }
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        if (read) {
            *read = texture.data;
        }
        QImage image = QImage(reinterpret_cast<const uchar*>(target.data.constData()),
                              target.pixelSize.width(), target.pixelSize.height(),
                              QImage::Format_RGBA8888)
                           .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };

    QByteArray read;
    QImage image = draw(frame_with(0), device.texture_of(floats), &read);
    REQUIRE(read.size() == static_cast<qsizetype>(values.size() * sizeof(qfloat16)));
    std::vector<float> back(values.size());
    qFloatFromFloat16(back.data(), reinterpret_cast<const qfloat16*>(read.constData()),
                      static_cast<qsizetype>(back.size()));
    for (std::size_t i = 0; i < values.size(); ++i) {
        CAPTURE(i);
        CHECK(std::abs(back[i] - values[i]) <= 1.0e-3f * values[i] + 1.0e-7f);
    }
    CHECK(qRed(image.pixel(10, 10)) == 255);

    // The atmosphere bound: the srb made before takes it, the one made after has it
    after = device.create_texture(1, 1, white, false);
    image = draw(frame_with(floats), nullptr, nullptr);
    CHECK(qRed(image.pixel(10, 10)) == 255);
    CHECK(qRed(image.pixel(20, 20)) == 255);
    CHECK(qRed(image.pixel(30, 30)) == 0);

    // Destroyed while bound: the pass still names it, the srbs have the white pixel
    device.destroy_texture(floats);
    CHECK(device.texture_of(floats) == nullptr);
    for (int round = 0; round < 3; ++round) { // the texture is deleted a frame later
        image = draw(frame_with(floats), nullptr, nullptr);
        CHECK(qRed(image.pixel(10, 10)) == 255);
        CHECK(qRed(image.pixel(20, 20)) == 255);
    }
    device.destroy_texture(before);
    device.destroy_texture(after);
    device.release();
    CHECK(rhi->isDeviceLost() == false);
}

// The lit look in the view: the tables come from the Host's worker, and the next frame puts
// them on the device; the flat look before it asks for nothing.
TEST_CASE("GlobeView: the atmosphere's tables in the lit look") {
    const QSize size(200, 150);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    GlobeView view;
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
    };
    frame();
    CHECK(view.scene().atmosphere_texture == 0);
    CHECK_FALSE(view.scene().atmosphere->asked);

    view.set_lighting(true);
    QElapsedTimer timer;
    timer.start();
    while (view.scene().atmosphere_texture == 0 && timer.elapsed() < 10000) {
        frame();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    CHECK(view.scene().atmosphere_texture != 0);
    frame();
    view.release_resources();
    CHECK(view.scene().atmosphere_texture == 0); // made again for the next device
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

namespace {

double to_srgb(double c) {
    return c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

/// The lit look's sky as sky.frag makes it, from the core's march: along the ray from the
/// eye (ECEF), over black space, without the sun's disc.
std::array<int, 3> air_sky(const mapglobe::globe_atmosphere::Tables& tables, mapglobe::Vec3 eye,
                           mapglobe::Vec3 ray, mapglobe::Vec3 sun) {
    namespace ga = mapglobe::globe_atmosphere;
    auto sphere = [](mapglobe::Vec3 v) {
        return mapglobe::Vec3{v.x, v.y, v.z * ga::ELLIPSOID_TO_SPHERE};
    };
    auto unit = [](mapglobe::Vec3 v) {
        return v / norm(v);
    };
    const ga::Scattered s =
        ga::march(tables, sphere(eye), unit(sphere(ray)), unit(sphere(sun)), 32);
    const ga::Rgb white = tables.transmittance(tables.air.bottom_radius, 1.0);
    std::array<int, 3> colour{};
    for (std::size_t c = 0; c < 3; ++c) {
        const double v = 1.0 - std::exp(-12.0 * s.light[c] / white[c]);
        colour[c] = static_cast<int>(std::lround(to_srgb(std::clamp(v, 0.0, 1.0)) * 255.0));
    }
    return colour;
}

} // namespace

// The lit look with the air's tables: sky.frag's march
// (atmosphere.glsl) makes the core's colours, by day and at sunset; the sun's disc is where
// the sun is; stars.vert hides the stars under the day's sky and shows them at night.
TEST_CASE("GlobeView: the air's sky as the core's march makes it, the sun, the stars") {
    const QSize size(200, 150);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_lighting(true);
    view.set_time(1796995800.0); // 2026-12-11 13:30 UTC: the sun 2 degrees up in Oslo, SW
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.75;
    state.lat = 59.91;
    state.height = 300.0;
    state.heading = 212.0;
    state.tilt = 125.0; // up, the sun under the view
    view.apply_view_state(state);
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image = QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                              result.pixelSize.width(), result.pixelSize.height(),
                              QImage::Format_RGBA8888)
                           .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    QElapsedTimer timer;
    timer.start();
    while (view.scene().atmosphere_texture == 0 && timer.elapsed() < 10000) {
        frame_image();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    REQUIRE(view.scene().atmosphere_texture != 0);
    const auto tables = mapglobe::globe_atmosphere::earth_tables();
    const auto& camera = view.scene().camera;
    // The largest difference, in levels of 255, over a grid of pixels
    auto against_core = [&](const QImage& image) {
        int worst = 0;
        for (int j = 0; j < 5; ++j) {
            for (int i = 0; i < 5; ++i) {
                const int x = 8 + i * 46;
                const int y = 8 + j * 33;
                const auto ray = camera.pixel_ray(x + 0.5, y + 0.5);
                const std::array<int, 3> want =
                    air_sky(*tables, camera.eye(), ray.direction, view.scene().sun_direction());
                const QRgb got = image.pixel(x, y);
                worst = std::max({worst, std::abs(qRed(got) - want[0]),
                                  std::abs(qGreen(got) - want[1]), std::abs(qBlue(got) - want[2])});
            }
        }
        return worst;
    };
    const QImage sunset = frame_image();
    CHECK(against_core(sunset) <= 3);
    view.set_time(1782039600.0); // 2026-06-21 11:00 UTC: the sun 53 degrees up
    const QImage day = frame_image();
    CHECK(against_core(day) <= 3);
    CHECK(qBlue(day.pixel(100, 40)) > qRed(day.pixel(100, 40)) + 40); // blue

    // The sun's disc, low in the south-west at 13:30 in December
    view.set_time(1796995800.0);
    state.tilt = 95.0;
    view.apply_view_state(state);
    const QImage low = frame_image();
    const auto at = camera.project(camera.eye() + view.scene().sun_direction() * 1.0e9);
    REQUIRE(at.in_front);
    const int x = static_cast<int>(at.x);
    const int y = static_cast<int>(at.y);
    REQUIRE(x > 8);
    REQUIRE(x < size.width() - 8);
    REQUIRE(y > 8);
    REQUIRE(y < size.height() - 8);
    CAPTURE(x);
    CAPTURE(y);
    CHECK(qRed(low.pixel(x, y)) >= 250);
    CHECK(qGreen(low.pixel(x, y)) >= 230);
    CHECK(qGray(low.pixel(x, y - 7)) < qGray(low.pixel(x, y)) - 20); // a small disc

    // The stars: none under the day's sky, many at night
    auto differ = [](const QImage& a, const QImage& b) {
        int pixels = 0;
        for (int j = 0; j < a.height(); ++j) {
            for (int i = 0; i < a.width(); ++i) {
                pixels += a.pixel(i, j) != b.pixel(i, j) ? 1 : 0;
            }
        }
        return pixels;
    };
    state.tilt = 125.0;
    view.apply_view_state(state);
    view.set_time(1782039600.0);
    const QImage no_stars = frame_image();
    view.set_stars(true);
    CHECK(differ(frame_image(), no_stars) == 0);
    view.set_time(1797022800.0); // 21:00 UTC: night
    const QImage night = frame_image();
    view.set_stars(false);
    CHECK(differ(night, frame_image()) > 20);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

namespace {

/// The lit look's ground with the tables as surface.frag makes it, from the core: a colour
/// (sRGB, 0 to 1) on level ground at an ECEF point, in the sun's light and the sky's
/// (atmosphere.glsl's ground_light), behind the air between the eye and the point (haze).
/// With haze off, the colour in its light only; with lit off, the colour itself behind the
/// air (an unlit object's, as volume.frag hazes it).
std::array<int, 3> hazy_ground(const mapglobe::globe_atmosphere::Tables& tables, mapglobe::Vec3 eye,
                               mapglobe::Vec3 point, mapglobe::Vec3 sun,
                               const std::array<double, 3>& colour, double night, bool haze = true,
                               bool lit = true) {
    namespace ga = mapglobe::globe_atmosphere;
    namespace gm = mapglobe::globe_math;
    auto sphere = [](mapglobe::Vec3 v) {
        return mapglobe::Vec3{v.x, v.y, v.z * ga::ELLIPSOID_TO_SPHERE};
    };
    auto unit = [](mapglobe::Vec3 v) {
        return v / norm(v);
    };
    auto linear = [](double c) {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double bottom = tables.air.bottom_radius;
    const mapglobe::Vec3 p = sphere(point);
    const double r = norm(p);
    const mapglobe::Vec3 to_sun = unit(sphere(sun));
    const double mu_s = dot(p, to_sun) / r;
    const double r_air = bottom + std::max(r - bottom, 0.0);
    const ga::Rgb sunlight = tables.transmittance(r_air, mu_s);
    const ga::Rgb noon = tables.transmittance(bottom, 1.0);
    const ga::Rgb skylight = tables.irradiance(r_air, mu_s);
    const ga::Rgb sky_noon = tables.irradiance(bottom, 1.0);
    const double seen = ga::sun_seen(tables.air, r, mu_s);
    const double a2 = gm::WGS84_A * gm::WGS84_A;
    const double b2 = gm::WGS84_B * gm::WGS84_B;
    const mapglobe::Vec3 up = unit({point.x / a2, point.y / a2, point.z / b2});
    const double facing = std::max(dot(up, sun), 0.0);
    const mapglobe::Vec3 to_point = sphere(point - eye);
    const double reach = norm(to_point);
    const ga::Scattered air = ga::march(tables, sphere(eye), to_point / reach, to_sun, 12, reach);
    const double night_linear = linear(night);
    std::array<int, 3> seen_colour{};
    for (std::size_t c = 0; c < 3; ++c) {
        const double day =
            0.7 * facing * sunlight[c] * seen / noon[c] + 0.35 * skylight[c] / sky_noon[c];
        const double light = lit ? night_linear + (1.0 - night_linear) * std::min(day, 1.0) : 1.0;
        double v = linear(colour[c]) * light;
        if (haze) {
            const double tone = 1.0 - std::exp(-12.0 * air.light[c] / noon[c]);
            const double as_ground = air.light[c] * std::numbers::pi / (noon[c] + sky_noon[c]);
            v = v * air.transmittance[c] + tone + (as_ground - tone) * air.transmittance[c];
        }
        seen_colour[c] = static_cast<int>(std::lround(to_srgb(std::clamp(v, 0.0, 1.0)) * 255.0));
    }
    return seen_colour;
}

} // namespace

// The lit look's haze: surface.frag lights the ground
// and hazes it as the core's march does (atmosphere.glsl's ground_light and haze), by day
// and with the sun low; far ground fades into the sky's colours, near ground keeps its own.
TEST_CASE("GlobeView: the ground through the air as the core's march makes it") {
    const QSize size(200, 150);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_layers({}); // the fill's colour only
    view.set_lighting(true);
    view.set_time(1782039600.0); // 2026-06-21 11:00 UTC: the sun high in the south
    mapglobe::globe_scene::ViewState state;
    state.lon = 4.0;
    state.lat = 60.0;
    state.height = 10000.0;
    state.heading = 250.0;
    state.tilt = 84.0; // the horizon in the upper half
    view.apply_view_state(state);
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image = QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                              result.pixelSize.width(), result.pixelSize.height(),
                              QImage::Format_RGBA8888)
                           .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    QElapsedTimer timer;
    timer.start();
    while (view.scene().atmosphere_texture == 0 && timer.elapsed() < 10000) {
        frame_image();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    REQUIRE(view.scene().atmosphere_texture != 0);
    const auto tables = mapglobe::globe_atmosphere::earth_tables();
    const auto& camera = view.scene().camera;
    const auto fill = mapglobe::globe_tiles::DEFAULT_BACKGROUND;
    const std::array<double, 3> colour = {fill[0], fill[1], fill[2]};
    const double night = 0.35;
    // The largest difference from the core's, in levels of 255, over a grid of pixels on
    // the ground away from the horizon; and the most the air changes a pixel there
    struct Compared {
        int worst = 0;
        int samples = 0;
        int haze = 0;
    };
    auto against_core = [&](const QImage& image) {
        Compared out;
        for (int j = 0; j < 10; ++j) {
            for (int i = 0; i < 5; ++i) {
                const int x = 8 + i * 46;
                const int y = 6 + j * 15;
                const auto point = camera.ground_point(x + 0.5, y + 0.5);
                if (!point || !camera.ground_point(x + 0.5, y - 3.5)) {
                    continue; // the sky, or the horizon's rows
                }
                const auto sun = view.scene().sun_direction();
                const std::array<int, 3> want =
                    hazy_ground(*tables, camera.eye(), *point, sun, colour, night);
                const std::array<int, 3> clear =
                    hazy_ground(*tables, camera.eye(), *point, sun, colour, night, false);
                const QRgb got = image.pixel(x, y);
                out.worst =
                    std::max({out.worst, std::abs(qRed(got) - want[0]),
                              std::abs(qGreen(got) - want[1]), std::abs(qBlue(got) - want[2])});
                out.haze = std::max({out.haze, std::abs(want[0] - clear[0]),
                                     std::abs(want[1] - clear[1]), std::abs(want[2] - clear[2])});
                ++out.samples;
            }
        }
        return out;
    };
    const Compared day = against_core(frame_image());
    CHECK(day.samples >= 20);
    CHECK(day.worst <= 3);
    CHECK(day.haze > 20); // the far ground hazed

    // 2026-12-11 13:30 UTC: the sun 3 degrees up, in the south-west
    view.set_time(1796995800.0);
    const Compared low = against_core(frame_image());
    CHECK(low.samples >= 20);
    CHECK(low.worst <= 3);
    CHECK(low.haze > 20);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// The sun's shadows: a box 100 m tall on a flat ground
// in the afternoon sun casts its shadow east, as long as the sun's elevation says, and none
// with the shadows off; the box's sunny side stays lit.
TEST_CASE("GlobeView: a box's shadow on the ground, where the sun puts it") {
    const QSize size(200, 150);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    namespace gm = mapglobe::globe_math;
    GlobeView view;
    view.set_layers({}); // the fill's colour only
    view.set_sky(false);
    view.set_lighting(true);
    view.set_time(1774018800.0); // 2026-03-20 15:00 UTC: the sun some 45 degrees up in the west
    mapglobe::globe_scene::ViewState state;
    state.lon = 0.0;
    state.lat = 0.0;
    state.height = 600.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    view.apply_view_state(state);
    // A box of 20 x 20 m, 100 m tall, at (0, 0)
    const double d = 10.0 / 111320.0; // 10 m in degrees at the equator
    mapglobe::globe_objects::MeshItem box;
    for (const double h : {0.0, 100.0}) {
        box.points.push_back({-d, -d, h});
        box.points.push_back({d, -d, h});
        box.points.push_back({d, d, h});
        box.points.push_back({-d, d, h});
    }
    box.triangles = {{0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6},
                     {3, 0, 4}, {3, 4, 7}, {4, 5, 6}, {4, 6, 7}, {0, 2, 1}, {0, 3, 2}};
    box.colours = {"#ffd0d0d0"};
    box.altitude_mode = "msl";
    view.add_object(box, "box");
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image = QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                              result.pixelSize.width(), result.pixelSize.height(),
                              QImage::Format_RGBA8888)
                           .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    QElapsedTimer timer;
    timer.start();
    while (view.scene().atmosphere_texture == 0 && timer.elapsed() < 10000) {
        frame_image();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    REQUIRE(view.scene().atmosphere_texture != 0);
    const QImage shaded = frame_image();
    REQUIRE(view.scene().shadow_map != 0);
    REQUIRE_FALSE(view.scene().shadow_plan.cascades.empty());
    view.set_shadows(false);
    const QImage plain = frame_image();
    CHECK(view.scene().shadow_map == 0); // given back

    // Where the shadow falls: east, away from the sun, as far as its elevation says
    const auto& camera = view.scene().camera;
    const mapglobe::Vec3 sun = view.scene().sun_direction();
    const mapglobe::Vec3 up = gm::surface_normal(0.0, 0.0);
    const double elevation = std::asin(dot(up, sun));
    CAPTURE(elevation);
    REQUIRE(elevation > 0.6);
    REQUIRE(elevation < 1.0);
    REQUIRE(sun.y < -0.5); // the sun in the west (ECEF y is east at lon 0)
    const double length = 100.0 / std::tan(elevation);
    auto pixel_at = [&](double east_m, double north_m) {
        const auto at =
            camera.project(gm::geodetic_point(east_m / 111320.0, north_m / 111320.0, 0.0));
        REQUIRE(at.in_front);
        return QPoint(static_cast<int>(at.x), static_cast<int>(at.y));
    };
    auto grey = [](const QImage& image, QPoint p) {
        return qGray(image.pixel(p));
    };
    // Along the sun's azimuth from the box, past it
    const double east = -sun.y / std::hypot(sun.y, sun.z);
    const double north = -sun.z / std::hypot(sun.y, sun.z);
    for (const double along : {0.4, 0.7}) {
        const QPoint p = pixel_at(east * (10.0 + along * (length - 10.0)),
                                  north * (10.0 + along * (length - 10.0)));
        CAPTURE(p);
        CHECK(grey(shaded, p) < grey(plain, p) - 20);
    }
    // Beyond the shadow's end, and on the sunny side, the ground is as without shadows
    for (const double along : {1.4, -0.7}) {
        const QPoint p = pixel_at(east * along * length, north * along * length);
        CAPTURE(p);
        CHECK(std::abs(grey(shaded, p) - grey(plain, p)) <= 2);
    }
    // The box's top, in the sun, is not shaded by itself
    const QPoint top = [&] {
        const auto at = camera.project(gm::geodetic_point(0.0, 0.0, 100.0));
        return QPoint(static_cast<int>(at.x), static_cast<int>(at.y));
    }();
    CHECK(std::abs(grey(shaded, top) - grey(plain, top)) <= 2);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// A glTF model read through the Qt Host (its file, its PNG decoded) and drawn: three sheets
// seen from above, one facing up (textured), one facing down (single-sided: culled), one
// facing down but double-sided (drawn). Which side is the front depends on the backend's
// winding and its framebuffer's y; model.frag decides it from gl_FrontFacing.
TEST_CASE("GlobeView: a model's sheets, its single-sided back face culled") {
    const QSize size(200, 150);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    namespace gm = mapglobe::globe_math;
    namespace gw = mapglobe::gltf_writer;
    namespace gmod = mapglobe::globe_models;
    // The sheets: 60 m squares 10 m up, west (glTF's +X), in the middle, and east
    gw::Model model;
    const auto sheet = [](float x, bool up, int material) {
        gw::Mesh mesh;
        mesh.material = material;
        mesh.positions = {x - 30, 10, -30, x + 30, 10, -30, x + 30, 10, 30, x - 30, 10, 30};
        const float y = up ? 1.0f : -1.0f;
        mesh.normals = {0, y, 0, 0, y, 0, 0, y, 0, 0, y, 0};
        mesh.texcoords = {0, 0, 1, 0, 1, 1, 0, 1};
        // (+X, +Z) turn to -Y: anticlockwise from below
        mesh.indices = up ? std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2}
                          : std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3};
        return mesh;
    };
    gw::Material textured;
    textured.image = 0;
    gw::Material red;
    red.base_colour = {1.0, 0.0, 0.0, 1.0};
    gw::Material blue = red;
    blue.base_colour = {0.0, 0.0, 1.0, 1.0};
    blue.double_sided = true;
    model.materials = {textured, red, blue};
    QImage green(2, 2, QImage::Format_ARGB32);
    green.fill(QColor(0, 255, 0));
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    REQUIRE(green.save(&buffer, "PNG"));
    model.images = {{png.begin(), png.end()}};
    model.meshes = {sheet(80.0f, true, 0), sheet(0.0f, false, 1), sheet(-80.0f, false, 2)};
    model.nodes.resize(3);
    for (int k = 0; k < 3; ++k) {
        model.nodes[static_cast<std::size_t>(k)].mesh = k;
        model.roots.push_back(k);
    }
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("sheets.glb"));
    {
        const std::vector<std::uint8_t> bytes = gw::glb(model);
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
    }

    GlobeView view;
    view.set_layers({});
    view.set_sky(false);
    mapglobe::globe_scene::ViewState state;
    state.lon = 0.0;
    state.lat = 0.0;
    state.height = 300.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    view.apply_view_state(state);
    mapglobe::globe_objects::ModelItem item;
    item.model = path.toStdString();
    view.add_object(item, "sheets");
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image =
            QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                   result.pixelSize.width(), result.pixelSize.height(), QImage::Format_RGBA8888)
                .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    const auto ready = [&]() {
        const gmod::ModelFile* file = view.scene().models.file(item.model);
        return file != nullptr && file->state == gmod::FILE_READY;
    };
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 10000) {
        frame_image();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    REQUIRE(ready());
    const gmod::ModelFile* file = view.scene().models.file(item.model);
    CAPTURE(file->error);
    REQUIRE(file->images.size() == 1);
    CHECK(file->images[0].state == gmod::IMAGE_LOADED);
    const QImage image = frame_image();

    const auto& camera = view.scene().camera;
    const auto colour_at = [&](double east_m, double north_m, double height) {
        const auto at =
            camera.project(gm::geodetic_point(east_m / 111320.0, north_m / 111320.0, height));
        REQUIRE(at.in_front);
        return image.pixelColor(static_cast<int>(at.x), static_cast<int>(at.y));
    };
    const QColor ground = colour_at(0.0, 80.0, 0.0);
    const QColor west = colour_at(-80.0, 0.0, 10.0); // facing up, its texture
    const QColor middle = colour_at(0.0, 0.0, 10.0); // facing down: not drawn
    const QColor east = colour_at(80.0, 0.0, 10.0);  // facing down, double-sided
    CAPTURE(ground);
    CAPTURE(west);
    CAPTURE(middle);
    CAPTURE(east);
    CHECK(west.green() > 100);
    CHECK(west.green() > west.red() + 60);
    CHECK(west.green() > west.blue() + 60);
    CHECK(std::abs(middle.red() - ground.red()) <= 3);
    CHECK(std::abs(middle.green() - ground.green()) <= 3);
    CHECK(std::abs(middle.blue() - ground.blue()) <= 3);
    CHECK(east.blue() > 100);
    CHECK(east.blue() > east.red() + 60);
    CHECK(east.blue() > east.green() + 60);
    // Picked as drawn: the single-sided sheet's back is not hit
    const auto picked = [&](double east_m) {
        const auto at = camera.project(gm::geodetic_point(east_m / 111320.0, 0.0, 10.0));
        return view.scene().object_at(at.x, at.y);
    };
    CHECK(picked(-80.0) == std::pair<std::string, long long>{"sheets", 0});
    CHECK(picked(0.0).first.empty());
    CHECK(picked(80.0) == std::pair<std::string, long long>{"sheets", 2});
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// A 3D grid seen as a cloud: the 3D texture, the camera's depth pass and the volume
// pipeline on the app's backend. Seen from the south, level, a red cloud 12.2 km deep holds a
// blue wall halfway in: a ray beside the wall goes through all of it, one on the wall stops
// there, with the red of half the cloud over the blue.
TEST_CASE("GlobeView: a volume seen through, its rays stopped by a wall in it") {
    const QSize size(200, 120);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_sky(false); // black space behind
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.1;
    state.lat = 59.9;
    state.height = 500.0;
    state.heading = 0.0;
    state.tilt = 90.0;
    view.apply_view_state(state);
    mapglobe::globe_objects::ShapeItem wall;
    wall.rings = {{{10.09, 60.05, 1500.0}, {10.11, 60.05, 1500.0}}};
    wall.colour = "#ff0000ff";
    wall.extrude = true;
    wall.wall_colour = "#ff0000ff";
    view.add_object(wall, "wall");
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    auto frame_image = [&]() {
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view.render(cb, offscreen.target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({offscreen.colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        QImage image =
            QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                   result.pixelSize.width(), result.pixelSize.height(), QImage::Format_RGBA8888)
                .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    };
    // The wall at the middle of the view, a little above the camera's height (space behind,
    // above the horizon); beside it, 40 pixels left
    const int x = size.width() / 2;
    const int y = size.height() / 2 - 4;
    const QImage before = frame_image();
    CAPTURE(qRed(before.pixel(x, y)));
    CAPTURE(qBlue(before.pixel(x, y)));
    REQUIRE(qBlue(before.pixel(x, y)) > 200);
    REQUIRE(qRed(before.pixel(x - 40, y)) < 30);

    mapglobe::globe_objects::Grid3DItem cloud;
    cloud.frame = mapglobe::globe_grids::LonLatFrame{10.0, 60.0, 0.01, 0.01};
    cloud.cols = 21;
    cloud.rows = 11;
    cloud.heights = {250.0, 750.0, 1250.0, 1750.0};
    cloud.levels.assign(21 * 11 * 4, 0.5f);
    cloud.colours = {"#1aff0000"};
    view.add_object(cloud, "cloud");
    const QImage after = frame_image();
    const QRgb beside = after.pixel(x - 40, y);
    const QRgb on_wall = after.pixel(x, y);
    CAPTURE(qRed(beside));
    CAPTURE(qRed(on_wall));
    CAPTURE(qBlue(on_wall));
    // About 1 - 0.9^12.2 = 0.72 of red beside it, 1 - 0.9^6.1 = 0.47 over the wall (the
    // colour's opacity 0x1a / 255, about 0.1)
    CHECK(qRed(beside) > 160);
    CHECK(qRed(beside) < 210);
    CHECK(qRed(on_wall) > 95);
    CHECK(qRed(on_wall) < 145);
    CHECK(qBlue(on_wall) > 110);
    CHECK(qBlue(on_wall) < 160);

    view.remove_object_id("cloud");
    CHECK(qRed(frame_image().pixel(x - 40, y)) < 30);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// A radar's volume seen from straight above its centre, north up: 36 rays of 10 degrees, those
// from 0 to 90 degrees blue (0.9), the others red (0.1), opaque. North, between its last ray
// and its first, the levels blend across the seam to about 0.5 (green; the middle of the view
// is half a pixel, about 1 degree, east of north there); south and west red, north-east blue.
TEST_CASE("GlobeView: a radar's volume blends across the seam between its last ray and its "
          "first") {
    const QSize size(200, 120);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_sky(false);
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.0;
    state.lat = 60.0;
    state.height = 30000.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    view.apply_view_state(state);
    mapglobe::globe_objects::Grid3DItem radar;
    radar.frame = mapglobe::globe_grids::PolarFrame{10.0, 60.0, 250.0, 500.0, 5.0, 10.0};
    radar.cols = 100;
    radar.rows = 36;
    radar.elevations = {10.0};
    radar.beam_width = 20.0;
    for (int ray = 0; ray < 36; ++ray) {
        radar.levels.insert(radar.levels.end(), 100, ray < 9 ? 0.9f : 0.1f);
    }
    radar.colours = {"#ffff0000", "#ff00ff00", "#ff0000ff"};
    radar.opacity_distance = 100.0;
    view.add_object(radar, "radar");
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    QRhiCommandBuffer* cb = nullptr;
    REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
    view.render(cb, offscreen.target.get());
    QRhiReadbackResult result;
    QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
    readback->readBackTexture({offscreen.colour.get()}, &result);
    cb->resourceUpdate(readback);
    REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
    QImage image =
        QImage(reinterpret_cast<const uchar*>(result.data.constData()), result.pixelSize.width(),
               result.pixelSize.height(), QImage::Format_RGBA8888)
            .copy();
    if (rhi->isYUpInFramebuffer()) {
        image = image.flipped(Qt::Vertical);
    }
    const int x = size.width() / 2;
    const int y = size.height() / 2;
    const auto is = [&](int px, int py, int channel) {
        const QRgb c = image.pixel(px, py);
        const int values[3] = {qRed(c), qGreen(c), qBlue(c)};
        CAPTURE(px);
        CAPTURE(py);
        CAPTURE(values[0]);
        CAPTURE(values[1]);
        CAPTURE(values[2]);
        for (int k = 0; k < 3; ++k) {
            CHECK((k == channel ? values[k] > 150 : values[k] < 100));
        }
    };
    is(x, y - 30, 1);      // north: the seam
    is(x, y + 30, 0);      // south
    is(x - 30, y, 0);      // west
    is(x + 21, y - 21, 2); // north-east
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

namespace {

/// The view drawn once into the offscreen target and read back, its top row first.
QImage drawn(QRhi* rhi, GlobeView& view, Offscreen& offscreen) {
    QRhiCommandBuffer* cb = nullptr;
    REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
    view.render(cb, offscreen.target.get());
    QRhiReadbackResult result;
    QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
    readback->readBackTexture({offscreen.colour.get()}, &result);
    cb->resourceUpdate(readback);
    REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
    QImage image =
        QImage(reinterpret_cast<const uchar*>(result.data.constData()), result.pixelSize.width(),
               result.pixelSize.height(), QImage::Format_RGBA8888)
            .copy();
    return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
}

} // namespace

// A volume's colours seen from straight above: three columns of levels -0.5, 0.1 and 0.9
// under three opaque colours (red, green, blue) and a white below colour. Each cell takes one
// colour, or the levels blend (smooth): between the first two columns' centres the blend is
// still below 0 (white) where the nearest cell is the second (red), and between the last two
// it passes the green that the nearest cells skip. Without a below colour the first column is
// not drawn.
TEST_CASE("GlobeView: a volume's colours, each cell's or blended, and the below colour") {
    const QSize size(200, 120);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_layers({}); // the fill's colour under it
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.02;
    state.lat = 60.0;
    state.height = 6000.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    view.apply_view_state(state);
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    const QImage ground = drawn(rhi, view, offscreen);

    mapglobe::globe_objects::Grid3DItem cloud;
    cloud.frame = mapglobe::globe_grids::LonLatFrame{10.0, 60.0, 0.02, 0.02};
    cloud.cols = 3;
    cloud.rows = 1;
    cloud.heights = {1000.0, 2000.0};
    cloud.levels = {-0.5f, 0.1f, 0.9f, -0.5f, 0.1f, 0.9f};
    cloud.colours = {"#ffff0000", "#ff00ff00", "#ff0000ff"};
    cloud.below_colour = "#ffffffff";
    cloud.opacity_distance = 1.0;
    // The pixel over a column position at the cloud's top (2500 m); the rays lean outwards
    // by less than a tenth of a column to where they meet the first cells
    const auto& camera = view.scene().camera;
    auto pixel_at = [&](double column) {
        const auto p = camera.project(
            mapglobe::globe_math::geodetic_to_ecef_scalar(10.0 + 0.02 * column, 60.0, 2500.0));
        REQUIRE(p.in_front);
        return QPoint(static_cast<int>(p.x), static_cast<int>(p.y));
    };
    auto colour_is = [&](const QImage& image, double column, QRgb want) {
        const QPoint at = pixel_at(column);
        const QRgb got = image.pixel(at);
        CAPTURE(column);
        CAPTURE(at.x());
        CAPTURE(qRed(got));
        CAPTURE(qGreen(got));
        CAPTURE(qBlue(got));
        CHECK(std::abs(qRed(got) - qRed(want)) <= 8);
        CHECK(std::abs(qGreen(got) - qGreen(want)) <= 8);
        CHECK(std::abs(qBlue(got) - qBlue(want)) <= 8);
    };
    const QRgb white = qRgb(255, 255, 255);
    const QRgb red = qRgb(255, 0, 0);
    const QRgb green = qRgb(0, 255, 0);
    const QRgb blue = qRgb(0, 0, 255);

    // What a pick there finds: the cell of the top layer (its index (1 x 1 + 0) x 3 + col),
    // or nothing
    auto picked = [&](double column) {
        const QPoint at = pixel_at(column);
        return view.object_at(at.x() + 0.5, at.y() + 0.5);
    };
    using Picked = std::pair<std::string, long long>;

    cloud.smooth = false;
    view.add_object(cloud, "cloud");
    const QImage nearest = drawn(rhi, view, offscreen);
    colour_is(nearest, 0.0, white);
    colour_is(nearest, 0.75, red);
    colour_is(nearest, 1.35, red);
    colour_is(nearest, 2.0, blue);
    CHECK(picked(0.0) == Picked{"cloud", 3});
    CHECK(picked(0.75) == Picked{"cloud", 4});
    CHECK(picked(2.0) == Picked{"cloud", 5});

    cloud.smooth = true;
    view.add_object(cloud, "cloud");
    const QImage blended = drawn(rhi, view, offscreen);
    colour_is(blended, 0.0, white);
    colour_is(blended, 0.75, white); // -0.05
    colour_is(blended, 1.35, green); // 0.38
    colour_is(blended, 2.0, blue);
    CHECK(picked(0.75) == Picked{"cloud", 4}); // of the cells blended, the one that weighs most

    cloud.below_colour = "";
    view.add_object(cloud, "cloud");
    const QImage without_below = drawn(rhi, view, offscreen);
    colour_is(without_below, 0.0, ground.pixel(pixel_at(0.0)));
    colour_is(without_below, 2.0, blue);
    CHECK(picked(0.0).first.empty()); // seen through, picked through
    CHECK(picked(2.0) == Picked{"cloud", 5});
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// A colour's opacity is per true metre: seen from straight above, a layer 2 km thick of a red
// half opaque over 1 km covers 1 - 0.5^2 of the ground, and as much when the vertical
// exaggeration draws it twice as thick (the mean of 9 x 9 pixels, over the first step's
// dither).
TEST_CASE("GlobeView: a volume's opacity per true metre, exaggerated or not") {
    const QSize size(200, 120);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_layers({});
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.02;
    state.lat = 60.02;
    state.height = 9000.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    view.apply_view_state(state);
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    const int x = size.width() / 2;
    const int y = size.height() / 2;
    auto mean = [&](const QImage& image) {
        std::array<double, 3> sum{};
        for (int j = -4; j <= 4; ++j) {
            for (int i = -4; i <= 4; ++i) {
                const QRgb c = image.pixel(x + i, y + j);
                sum[0] += qRed(c);
                sum[1] += qGreen(c);
                sum[2] += qBlue(c);
            }
        }
        for (double& s : sum) {
            s /= 81.0;
        }
        return sum;
    };
    const auto ground = mean(drawn(rhi, view, offscreen));

    mapglobe::globe_objects::Grid3DItem cloud;
    cloud.frame = mapglobe::globe_grids::LonLatFrame{10.0, 60.0, 0.01, 0.01};
    cloud.cols = 5;
    cloud.rows = 5;
    for (int k = 0; k < 20; ++k) {
        cloud.heights.push_back(550.0 + 100.0 * k); // from 500 m to 2500 m
    }
    cloud.levels.assign(20 * 5 * 5, 0.5f);
    cloud.colours = {"#80ff0000"};
    cloud.opacity_distance = 1000.0;
    view.add_object(cloud, "cloud");
    const double through = std::pow(1.0 - 128.0 / 255.0, 2.0);
    const std::array<double, 3> want = {255.0 * (1.0 - through) + ground[0] * through,
                                        ground[1] * through, ground[2] * through};
    for (const double exaggeration : {1.0, 2.0}) {
        CAPTURE(exaggeration);
        view.set_vertical_exaggeration(exaggeration);
        drawn(rhi, view, offscreen);
        const auto got = mean(drawn(rhi, view, offscreen));
        CAPTURE(got[0]);
        CAPTURE(got[1]);
        CAPTURE(got[2]);
        CAPTURE(want[0]);
        CAPTURE(want[1]);
        CHECK(std::abs(got[0] - want[0]) < 3.0);
        CHECK(std::abs(got[1] - want[1]) < 3.0);
        CHECK(std::abs(got[2] - want[2]) < 3.0);
    }
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}

// The lit look: a volume keeps its own colours, unlit, behind the air between it and the eye
// (atmosphere.glsl's haze, as volume.frag uses it). An opaque green cloud some 55 km north,
// seen level from 3 km up, is its own green in the flat look, and in the lit look the green
// that the core's march gives at its near face (the first step in its cells lies up to half a
// row beyond: a quarter of a row on average).
TEST_CASE("GlobeView: a volume in the lit look, behind the haze as the core's march makes it") {
    const QSize size(200, 120);
    Offscreen offscreen(size);
    QRhi* rhi = offscreen.rhi.get();
    if (rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    GlobeView view;
    view.set_layers({});
    view.set_time(1782039600.0); // 2026-06-21 11:00 UTC: the sun high in the south
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.0;
    state.lat = 59.5;
    state.height = 3000.0;
    state.heading = 0.0;
    state.tilt = 90.0;
    view.apply_view_state(state);
    mapglobe::globe_objects::Grid3DItem cloud;
    cloud.frame = mapglobe::globe_grids::LonLatFrame{9.9, 60.0, 0.01, 0.005};
    cloud.cols = 21;
    cloud.rows = 10;
    cloud.heights = {2000.0, 4000.0}; // from 1000 m to 5000 m
    cloud.levels.assign(2 * 10 * 21, 0.5f);
    cloud.colours = {"#ff00ff00"};
    cloud.opacity_distance = 1.0;
    view.add_object(cloud, "cloud");
    view.initialize(rhi, offscreen.target.get(), 1, size.width(), size.height());
    const int x = size.width() / 2;
    const int y = size.height() / 2;
    const QRgb flat = drawn(rhi, view, offscreen).pixel(x, y);
    CAPTURE(qRed(flat));
    CAPTURE(qGreen(flat));
    CAPTURE(qBlue(flat));
    CHECK(qRed(flat) <= 2);
    CHECK(qGreen(flat) >= 253);
    CHECK(qBlue(flat) <= 2);

    view.set_lighting(true);
    QElapsedTimer timer;
    timer.start();
    while (view.scene().atmosphere_texture == 0 && timer.elapsed() < 10000) {
        drawn(rhi, view, offscreen);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    REQUIRE(view.scene().atmosphere_texture != 0);
    const QRgb lit = drawn(rhi, view, offscreen).pixel(x, y);

    // The near face: where the pixel's ray reaches the first row's southern edge
    const auto& camera = view.scene().camera;
    const auto ray = camera.pixel_ray(x + 0.5, y + 0.5);
    const double edge = 60.0 - 0.5 * 0.005;
    double before = 0.0;
    double beyond = 100000.0;
    for (int k = 0; k < 60; ++k) {
        const double middle = 0.5 * (before + beyond);
        const auto g = mapglobe::globe_math::point_to_geodetic(ray.origin + ray.direction * middle);
        (g.lat < edge ? before : beyond) = middle;
    }
    const mapglobe::Vec3 face = ray.origin + ray.direction * before;
    const auto at = mapglobe::globe_math::point_to_geodetic(face);
    CAPTURE(at.lon);
    CAPTURE(at.height);
    REQUIRE(at.lon > 9.9);
    REQUIRE(at.lon < 10.1);
    REQUIRE(at.height > 1500.0);
    REQUIRE(at.height < 4500.0);
    const auto tables = mapglobe::globe_atmosphere::earth_tables();
    const std::array<int, 3> want =
        hazy_ground(*tables, camera.eye(), face + ray.direction * (0.25 * 556.0),
                    view.scene().sun_direction(), {0.0, 1.0, 0.0}, 0.35, true, false);
    CAPTURE(qRed(lit));
    CAPTURE(qGreen(lit));
    CAPTURE(qBlue(lit));
    CAPTURE(want[0]);
    CAPTURE(want[1]);
    CAPTURE(want[2]);
    CHECK(std::abs(qRed(lit) - want[0]) <= 3);
    CHECK(std::abs(qGreen(lit) - want[1]) <= 3);
    CHECK(std::abs(qBlue(lit) - want[2]) <= 3);
    // The air shows: far from the flat look's green
    CHECK(std::abs(want[0] - 0) + std::abs(want[1] - 255) + std::abs(want[2] - 0) > 40);
    view.release_resources();
    view.shutdown();
    CHECK(rhi->isDeviceLost() == false);
}
