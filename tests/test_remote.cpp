// A globe steered from another program (globe_remote): every kind of value comes through as
// it was, a call is refused where it is made, and a globe that comes late is brought to the
// same state.

#include <mapglobe/core/globe_remote.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace gg = mapglobe::globe_grids;
namespace go = mapglobe::globe_objects;
namespace gr = mapglobe::globe_remote;
namespace gs = mapglobe::globe_scene;
namespace gw = mapglobe::globe_wire;
using gr::GlobeView;
using gr::PageCalls;

namespace {

constexpr const char* BASEMAPS = R"({"base": {"title": "Base", "projection": "EPSG:4326",
    "top_left": [-180.0, 90.0], "resolution_z0": 0.703125, "matrix_size_z0": [2, 1],
    "tile_size": 256, "min_zoom": 0, "max_zoom": 2, "folder": "base", "extension": "jpg"}})";
constexpr const char* MAP = R"({"title": "Map", "projection": "EPSG:3857",
    "top_left": [-20037508.342789244, 20037508.342789244], "resolution_z0": 156543.03392804097,
    "tile_size": 256, "min_zoom": 0, "max_zoom": 19, "format": "png", "extra": [1, 2],
    "url_template": "https://tiles.example/{z}/{x}/{y}.png?key={apikey}"})";

class Page : public PageCalls {
public:
    std::vector<std::string> files;
    double ratio = 0.0;
    std::uint32_t camera = 0;
    void set_file(const std::string& path, const std::vector<std::uint8_t>& bytes) override {
        files.push_back(path + ":" + std::to_string(bytes.size()));
    }
    void set_max_pixel_ratio(double r) override { ratio = r; }
    void set_one_finger_for_page(bool) override {}
    void camera_calls(std::uint32_t count) override { camera = count; }
};

/// The steering end, and one that gets each message as it goes out: a RemoteGlobe too, so
/// that its state can be asked for.
struct Pair {
    gr::RemoteGlobe here{BASEMAPS};
    gr::RemoteGlobe there{BASEMAPS};
    Page page;
    int messages = 0;

    Pair() {
        here.set_sink([this](const gr::Message& bytes) {
            messages += 1;
            CHECK(gr::apply(bytes, there, page) == "");
        });
    }
};

/// Every kind of item, with every kind of field used.
std::vector<go::Item> items() {
    std::vector<go::Item> out;
    go::PointSetItem points;
    points.points = {{1.0, 2.0, 3.0}, {-179.5, -89.0, 0.0}};
    points.symbol = "star";
    points.icon = "C:/bilder/båt.png";
    out.emplace_back(points);
    go::LabelItem label;
    label.text = "Tromsø\n69°N";
    label.offset = {4.0, -5.0};
    out.emplace_back(label);
    go::ShapeItem track;
    track.rings = {{{10.0, 60.0, 100.0}, {11.0, 61.0, 200.0}, {12.0, 61.0, 300.0}}};
    track.measures = {0.0, 1.0, 2.0};
    track.shown = {-std::numeric_limits<double>::infinity(), 1.5};
    out.emplace_back(track);
    go::ShapeItem prism;
    prism.rings = {{{10.0, 60.0, 0.0}, {11.0, 60.0, 0.0}, {11.0, 61.0, 0.0}}};
    prism.closed = true;
    prism.top_altitude = 5000.0;
    prism.fill_colour = "#40ff0000";
    out.emplace_back(prism);
    go::ShapeItem orbit;
    orbit.rings = {{{0.0, 0.0, 5e5}, {90.0, 10.0, 5e5}}, {{0.0, 5.0, 5e5}, {90.0, 15.0, 5e5}}};
    orbit.interpolation = "straight";
    orbit.altitude_mode = "ellipsoid";
    orbit.line_colours = {"#ff0000", "#00ff00"};
    orbit.transform = go::Transform{mapglobe::Mat3::identity(), {1.0, 2.0, 3.0}};
    out.emplace_back(orbit);
    go::MeshItem mesh;
    mesh.points = {{10.0, 60.0, 0.0}, {10.1, 60.0, 0.0}, {10.1, 60.1, 900.0}};
    mesh.triangles = {{0, 1, 2}};
    out.emplace_back(mesh);
    go::SphereItem sphere;
    sphere.radii = {{100.0, 200.0, 300.0}};
    out.emplace_back(sphere);
    go::ConeItem cone;
    cone.alt = 900.0;
    cone.shape = "rectangle";
    cone.half_angles = {{5.0, 8.0}};
    cone.target = go::GeoPoint{1.0, 1.0, 0.0};
    out.emplace_back(cone);
    go::ImageItem image;
    image.image = "map.png";
    image.box = {{10.0, 60.0, 11.0, 61.0}};
    out.emplace_back(image);
    const float none = std::numeric_limits<float>::quiet_NaN();
    const std::vector<gg::Frame> frames = {gg::LonLatFrame{10.0, 60.0, 0.5, -0.5},
                                           gg::LocalFrame{10.0, 60.0, 30.0},
                                           gg::PolarFrame{10.0, 60.0},
                                           gg::CornerFrame{{10.0, 11.0, 12.0, 10.0, 11.0, 12.0},
                                                           {60.0, 60.0, 60.0, 59.0, 59.0, 59.0}}};
    for (const gg::Frame& frame : frames) {
        go::GridItem grid;
        grid.frame = frame;
        grid.rows = 1;
        grid.cols = 2;
        grid.levels = {0.5f, none};
        grid.colours = {"#2040ff", "#ffff00"};
        out.emplace_back(grid);
    }
    go::ModelItem model;
    model.model = "ship.glb";
    model.nodes = {{"mast", {10.0, 0.0, 0.0, {1.0, 2.0, 3.0}}}, {"radar", {}}};
    out.emplace_back(model);
    go::Grid3DItem cloud;
    cloud.frame = gg::LonLatFrame{10.0, 60.0, 0.1, -0.1};
    cloud.rows = 1;
    cloud.cols = 2;
    cloud.heights = {0.0, 1000.0};
    cloud.levels = {0.1f, 0.2f, none, 0.4f};
    cloud.colours = {"#40ffffff"};
    out.emplace_back(cloud);
    return out;
}

template <typename T>
gw::Bytes bytes_of(const T& value) {
    gw::Writer w;
    w.put(value);
    return w.bytes;
}

} // namespace

TEST_CASE("remote: every item comes through as it was") {
    std::vector<bool> kinds(std::variant_size_v<go::Item>);
    for (const go::Item& item : items()) {
        go::validate(item);
        kinds[item.index()] = true;
        const gw::Bytes bytes = bytes_of(item);
        gw::Reader in(bytes);
        const auto back = in.get<go::Item>();
        CHECK(in.at_end());
        CHECK(back.index() == item.index());
        CHECK(bytes_of(back) == bytes);
        // Cut short anywhere: said, and nothing read past the end
        for (std::size_t n = 0; n < bytes.size(); n += 1 + bytes.size() / 50) {
            gw::Reader cut(std::span(bytes).first(n));
            CHECK_THROWS_AS(cut.get<go::Item>(), std::runtime_error);
        }
    }
    CHECK(std::find(kinds.begin(), kinds.end(), false) == kinds.end());
}

TEST_CASE("remote: a call is made here and there, and a refused one goes nowhere") {
    Pair p;
    go::SphereItem ball;
    p.here.call<&GlobeView::add_object>(go::Item(ball), std::string("ball"));
    CHECK(p.there.object_ids() == std::vector<std::string>{"ball"});
    p.here.call<&GlobeView::set_object_pose>(std::string("ball"),
                                             go::Pose{5.0, 6.0, 7.0, 0.0, 0.0, 0.0});
    CHECK(std::get<go::SphereItem>(p.there.scene().objects.at("ball").item).lat == 6.0);
    const int sent = p.messages;
    CHECK_THROWS_AS(p.here.call<&GlobeView::set_object_pose>(std::string("none"), go::Pose{}),
                    std::invalid_argument);
    CHECK_THROWS_AS(p.here.call<&GlobeView::set_night_brightness>(2.0), std::invalid_argument);
    CHECK(p.messages == sent);

    auto map = mapglobe::globe_tiles::parse_tile_set("map", MAP);
    map.api_key = "secret";
    CHECK(p.here.call<&GlobeView::load_basemap_entries>(std::vector{map}, std::string()) ==
          std::vector<std::string>{"map"});
    p.here.call<&GlobeView::set_layers>(std::vector<std::string>{"base", "map"});
    CHECK(p.there.layer_names() == std::vector<std::string>{"base", "map"});
    CHECK(p.there.scene().layers().at(1)->tile_set.tile_url(1, 0, 0) ==
          "https://tiles.example/1/0/0.png?key=secret");

    // Tiles the steering end hands out itself need no address, but a place
    map.url_template.clear();
    map.entry.clear();
    map.folder = "7";
    const std::vector maps{map};
    CHECK_THROWS_AS(p.here.call<&GlobeView::load_basemap_entries>(maps, std::string()),
                    std::invalid_argument);
    p.here.call<&GlobeView::load_basemap_entries>(maps, std::string("./tiles"));
    p.here.call<&GlobeView::set_layers>(p.here.layer_names()); // the shown layer changes too
    const auto& layer = *p.there.scene().layers().at(1);
    CHECK(layer.tile_set.tile_path(layer.root, 2, 1, 3) == "./tiles/7/2/3/1.png");

    p.here.call<&PageCalls::set_file>(std::string("ship.glb"), std::vector<std::uint8_t>(5));
    p.here.call<&PageCalls::set_max_pixel_ratio>(1.5);
    CHECK(p.page.files == std::vector<std::string>{"ship.glb:5"});
    CHECK(p.page.ratio == 1.5);
}

TEST_CASE("remote: the camera is where it is sent, and where the user takes it") {
    Pair p;
    p.here.call<&GlobeView::fly_to>(15.0, 68.0, 50000.0, 30.0, 45.0, -1.0);
    CHECK(p.page.camera == 1);
    const auto sent = p.here.view_state().camera;
    CHECK(std::abs(sent.heading - 30.0) < 1.0); // at the eye, not at what it looks at
    CHECK(sent.lat < 68.0);                     // the eye is behind what it looks at

    gr::PageView old;
    old.camera.lon = 0.0;
    old.camera.lat = 0.0;
    p.here.page_view(old); // said before the call came there
    CHECK(p.here.view_state().camera.lat == sent.lat);
    gr::PageView now = old;
    now.camera_calls = 1;
    now.width = 500.0;
    now.height = 400.0;
    p.here.page_view(now);
    CHECK(p.here.view_state().camera.lat == doctest::Approx(0.0));
    CHECK(p.here.scene().camera.aspect() == 1.25);

    // Following, until the user ends it
    p.here.call<&GlobeView::add_object>(go::Item(go::SphereItem()), std::string("ball"));
    p.here.call<&GlobeView::follow_object>(std::string("ball"), std::optional<double>(9000.0),
                                           std::optional<double>(), std::optional<double>(40.0),
                                           false, -1.0);
    CHECK(p.here.followed_object() == "ball");
    now.camera_calls = 2;
    now.followed = "ball";
    p.here.page_view(now);
    CHECK(p.here.followed_object() == "ball");
    now.followed = "";
    p.here.page_view(now);
    CHECK(p.here.followed_object() == "");
}

TEST_CASE("remote: a globe that comes late is brought to the same state") {
    Pair p;
    auto& g = p.here;
    auto map = mapglobe::globe_tiles::parse_tile_set("map", MAP);
    g.call<&GlobeView::load_basemap_entries>(std::vector{map}, std::string("./tiles"));
    g.call<&GlobeView::set_layers>(std::vector<std::string>{"base", "map"});
    g.call<&GlobeView::set_layer_opacity>(std::string("map"), 0.5);
    g.call<&GlobeView::set_layer_visible>(std::string("base"), false);
    int k = 0;
    for (const go::Item& item : items()) {
        g.call<&GlobeView::add_object>(item, "object " + std::to_string(k++));
    }
    g.call<&GlobeView::remove_object_id>(std::string("object 0"));
    g.call<&GlobeView::set_object_visible>(std::string("object 1"), false);
    g.call<&GlobeView::set_object_highlighted>(std::string("object 2"), true);
    g.call<&GlobeView::set_object_range>(std::string("object 2"), 0.5, 1.0);
    g.call<&GlobeView::set_object_z>(std::string("object 3"), 70.0);
    g.call<&GlobeView::set_object_poses>(
        std::vector<std::string>{"object 1", "object 6"},
        std::vector<go::Pose>{{1.0, 2.0, 3.0, 0.0, 0.0, 0.0}, {4.0, 5.0, 6.0, 7.0, 8.0, 9.0}});
    g.call<&GlobeView::set_object_transform>(
        std::string("object 4"),
        std::optional(go::Transform{mapglobe::Mat3::identity(), {9.0, 9.0, 9.0}}));
    g.call<&GlobeView::set_grid_values>(std::string("object 9"), std::vector<float>{0.1f, 0.2f});
    g.call<&GlobeView::set_segments>(
        std::string("links"), std::vector<go::GeoPoint>{{1.0, 2.0, 3000.0}},
        std::vector<go::GeoPoint>{{2.0, 3.0, 4000.0}}, std::vector<std::string>{"#ff0000"}, 3.0);
    const std::vector<double> lons = {1.0, 2.0}, lats = {3.0, 4.0}, heights = {0.0};
    const std::vector<std::int64_t> starts = {0};
    for (const char* name : {"kept", "gone"}) {
        g.call<&GlobeView::add_lines>(std::string(name), lons, lats, starts, std::string("#00ff00"),
                                      2.0, 0.0, 0.0, 0.0, 0.1);
        g.call<&GlobeView::add_points>(std::string(name), lons, lats, heights,
                                       std::string("#00ff00"), 6.0, std::string("#ffffff"), 1.0);
    }
    g.call<&GlobeView::remove_lines>(std::string("gone"));
    g.call<&GlobeView::remove_points>(std::string("gone"));
    g.call<&GlobeView::set_overlay_rgba>(std::string("logo"), 1, 1,
                                         std::vector<std::uint8_t>{1, 2, 3, 4},
                                         std::string("top-left"), 8.0);
    g.call<&GlobeView::set_sky>(true, std::optional<std::string>("#102030"),
                                std::optional<std::string>(), std::optional<double>(2.0));
    g.call<&GlobeView::set_sky>(true, std::optional<std::string>(), std::optional<std::string>(),
                                std::optional<double>()); // keeps them
    g.call<&GlobeView::set_stars>(true, std::optional<double>(3.0));
    g.call<&GlobeView::set_stars>(false, std::optional<double>());
    g.call<&GlobeView::set_lighting>(true);
    g.call<&GlobeView::set_shadow_distance>(5000.0);
    g.call<&GlobeView::set_time>(std::optional<double>(1.7e9));
    g.call<&GlobeView::set_vertical_exaggeration>(2.0);
    g.call<&GlobeView::set_handles>(
        std::vector<std::tuple<std::string, double, double, std::string>>{
            {"a", 1.0, 2.0, "square"}, {"b", 3.0, 4.0, "circle"}});
    g.call<&GlobeView::set_fixed_handles>(std::vector<std::string>{"b"});
    g.page_handle("a", 1.5, 2.5); // dragged in the page
    g.page_ruler(true, 2, {1.0, 2.0, 3.0, 4.0});
    g.call<&GlobeView::set_field_of_view>(20.0);

    SUBCASE("a view") {
        g.call<&GlobeView::zoom_to_bbox>(5.0, 57.0, 31.0, 71.0);
    }
    SUBCASE("following") {
        g.call<&GlobeView::follow_object>(std::string("object 6"), std::optional<double>(9000.0),
                                          std::optional<double>(10.0), std::optional<double>(40.0),
                                          true, -1.0);
    }
    SUBCASE("placed from outside") {
        g.call<&GlobeView::set_camera_pose>(mapglobe::Vec3{7e6, 0.0, 0.0},
                                            mapglobe::Vec3{-1.0, 0.2, 0.0},
                                            mapglobe::Vec3{0.0, 0.3, 1.0});
    }

    gr::RemoteGlobe late(BASEMAPS);
    Page page;
    CHECK(gr::apply(g.state(), late, page) == "");
    CHECK(late.layer_names() == g.layer_names());
    CHECK(late.object_ids() == g.object_ids());
    for (const std::string& id : g.object_ids()) {
        const gs::SceneObject& a = g.scene().objects.at(id);
        const gs::SceneObject& b = late.scene().objects.at(id);
        CHECK_MESSAGE(bytes_of(a.item) == bytes_of(b.item), id);
        CHECK(a.z == b.z);
        CHECK(a.visible == b.visible);
        CHECK(a.highlighted == b.highlighted);
    }
    CHECK_FALSE(late.scene().layers().at(0)->visible);
    CHECK(late.scene().layers().at(1)->opacity == 0.5);
    CHECK(late.scene().lines.find({"kept", "", false}));
    CHECK_FALSE(late.scene().lines.find({"gone", "", false}));
    CHECK(late.scene().overlays.contains("logo"));
    CHECK(late.scene().sky_zenith == g.scene().sky_zenith);
    CHECK(late.scene().sky_height_scale == 2.0);
    CHECK(late.star_brightness() == 3.0);
    CHECK_FALSE(late.stars());
    CHECK(late.lighting());
    CHECK(late.time() == 1.7e9);
    CHECK(late.vertical_exaggeration() == 2.0);
    CHECK(late.scene().editing.handles.at(0).lon == 1.5);
    CHECK(late.scene().editing.fixed.contains("b"));
    CHECK(late.ruler()->lon2 == 3.0);
    CHECK(late.field_of_view() == 20.0);
    CHECK(late.followed_object() == g.followed_object());
    CHECK(page.camera == 1);
    const auto a = g.camera_pose(), b = late.camera_pose();
    CHECK(mapglobe::norm(a.eye - b.eye) < 1e-3);
    CHECK(mapglobe::norm(a.forward - b.forward) < 1e-9);
    CHECK(mapglobe::norm(a.cam_up - b.cam_up) < 1e-9);
}

TEST_CASE("remote: thousands of moves leave nothing behind") {
    Pair p;
    p.here.call<&GlobeView::add_object>(go::Item(go::SphereItem()), std::string("ball"));
    for (int k = 0; k < 1000; ++k) {
        p.here.call<&GlobeView::set_segments>(std::string("links"),
                                              std::vector<go::GeoPoint>{{1.0, 2.0, 3000.0}},
                                              std::vector<go::GeoPoint>{{2.0, 3.0, 4000.0 + k}},
                                              std::vector<std::string>{"#ff0000"}, 3.0);
    }
    CHECK(p.here.scene().lines.retired.size() < 200);
    const std::size_t size = p.here.state().size();
    for (int k = 0; k < 100; ++k) {
        p.here.call<&GlobeView::fly_to>(1.0 * k, 68.0, 50000.0, 0.0, 0.0, 1.0);
        p.here.call<&GlobeView::set_object_pose>(std::string("ball"),
                                                 go::Pose{1.0, 2.0, 1.0 * k, 0.0, 0.0, 0.0});
    }
    CHECK(p.here.state().size() == size);
}

TEST_CASE("remote: bytes that are not messages are refused") {
    gr::RemoteGlobe globe;
    Page page;
    CHECK(gr::apply({}, globe, page) == "");
    const std::vector<std::uint8_t> short_one = {9, 0, 0, 0, 1};
    CHECK_THROWS_AS(gr::apply(short_one, globe, page), std::runtime_error);
    const std::vector<std::uint8_t> unknown = {2, 0, 0, 0, 255, 255};
    CHECK_THROWS_AS(gr::apply(unknown, globe, page), std::runtime_error);
}
