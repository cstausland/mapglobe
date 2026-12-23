// GlobeView in a web page, without Qt: the globe on a canvas, drawn with WebGL 2. Built
// with Emscripten.
//
//     <canvas id="globe" style="width: 100%; height: 100%"></canvas>
//
//     static mapglobe::web::GlobeView globe("#globe");
//     globe.set_data_url("data/");
//     globe.set_coastlines(true);
//
// The page's style gives the canvas its size, and the view gives it as many pixels as the
// screen has there. It takes the mouse, the wheel and, while the canvas has the focus, the
// keys. On a touch screen one finger turns the globe, and two zoom, turn, move and tilt it. A
// frame is drawn only when something has changed.
//
// The base layer's coarsest level (Natural Earth, zoom 0) is in the program, so there is a
// globe at once. Its finer levels, the coastlines, the stars and the geoid's grid come from
// the address set_data_url() gives, each when it is first needed.

#pragma once

#include <mapglobe/core/globe_view.hpp>
#include <mapglobe/gles/globe_gles.hpp>
#include <mapglobe/web/globe_web_host.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::web {

/// MapGlobe's own height sources (data/heights.json): Terrain Tiles on AWS.
std::vector<globe_heights::HeightSource> built_in_height_sources();

class GlobeView : public globe_view::GlobeView {
public:
    /// The globe on the canvas this CSS selector finds, showing the base layer, with the
    /// built-in height sources for when terrain is turned on. Throws
    /// std::runtime_error when the page has no such canvas or the browser gives no WebGL 2.
    explicit GlobeView(const std::string& canvas);
    ~GlobeView() override;

    WebHost& web_host() { return *host_; }

    /// Where a copy of MapGlobe's data/ folder is: the base layer's finer levels
    /// (natural_earth/), the coastlines, the stars and the geoid's grid. An address ending
    /// in "/"; one that is relative counts from the page.
    void set_data_url(const std::string& url) override;

    /// Leave one finger to the page, which scrolls (for a globe in a text); two fingers and
    /// a tap are still the globe's. Off by default.
    void set_one_finger_for_page(bool on);
    bool one_finger_for_page() const { return one_finger_for_page_; }

    // The page's events (globe_web.js).
    enum class Mouse { press, move, release, double_click, leave };
    void mouse_event(Mouse event, double x, double y, int button, int modifiers);
    void wheel_event(double x, double y, double delta, int modifiers);
    void touch_event(std::span<const globe_camera::TouchPoint> fingers, bool taken_away);
    /// True when the globe used the key.
    bool key_event(const std::string& name, int modifiers);
    /// The canvas's size, in CSS pixels and in the screen's.
    void resized(double width, double height, int pixel_width, int pixel_height);

protected:
    const globe_device::DeviceCapabilities& capabilities() const override;
    std::optional<globe_view::LabelImage> attribution_image(const std::string& text,
                                                            double ratio) override;

private:
    explicit GlobeView(std::shared_ptr<WebHost> host);

    WebHost* host_; // the base class keeps it
    gles::GlesRenderDevice device_;
    int id_ = 0; // the page knows the view by it
    long context_ = 0;
    int frame_request_ = 0; // the animation frame asked for
    double width_ = 0.0;    // CSS pixels
    double height_ = 0.0;
    int pixel_width_ = 0;
    int pixel_height_ = 0;
    bool size_changed_ = false;
    bool one_finger_for_page_ = false;
    std::string cursor_;

    void request_frame();
    void draw_frame();
    void show_base_layer();
    void set_cursor(const std::string& css);
    void show_pointer_shape();
};

} // namespace mapglobe::web
