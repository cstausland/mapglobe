// Several globes in one program: the hosts share one loader, so that a tile several views
// ask for at once is downloaded, read and decoded once, the store files have one writer, and
// views of the same height sources share one height layer, and the models' files parsed.
// Nothing set in one view shows in another.

#include <doctest/doctest.h>

#include "../../tools/gltf_writer.hpp"
#include "test_server.hpp"

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/qt/globe_qt_host.hpp>
#include <mapglobe/qt/globe_view.hpp>

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <array>
#include <map>
#include <memory>
#include <rhi/qrhi.h>
#include <string>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gh = mapglobe::globe_heights;
namespace go = mapglobe::globe_objects;
namespace mq = mapglobe::qt;
using mapglobe_test::TileServer;
using mapglobe_test::wait_until;

namespace {

/// A PNG of `side` x `side` pixels in one colour.
QByteArray png(int side, QColor colour) {
    QImage image(side, side, QImage::Format_RGBA8888);
    image.fill(colour);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

/// A Terrarium tile of 4 x 4 pixels, all at `height` metres.
QByteArray terrarium(int height) {
    const int v = height + 32768;
    return png(4, QColor(v / 256, v % 256, 0));
}

struct Answers : gd::HostListener {
    std::map<gd::RequestId, std::string> got;
    void image_ready(gd::RequestId id, int width, int height,
                     std::span<const std::uint8_t> /*rgba*/) override {
        got[id] = "ready " + std::to_string(width) + "x" + std::to_string(height);
    }
    void image_failed(gd::RequestId id, bool missing, double /*retry_after*/) override {
        got[id] = missing ? "failed, missing" : "failed";
    }
    void tile_missing(gd::RequestId id) override { got[id] = "recorded missing"; }
};

/// A QRhi as a window has one (Direct3D 11 on Windows, else the Null backend), with render
/// targets to draw views into: two views in one window share its QRhi.
struct Window {
    struct Target {
        std::unique_ptr<QRhiTexture> colour;
        std::unique_ptr<QRhiRenderBuffer> depth;
        std::unique_ptr<QRhiTextureRenderTarget> target;
        std::unique_ptr<QRhiRenderPassDescriptor> render_pass;
    };
    std::unique_ptr<QRhi> rhi;
    std::vector<std::unique_ptr<Target>> targets;

    Window() {
#ifdef Q_OS_WIN
        QRhiD3D11InitParams d3d;
        rhi.reset(QRhi::create(QRhi::D3D11, &d3d));
#endif
        if (!rhi) {
            QRhiNullInitParams null_params;
            rhi.reset(QRhi::create(QRhi::Null, &null_params));
        }
        REQUIRE(rhi);
    }
    ~Window() {
        targets.clear(); // before the QRhi
    }
    Target& add_target(QSize size) {
        auto t = std::make_unique<Target>();
        t->colour.reset(rhi->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget));
        REQUIRE(t->colour->create());
        t->depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, size, 1));
        REQUIRE(t->depth->create());
        QRhiTextureRenderTargetDescription description{QRhiColorAttachment(t->colour.get())};
        description.setDepthStencilBuffer(t->depth.get());
        t->target.reset(rhi->newTextureRenderTarget(description));
        t->render_pass.reset(t->target->newCompatibleRenderPassDescriptor());
        t->target->setRenderPassDescriptor(t->render_pass.get());
        REQUIRE(t->target->create());
        targets.push_back(std::move(t));
        return *targets.back();
    }
};

/// A view drawn into a window's target.
struct Shown {
    mq::GlobeView* view;
    Window* window;
    Window::Target* target;

    QImage frame() const {
        QRhi* rhi = window->rhi.get();
        QRhiCommandBuffer* cb = nullptr;
        REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
        view->render(cb, target->target.get());
        QRhiReadbackResult result;
        QRhiResourceUpdateBatch* readback = rhi->nextResourceUpdateBatch();
        readback->readBackTexture({target->colour.get()}, &result);
        cb->resourceUpdate(readback);
        REQUIRE(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
        if (result.data.isEmpty()) {
            return {};
        }
        QImage image =
            QImage(reinterpret_cast<const uchar*>(result.data.constData()),
                   result.pixelSize.width(), result.pixelSize.height(), QImage::Format_RGBA8888)
                .copy();
        return rhi->isYUpInFramebuffer() ? image.flipped(Qt::Vertical) : image;
    }
};

bool reddish(QRgb pixel) {
    return qRed(pixel) > 150 && qGreen(pixel) < 80 && qBlue(pixel) < 80;
}

} // namespace

TEST_CASE("QtHost: the hosts of a program share a loader; a tile asked for at once comes once") {
    TileServer server;
    server.responses["/1/0/0.png"] = {200, "Content-Type: image/png\r\n", png(4, Qt::green)};
    server.responses["/1/1/0.png"] = {200, "Content-Type: image/png\r\n", png(4, Qt::green)};
    server.responses["/bad.png"] = {400, {}, {}};
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    std::array<Answers, 3> answers;
    auto a = std::make_unique<mq::QtHost>([] {});
    auto b = std::make_unique<mq::QtHost>([] {});
    auto c = std::make_unique<mq::QtHost>([] {});
    a->set_listener(&answers[0]);
    b->set_listener(&answers[1]);
    c->set_listener(&answers[2]);
    CHECK(&a->loader() == &b->loader());
    CHECK(&a->loader() == &c->loader());
    CHECK(&a->stores() == &c->stores());
    mq::QtLoader& loader = a->loader();

    // The same tile, asked for by three hosts at once (each with its own request ids)
    gd::StoreTile tile;
    tile.store = dir.filePath(QStringLiteral("t.gpkg")).toStdString();
    tile.name = "t";
    tile.z = 1;
    tile.entry = R"({"title": "T", "projection": "EPSG:3857",
      "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 10018754.171394622,
      "matrix_size_z0": [1, 1], "tile_size": 4, "min_zoom": 0, "max_zoom": 1, "format": "png"})";
    a->fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile, 1);
    b->fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile, 7);
    c->fetch_tile(server.url("/1/0/0.png"), "MapGlobe test", tile, 9);
    REQUIRE(wait_until([&] { return answers[2].got.size() == 1; }));
    wait_until([] { return false; }, 100); // nothing more comes
    CHECK(answers[0].got == std::map<gd::RequestId, std::string>{{1, "ready 4x4"}});
    CHECK(answers[1].got == std::map<gd::RequestId, std::string>{{7, "ready 4x4"}});
    CHECK(answers[2].got == std::map<gd::RequestId, std::string>{{9, "ready 4x4"}});
    CHECK(server.requests == 1);
    CHECK(loader.downloads_started() == 1);

    // One host drops its requests: the others' still come
    a->fetch_tile(server.url("/1/1/0.png"), "MapGlobe test", tile, 2);
    b->fetch_tile(server.url("/1/1/0.png"), "MapGlobe test", tile, 8);
    a->cancel_requests();
    REQUIRE(wait_until([&] { return answers[1].got.size() == 2; }));
    wait_until([] { return false; }, 100);
    CHECK(answers[1].got[8] == "ready 4x4");
    CHECK_FALSE(answers[0].got.contains(2));
    CHECK(server.requests == 2);

    // A 400 counts as missing for the host that says so only
    a->set_bad_request_missing(true);
    a->fetch_tile(server.url("/bad.png"), "MapGlobe test", gd::StoreTile{}, 3);
    b->fetch_tile(server.url("/bad.png"), "MapGlobe test", gd::StoreTile{}, 10);
    REQUIRE(wait_until([&] { return answers[0].got.contains(3) && answers[1].got.contains(10); }));
    CHECK(answers[0].got[3] == "failed, missing");
    CHECK(answers[1].got[10] == "failed");
    CHECK(server.requests == 3);

    // The height layer's bytes: one download for two hosts
    gd::BytesAnswer got_a;
    gd::BytesAnswer got_b;
    a->fetch_tile_bytes(server.url("/1/0/0.png"), "MapGlobe test", gd::StoreTile{},
                        [&](gd::BytesAnswer answer) { got_a = std::move(answer); });
    b->fetch_tile_bytes(server.url("/1/0/0.png"), "MapGlobe test", gd::StoreTile{},
                        [&](gd::BytesAnswer answer) { got_b = std::move(answer); });
    REQUIRE(wait_until([&] {
        return got_a.result == gd::BytesAnswer::Result::bytes &&
               got_b.result == gd::BytesAnswer::Result::bytes;
    }));
    CHECK(got_a.data == got_b.data);
    CHECK(got_a.downloaded);
    CHECK(server.requests == 4);

    // A host that shuts down: its height layer's call under way is answered failed, and the
    // loader goes on for the others
    std::optional<gd::BytesAnswer> late;
    a->fetch_tile_bytes(server.url("/1/1/0.png"), "MapGlobe test", gd::StoreTile{},
                        [&](gd::BytesAnswer answer) { late = std::move(answer); });
    a->shutdown();
    REQUIRE(wait_until([&] { return late.has_value(); }));
    CHECK(late->result == gd::BytesAnswer::Result::failed);
    CHECK_FALSE(a->can_download());
    CHECK(b->can_download());
    CHECK_FALSE(loader.stopped());
    // When every host has shut down, the loader stops; a new host gets a new one
    b->shutdown();
    CHECK_FALSE(loader.stopped());
    c->shutdown();
    CHECK(loader.stopped());
    mq::QtHost d([] {});
    CHECK(&d.loader() != &loader);
    CHECK_FALSE(d.loader().stopped());
    d.shutdown();
}

TEST_CASE("GlobeView: three views in one program, each its own, sharing the downloads, the "
          "heights and the models") {
    // Tiles of 16 pixels to zoom 3, and heights, from a local server
    TileServer server;
    for (int z = 0; z <= 3; ++z) {
        for (int x = 0; x < (1 << z); ++x) {
            for (int y = 0; y < (1 << z); ++y) {
                const std::string path = "/" + std::to_string(z) + "/" + std::to_string(x) + "/" +
                                         std::to_string(y) + ".png";
                server.responses[QByteArray::fromStdString(path)] = {
                    200, "Content-Type: image/png\r\n", png(16, QColor(40, 90, 160))};
            }
        }
    }
    server.responses["/h/0/0/0.png"] = {200, "Content-Type: image/png\r\n", terrarium(500)};
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    {
        QFile json(dir.filePath(QStringLiteral("basemaps.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(
            R"({"test": {"title": "Test", "projection": "EPSG:3857",
              "top_left": [-20037508.342789244, 20037508.342789244],
              "resolution_z0": 2504688.542848654, "matrix_size_z0": [1, 1], "tile_size": 16,
              "min_zoom": 0, "max_zoom": 3, "format": "png", "folder": "test",
              "url_template": ")" +
            server.url("/{z}/{x}/{y}.png") + R"("}})"));
    }
    {
        QFile json(dir.filePath(QStringLiteral("heights.json")));
        REQUIRE(json.open(QIODevice::WriteOnly));
        json.write(QByteArray::fromStdString(
            R"({"test_heights": {"title": "Test heights", "projection": "EPSG:3857",
              "top_left": [-20037508.342789244, 20037508.342789244],
              "resolution_z0": 10018754.171394622, "matrix_size_z0": [1, 1], "tile_size": 4,
              "min_zoom": 0, "max_zoom": 0, "format": "png", "encoding": "terrarium",
              "folder": "test_heights", "url_template": ")" +
            server.url("/h/{z}/{x}/{y}.png") + R"("}})"));
    }
    // A red box 2 km across, as a model
    namespace gw = mapglobe::gltf_writer;
    gw::Model model;
    gw::Material red;
    red.base_colour = {1.0, 0.0, 0.0, 1.0};
    model.materials = {red};
    gw::Mesh box = gw::box({2000.0f, 2000.0f, 2000.0f}, {0.0f, 1000.0f, 0.0f});
    box.material = 0;
    model.meshes = {box};
    model.nodes.resize(1);
    model.nodes[0].mesh = 0;
    model.roots = {0};
    const QString model_path = dir.filePath(QStringLiteral("box.glb"));
    {
        const std::vector<std::uint8_t> bytes = gw::glb(model);
        QFile file(model_path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
    }

    // Two views in one window, the third in a second window
    const QSize size(240, 180);
    Window first;
    Window second;
    if (first.rhi->backend() == QRhi::Null) {
        return; // no pixels to look at
    }
    mq::GlobeView a(dir.path(), QStringLiteral("test"));
    mq::GlobeView b(dir.path(), QStringLiteral("test"));
    mq::GlobeView c(dir.path(), QStringLiteral("test"));
    const std::array<Shown, 3> views = {Shown{&a, &first, &first.add_target(size)},
                                        Shown{&b, &first, &first.add_target(size)},
                                        Shown{&c, &second, &second.add_target(size)}};
    CHECK(&a.host().loader() == &b.host().loader());
    CHECK(&a.host().loader() == &c.host().loader());
    mapglobe::globe_scene::ViewState state;
    state.lon = 10.0;
    state.lat = 60.0;
    state.height = 60000.0;
    state.heading = 0.0;
    state.tilt = 0.0;
    go::ModelItem item;
    item.model = model_path.toStdString();
    item.lon = 10.0;
    item.lat = 60.0;
    for (const Shown& shown : views) {
        shown.view->set_sky(false);
        shown.view->apply_view_state(state);
        shown.view->set_terrain(true);
        shown.view->add_object(item, "box");
        shown.view->initialize(shown.window->rhi.get(), shown.target->target.get(), 1, size.width(),
                               size.height());
    }
    // The heights are one layer for the three
    CHECK(&a.heights() == &b.heights());
    CHECK(&a.heights() == &c.heights());

    const auto draw_all = [&] {
        std::array<QImage, 3> images;
        for (int rounds = 0; rounds < 200; ++rounds) {
            bool busy = false;
            for (std::size_t k = 0; k < views.size(); ++k) {
                images[k] = views[k].frame();
                busy = busy || views[k].view->is_busy();
            }
            if (!busy) {
                break;
            }
            wait_until([] { return false; }, 20);
        }
        return images;
    };
    std::array<QImage, 3> images = draw_all();
    for (const Shown& shown : views) {
        CHECK_FALSE(shown.view->is_busy());
    }

    // Each tile and the height tile downloaded once, however many views drew them
    CAPTURE(server.requests);
    CHECK(server.requests > 1);
    for (const auto& [path, count] : server.asked) {
        CAPTURE(path.toStdString());
        CHECK(count == 1);
    }
    // The model's file parsed once: the three scenes have the same model
    const auto* file_a = a.scene().models.file(item.model);
    const auto* file_b = b.scene().models.file(item.model);
    const auto* file_c = c.scene().models.file(item.model);
    REQUIRE(file_a != nullptr);
    REQUIRE(file_b != nullptr);
    REQUIRE(file_c != nullptr);
    REQUIRE(file_a->asset != nullptr);
    CHECK(file_b->asset == file_a->asset);
    CHECK(file_c->asset == file_a->asset);

    // The same view in each, the box at the middle
    const QPoint middle(size.width() / 2, size.height() / 2);
    for (std::size_t k = 0; k < views.size(); ++k) {
        CAPTURE(k);
        REQUIRE(!images[k].isNull());
        CHECK(reddish(images[k].pixel(middle)));
        CHECK(images[k] == images[0]);
    }

    // What is set in one view stays in it
    a.remove_object_id("box");
    a.set_field_of_view(20.0);
    a.set_vertical_exaggeration(3.0);
    b.set_layers({"natural_earth"});
    mapglobe::globe_scene::ViewState moved = state;
    moved.lon = 11.0;
    c.apply_view_state(moved);
    images = draw_all();
    CHECK_FALSE(reddish(images[0].pixel(middle)));
    CHECK(reddish(images[1].pixel(middle)));
    CHECK(a.field_of_view() == 20.0);
    CHECK(b.field_of_view() == 40.0);
    CHECK(c.field_of_view() == 40.0);
    CHECK(b.vertical_exaggeration() == 1.0);
    CHECK(c.vertical_exaggeration() == 1.0);
    CHECK(a.layer_names() == std::vector<std::string>{"natural_earth", "test"});
    CHECK(b.layer_names() == std::vector<std::string>{"natural_earth"});
    CHECK(a.scene().camera.lon == doctest::Approx(10.0));
    CHECK(b.scene().camera.lon == doctest::Approx(10.0));
    CHECK(c.scene().camera.lon == doctest::Approx(11.0));
    CHECK(images[1] != images[0]);
    CHECK(images[2] != images[1]);
    // b still draws the model the three share
    CHECK(b.scene().models.file(item.model)->asset == file_c->asset);

    // One view goes: the others go on drawing, and downloading
    a.release_resources();
    a.shutdown();
    CHECK_FALSE(b.host().loader().stopped());
    moved.lon = 12.0;
    c.apply_view_state(moved);
    const int before = server.requests;
    for (int rounds = 0; rounds < 200 && (rounds == 0 || c.is_busy()); ++rounds) {
        views[2].frame();
        wait_until([] { return false; }, 20);
    }
    CHECK_FALSE(c.is_busy());
    CHECK(server.requests >= before);
    for (const Shown& shown : {views[1], views[2]}) {
        shown.view->release_resources();
        shown.view->shutdown();
    }
    CHECK(c.host().loader().stopped());
}
