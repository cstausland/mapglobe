// OffscreenGlobe: a globe drawn off the screen, without a widget: a GlobeView with a QRhi of
// its own, drawing frames of a stated size in pixels from its own camera, and handing back
// each frame's colour and each pixel's distance from the eye (a range image).
//
// The QRhi: Direct3D 11 on Windows, Metal on macOS and iOS, OpenGL elsewhere (which needs a
// QGuiApplication); with QSG_RHI_PREFER_SOFTWARE_RENDERER=1 a software one where there is
// one (WARP), as for the widgets. Its frames are drawn as GlobeWidget's are: four samples a
// pixel where the device has them, resolved into an RGBA8 texture, so that at one size,
// pixel ratio and graphics API the two give the same pixels.
//
// Frames are drawn when the application asks for one (render, settle), not when the globe
// would want one. Tiles, heights and images come through the event loop: settle() runs it
// while it waits for them.

#pragma once

#include <mapglobe/qt/globe_view.hpp>

#include <QImage>
#include <QString>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mapglobe::qt {

/// A frame drawn off the screen: width x height pixels, the top row first.
struct OffscreenFrame {
    int width = 0;
    int height = 0;
    /// The colour, four bytes a pixel (red, green, blue, alpha), as a widget shows it.
    std::vector<std::uint8_t> rgba;
    /// Each pixel's distance from the eye in metres, to the ground or the opaque mesh or
    /// model drawn there, within the depth buffer's precision; +infinity where there is none
    /// (space, the sky, and what only lines, points and labels cover). Empty when it was not
    /// asked for, or the device cannot draw it. The ground is the mesh drawn: flat between its
    /// vertices, 32 steps to a side of a tile, so a little inside the ellipsoid. With large
    /// tiles (the bundled map alone) a range can be some 100 m longer than to the ellipsoid.
    std::vector<float> ranges;

    /// The colour as an image (Format_RGBA8888).
    QImage image() const;
};

/// Owner: the application.
class OffscreenGlobe {
public:
    /// A globe drawn width x height pixels large; pixel_ratio device pixels a logical pixel
    /// (lines, points and labels are as wide as a widget's at that ratio; 1 for a sensor's
    /// image). tiles_dir and tile_set_name are GlobeView's. Throws std::invalid_argument as
    /// set_size does.
    OffscreenGlobe(int width, int height, double pixel_ratio = 1.0, const QString& tiles_dir = {},
                   const QString& tile_set_name = {});
    ~OffscreenGlobe();
    OffscreenGlobe(const OffscreenGlobe&) = delete;
    OffscreenGlobe& operator=(const OffscreenGlobe&) = delete;

    /// False when no QRhi could be made (error() says why): render() then gives empty
    /// frames.
    bool is_valid() const;
    const std::string& error() const { return error_; }
    /// The globe: its layers, objects, camera and look, as a widget's.
    GlobeView& view() { return *view_; }
    const GlobeView& view() const { return *view_; }

    /// The frames' size. Throws std::invalid_argument for a side under 1 pixel or over the
    /// device's largest texture, or a pixel ratio that is not above 0.
    void set_size(int width, int height, double pixel_ratio = 1.0);
    int width() const { return width_; }
    int height() const { return height_; }
    double pixel_ratio() const { return pixel_ratio_; }

    /// Draw frames, running the event loop between them, until nothing is on its way
    /// (GlobeView::is_busy) or timeout_ms has passed. True when nothing is.
    bool settle(int timeout_ms = 30000);
    /// Draw a frame and read it back, the GPU waited for; with ranges, the range image too.
    OffscreenFrame render(bool ranges = true);

private:
    struct Gpu;
    std::unique_ptr<GlobeView> view_;
    std::unique_ptr<Gpu> gpu_;
    std::string error_;
    int width_ = 0;
    int height_ = 0;
    double pixel_ratio_ = 1.0;

    /// The QRhi, or error_.
    void make_rhi();
    /// The render target at the size, and the view attached to it.
    void make_target();
    /// One frame, nothing read back.
    void draw();
};

} // namespace mapglobe::qt
