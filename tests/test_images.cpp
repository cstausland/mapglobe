// GlobeImages: where an image lies (a box, four corners),
// its grid, its pixels fitted to the device, the surface's draws of an image on the ground,
// the image items' parts, and the scene: the file asked for once, its texture, its draws,
// picking, and the memory given back.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_tiles.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace gd = mapglobe::globe_device;
namespace gimg = mapglobe::globe_images;
namespace gm = mapglobe::globe_math;
namespace go = mapglobe::globe_objects;
namespace gs = mapglobe::globe_scene;
namespace gt = mapglobe::globe_tiles;
using doctest::Approx;
using mapglobe::Vec3;

namespace {

std::array<double, 2> at(const gimg::Homography& h, double x, double y) {
    const std::array<double, 3> p = gimg::apply(h, x, y);
    return {p[0] / p[2], p[1] / p[2]};
}

/// A Host that records the images asked for.
class ImageHost : public gd::Host {
public:
    struct Read {
        std::string path;
        gd::RequestId request_id;
        double max_size;
    };
    std::vector<Read> reads;
    void read_image(const std::string& path, gd::RequestId request_id, double max_size) override {
        reads.push_back({path, request_id, max_size});
    }
};

/// An image on the ground for the surface.
gt::GroundImage ground_image(int texture, double opacity, const gimg::ImagePlace& place) {
    gt::GroundImage out;
    out.texture = texture;
    out.opacity = opacity;
    out.to_image = place.to_image;
    out.bounds = place.bounds;
    return out;
}

std::vector<std::uint8_t> pixels(int width, int height, std::array<std::uint8_t, 4> rgba) {
    std::vector<std::uint8_t> out;
    for (int i = 0; i < width * height; ++i) {
        out.insert(out.end(), rgba.begin(), rgba.end());
    }
    return out;
}

/// The draws of a frame's slices with their uniform rows (float32).
struct Drawn {
    gd::DrawCommand draw;
    std::vector<float> row;
};
std::vector<Drawn> drawn(const gd::Frame& frame) {
    std::vector<Drawn> out;
    for (const gd::DepthSlice& slice : frame.passes.back().slices) {
        for (std::size_t i = 0; i < slice.draws.size(); ++i) {
            const auto first = slice.draw_uniforms.begin() +
                               static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
            out.push_back({slice.draws[i], {first, first + gd::DRAW_UNIFORM_FLOATS}});
        }
    }
    return out;
}

std::vector<Drawn> image_draws(const gd::Frame& frame) {
    std::vector<Drawn> out;
    for (const Drawn& d : drawn(frame)) {
        if (d.draw.pipeline == gd::PIPELINE_SURFACE &&
            std::lround(d.row[22]) == gd::SURFACE_MODE_IMAGE) {
            out.push_back(d);
        }
    }
    return out;
}

go::ImageItem image_on(std::array<double, 4> box, double alt = 0.0) {
    go::ImageItem item;
    item.image = "picture.png";
    item.box = box;
    item.alt = alt;
    return item;
}

} // namespace

TEST_CASE("images: homographies") {
    const gimg::Corners quad = {{{10.0, 20.0}, {14.0, 21.0}, {13.0, 17.0}, {9.5, 18.0}}};
    const gimg::Homography h = gimg::square_to_quad(quad);
    const double square[4][2] = {{0.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {0.0, 1.0}};
    for (int k = 0; k < 4; ++k) {
        const std::array<double, 2> p = at(h, square[k][0], square[k][1]);
        CHECK(p[0] == Approx(quad[static_cast<std::size_t>(k)][0]));
        CHECK(p[1] == Approx(quad[static_cast<std::size_t>(k)][1]));
    }
    const gimg::Homography identity = gimg::multiply(gimg::inverse(h), h);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            CHECK(identity[static_cast<std::size_t>(r * 3 + c)] / identity[8] ==
                  Approx(r == c ? 1.0 : 0.0).epsilon(1e-12));
        }
    }
    // A parallelogram is affine
    const gimg::Homography flat =
        gimg::square_to_quad({{{0.0, 0.0}, {2.0, 0.0}, {3.0, -1.0}, {1.0, -1.0}}});
    CHECK(flat[6] == 0.0);
    CHECK(flat[7] == 0.0);
}

TEST_CASE("images: a box and four corners") {
    SUBCASE("a box") {
        const gimg::ImagePlace place = gimg::box_place({10.0, 60.0, 12.0, 61.0});
        CHECK(place.lonlat(0.0, 0.0)[0] == Approx(10.0)); // top left
        CHECK(place.lonlat(0.0, 0.0)[1] == Approx(61.0));
        CHECK(place.lonlat(1.0, 1.0)[0] == Approx(12.0)); // bottom right
        CHECK(place.lonlat(1.0, 1.0)[1] == Approx(60.0));
        const auto st = place.image_point(10.5, 60.75);
        REQUIRE(st);
        CHECK((*st)[0] == Approx(0.25));
        CHECK((*st)[1] == Approx(0.25));
        CHECK_FALSE(place.image_point(12.5, 60.5));
        CHECK_FALSE(place.image_point(11.0, 61.5));
        CHECK(place.image_point(10.5 + 360.0, 60.75)); // a turn round
    }
    SUBCASE("across 180, and the whole way round") {
        const gimg::ImagePlace place = gimg::box_place({170.0, -10.0, -170.0, 10.0});
        CHECK(place.bounds == std::array<double, 4>{170.0, -10.0, 190.0, 10.0});
        const auto st = place.image_point(-175.0, 0.0);
        REQUIRE(st);
        CHECK((*st)[0] == Approx(0.75));
        CHECK((*st)[1] == Approx(0.5));
        CHECK(place.image_point(175.0, 0.0));
        CHECK_FALSE(place.image_point(-165.0, 0.0));
        const gimg::ImagePlace round = gimg::box_place({-180.0, -90.0, 180.0, 90.0});
        CHECK(round.bounds == std::array<double, 4>{-180.0, -90.0, 180.0, 90.0});
        CHECK(gimg::box_place({190.0, 0.0, 200.0, 1.0}).bounds[0] == Approx(-170.0));
    }
    SUBCASE("boxes refused") {
        CHECK_THROWS_AS(gimg::box_place({10.0, 61.0, 12.0, 60.0}), std::invalid_argument);
        CHECK_THROWS_AS(gimg::box_place({10.0, 60.0, 12.0, 91.0}), std::invalid_argument);
        CHECK_THROWS_AS(gimg::box_place({10.0, 60.0, 400.0, 61.0}), std::invalid_argument);
        CHECK_THROWS_AS(gimg::box_place({NAN, 60.0, 12.0, 61.0}), std::invalid_argument);
    }
    SUBCASE("four corners, either way round, across 180") {
        const gimg::Corners corners = {{{10.0, 61.0}, {12.0, 61.5}, {11.5, 60.0}, {10.2, 60.2}}};
        const gimg::ImagePlace place = gimg::corners_place(corners);
        for (std::size_t k = 0; k < 4; ++k) {
            const double s = (k == 1 || k == 2) ? 1.0 : 0.0;
            const double t = k >= 2 ? 1.0 : 0.0;
            CHECK(place.lonlat(s, t)[0] == Approx(corners[k][0]));
            CHECK(place.lonlat(s, t)[1] == Approx(corners[k][1]));
        }
        CHECK(place.bounds == std::array<double, 4>{10.0, 60.0, 12.0, 61.5});
        // w above 0 over the image: its middle found back
        const std::array<double, 2> middle = place.lonlat(0.5, 0.5);
        const auto st = place.image_point(middle[0], middle[1]);
        REQUIRE(st);
        CHECK((*st)[0] == Approx(0.5));
        CHECK((*st)[1] == Approx(0.5));
        // Mirrored: the other way round
        const gimg::ImagePlace mirrored =
            gimg::corners_place({corners[1], corners[0], corners[3], corners[2]});
        const auto back = mirrored.image_point(middle[0], middle[1]);
        REQUIRE(back);
        CHECK(gimg::apply(mirrored.to_image, middle[0], middle[1])[2] > 0.0);
        // Across 180: the longitudes taken near the first's
        const gimg::ImagePlace across =
            gimg::corners_place({{{179.0, 1.0}, {-179.0, 1.0}, {-179.5, -1.0}, {178.5, -1.0}}});
        CHECK(across.bounds[0] == Approx(178.5));
        CHECK(across.bounds[2] == Approx(181.0));
        CHECK(across.image_point(-179.9, 0.0));
        // West of -180 is moved a turn east
        const gimg::ImagePlace west =
            gimg::corners_place({{{-179.0, 1.0}, {-178.0, 1.0}, {-178.0, -1.0}, {-181.0, -1.0}}});
        CHECK(west.bounds[0] == Approx(179.0));
        CHECK(west.image_point(-178.5, 0.0));
    }
    SUBCASE("corners refused") {
        // Crossed (a bow tie), a corner inside, three in a line, a latitude beyond the pole
        CHECK_THROWS_AS(
            gimg::corners_place({{{10.0, 61.0}, {12.0, 61.0}, {10.0, 60.0}, {12.0, 60.0}}}),
            std::invalid_argument);
        CHECK_THROWS_AS(
            gimg::corners_place({{{10.0, 61.0}, {12.0, 61.0}, {11.0, 60.8}, {10.0, 60.0}}}),
            std::invalid_argument);
        CHECK_THROWS_AS(
            gimg::corners_place({{{10.0, 61.0}, {11.0, 61.0}, {12.0, 61.0}, {10.0, 60.0}}}),
            std::invalid_argument);
        CHECK_THROWS_AS(
            gimg::corners_place({{{10.0, 91.0}, {12.0, 61.0}, {12.0, 60.0}, {10.0, 60.0}}}),
            std::invalid_argument);
    }
}

TEST_CASE("images: the grid and the outline") {
    const gimg::ImagePlace small = gimg::box_place({10.0, 60.0, 10.1, 60.05});
    CHECK(gimg::grid_cells(small) == gimg::MIN_CELLS);
    CHECK(gimg::grid_cells(gimg::box_place({0.0, 0.0, 30.0, 10.0})) == 60);
    CHECK(gimg::grid_cells(gimg::box_place({-180.0, -90.0, 180.0, 90.0})) == gimg::MAX_CELLS);
    const auto [lons, lats] = gimg::grid_lonlat(small, 4);
    REQUIRE(lons.size() == 25);
    CHECK(lons.front() == Approx(10.0)); // from the top left, row by row
    CHECK(lats.front() == Approx(60.05));
    CHECK(lons[4] == Approx(10.1));
    CHECK(lons.back() == Approx(10.1));
    CHECK(lats.back() == Approx(60.0));
    const auto across = gimg::grid_lonlat(gimg::box_place({170.0, 0.0, -170.0, 1.0}), 4);
    CHECK(across[0][4] == Approx(-170.0)); // -180 to 180
    const std::vector<std::array<double, 2>> outline = small.outline(0.01);
    CHECK(outline.size() == 10 + 5 + 10 + 5 + 1);
    CHECK(outline.front() == outline.back());
    CHECK(outline[10][0] == Approx(10.1));
    CHECK(outline[10][1] == Approx(60.05));
}

TEST_CASE("images: pixels fitted to the device") {
    const std::vector<std::uint8_t> red = pixels(4, 2, {255, 0, 0, 255});
    const gimg::Pixels same = gimg::fit_pixels(4, 2, red, 4);
    CHECK(same.width == 4);
    CHECK(same.rgba == red);
    // 8 x 4 -> 4 x 2: each the average of four, a clear pixel lending no colour
    std::vector<std::uint8_t> mixed = pixels(8, 4, {0, 0, 255, 255});
    mixed[0] = 255;
    mixed[2] = 0;
    mixed[3] = 255; // (0, 0) red
    mixed[4 + 3] = 0;
    mixed[4 + 0] = 0;
    mixed[4 + 1] = 255;
    mixed[4 + 2] = 0; // (1, 0) clear green
    const gimg::Pixels fitted = gimg::fit_pixels(8, 4, mixed, 4);
    REQUIRE(fitted.width == 4);
    REQUIRE(fitted.height == 2);
    CHECK(fitted.rgba[0] == 85); // red 1 of 3 coloured
    CHECK(fitted.rgba[1] == 0);  // the clear green lends nothing
    CHECK(fitted.rgba[2] == 170);
    CHECK(fitted.rgba[3] == 191); // 3 of 4 opaque
    CHECK(fitted.rgba[4 * 7 + 2] == 255);
    const gimg::Pixels tall = gimg::fit_pixels(3, 9, pixels(3, 9, {1, 2, 3, 4}), 4);
    CHECK(tall.width == 1);
    CHECK(tall.height == 4);
}

TEST_CASE("images: the surface draws an image on each of its tiles under it") {
    gt::SurfaceTiles surface;
    const gimg::ImagePlace place =
        gimg::corners_place({{{10.0, 61.0}, {12.0, 61.5}, {11.5, 60.0}, {10.2, 60.2}}});
    surface.ground_images = {ground_image(7, 0.5, place)};
    gt::SurfaceTile tile(7, (10 + 180) * 128 / 180, (90 - 61) * 128 / 180, nullptr);
    REQUIRE(tile.west <= 11.0);
    REQUIRE(tile.north >= 61.0);
    const std::vector<gt::DrawSpec> specs = surface.image_specs(tile);
    REQUIRE(specs.size() == 1);
    const gt::DrawSpec& spec = specs[0];
    CHECK(spec.mode == gd::SURFACE_MODE_IMAGE);
    CHECK(spec.texture == 7);
    CHECK(spec.opacity == 0.5);
    CHECK(spec.clip == std::array<double, 4>{0.0, 1.0, 0.0, 1.0});
    // The rows take the tile's u, v to the image's s, t, as to_image does its lon, lat
    for (const auto [u, v] : {std::pair{0.0, 0.0}, std::pair{1.0, 0.0}, std::pair{0.3, 0.8}}) {
        const double lon = tile.west + u * (tile.east - tile.west);
        const double lat = tile.north - v * (tile.north - tile.south);
        const std::array<double, 3> want = gimg::apply(place.to_image, lon, lat);
        const std::array<double, 3> got = {
            spec.fill[0] * u + spec.fill[1] * v + spec.fill[2],
            spec.cap_north[0] * u + spec.cap_north[1] * v + spec.cap_north[2],
            spec.cap_south[0] * u + spec.cap_south[1] * v + spec.cap_south[2]};
        CHECK(got[0] / got[2] == Approx(want[0] / want[2]));
        CHECK(got[1] / got[2] == Approx(want[1] / want[2]));
        CHECK(got[2] > 0.0);
    }
    // Not under it: nothing; no texture: nothing
    CHECK(surface.image_specs(gt::SurfaceTile(7, 0, 0, nullptr)).empty());
    surface.ground_images[0].texture = 0;
    CHECK(surface.image_specs(tile).empty());
    // Across 180: the tile east of it is drawn a turn on
    const gimg::ImagePlace across = gimg::box_place({170.0, -10.0, -170.0, 10.0});
    surface.ground_images = {ground_image(3, 1.0, across)};
    const gt::SurfaceTile east_of(3, 0, 3, nullptr); // -180 to -157.5, 22.5 to 0
    const std::vector<gt::DrawSpec> wrapped = surface.image_specs(east_of);
    REQUIRE(wrapped.size() == 1);
    // u = 0 (-180, a turn on: 180) is s = 0.5; v = 0 (22.5 N) is above the image (t < 0)
    CHECK(wrapped[0].fill[2] / wrapped[0].cap_south[2] == Approx(0.5));
    CHECK(wrapped[0].cap_north[2] / wrapped[0].cap_south[2] < 0.0);
    // And tile_specs puts it last, over the layers
    const std::vector<gt::DrawSpec> all = surface.tile_specs(east_of, 1, 0.0);
    REQUIRE(all.size() == 2);
    CHECK(all.back().mode == gd::SURFACE_MODE_IMAGE);
}

TEST_CASE("images: items and their parts") {
    SUBCASE("refused") {
        go::ImageItem none;
        none.image = "a.png";
        CHECK_THROWS_AS(go::validate(none), std::invalid_argument); // neither box nor corners
        go::ImageItem both = image_on({10.0, 60.0, 11.0, 61.0});
        both.corners = gimg::Corners{{{10.0, 61.0}, {11.0, 61.0}, {11.0, 60.0}, {10.0, 60.0}}};
        CHECK_THROWS_AS(go::validate(both), std::invalid_argument);
        go::ImageItem no_file = image_on({10.0, 60.0, 11.0, 61.0});
        no_file.image.clear();
        CHECK_THROWS_AS(go::validate(no_file), std::invalid_argument);
        go::ImageItem bright = image_on({10.0, 60.0, 11.0, 61.0});
        bright.opacity = 1.5;
        CHECK_THROWS_AS(go::validate(bright), std::invalid_argument);
        CHECK_THROWS_AS(go::validate(image_on({10.0, 61.0, 11.0, 60.0})), std::invalid_argument);
        CHECK_NOTHROW(go::validate(image_on({10.0, 60.0, 11.0, 61.0})));
    }
    SUBCASE("on the ground") {
        const go::Item item = image_on({10.0, 60.0, 11.0, 61.0});
        CHECK(go::altitude_mode_of(item) == "ground");
        CHECK_FALSE(go::follows_ground(item));
        const std::vector<go::Part> parts = go::build_parts(item, "pic");
        REQUIRE(parts.size() == 1);
        CHECK(parts[0].kind == go::PartKind::images);
        const auto& part = static_cast<const gimg::ImagePart&>(*parts[0].set);
        CHECK(part.set_id.second == "image");
        CHECK(part.ground);
        CHECK(part.path == "picture.png");
        CHECK(part.cells == gimg::MIN_CELLS);
        CHECK(part.grid.size() == 33 * 33);
        CHECK(part.vertices.empty()); // the surface draws it
        CHECK(part.high == 0.0);
        const gm::Geodetic corner = gm::point_to_geodetic(part.grid.front());
        CHECK(corner.lon == Approx(10.0));
        CHECK(corner.lat == Approx(61.0));
        CHECK(std::abs(corner.height) < 1e-6);
    }
    SUBCASE("in the air") {
        go::ImageItem air = image_on({10.0, 60.0, 11.0, 61.0}, 2000.0);
        air.opacity = 0.25;
        CHECK(go::altitude_mode_of(air) == "msl");
        CHECK(go::follows_sea(air));
        const std::vector<go::Part> parts = go::build_parts(air, "pic");
        REQUIRE(parts.size() == 1);
        const auto& part = static_cast<const gimg::ImagePart&>(*parts[0].set);
        CHECK_FALSE(part.ground);
        CHECK(part.opacity == 0.25);
        CHECK(part.low == 2000.0);
        CHECK(part.high == 2000.0);
        CHECK(part.vertices.size() == 33 * 33 * gd::SURFACE_VERTEX_FLOATS);
        CHECK(part.indices.size() == 32 * 32 * 6);
        // The last vertex: the bottom right, s = t = 1
        const float* last = part.vertices.data() + part.vertices.size() - gd::SURFACE_VERTEX_FLOATS;
        CHECK(last[6] == 1.0f);
        CHECK(last[7] == 1.0f);
        const Vec3 position = part.centre + Vec3{last[0], last[1], last[2]};
        const gm::Geodetic g = gm::point_to_geodetic(position);
        CHECK(g.lon == Approx(11.0));
        CHECK(g.lat == Approx(60.0));
        CHECK(g.height == Approx(2000.0).epsilon(1e-6));
        go::ImageItem relative = air;
        relative.altitude_mode = "relative";
        CHECK(go::follows_ground(relative));
        CHECK(std::get<go::ImageItem>(go::scaled(air, 3.0)).alt == 6000.0);
    }
    SUBCASE("on a 2D map: its outline") {
        go::ImageItem item;
        item.image = "picture.png";
        item.corners = gimg::Corners{{{10.0, 61.0}, {12.0, 61.5}, {11.5, 60.0}, {10.2, 60.2}}};
        const std::vector<go::Ring> rings = go::map_outline(item);
        REQUIRE(rings.size() == 1);
        CHECK(rings[0].front() == rings[0].back());
        CHECK(rings[0].front()[0] == Approx(10.0));
        CHECK(rings[0].front()[1] == Approx(61.0));
        std::size_t pieces = 1; // pieces of at most 0.1 degree along each side
        for (std::size_t k = 0; k < 4; ++k) {
            const auto& a = (*item.corners)[k];
            const auto& b = (*item.corners)[(k + 1) % 4];
            pieces += static_cast<std::size_t>(
                std::ceil(std::max(std::abs(b[0] - a[0]), std::abs(b[1] - a[1])) / 0.1));
        }
        CHECK(rings[0].size() == pieces);
    }
}

TEST_CASE("images: the scene reads a file once, makes its texture and draws it") {
    ImageHost host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.0);
    gd::RecordingDevice device;
    gs::ViewState view;
    view.lon = 10.5;
    view.lat = 60.3; // over the image in the air
    view.height = 300000.0;
    view.heading = 0.0;
    view.tilt = 0.0;
    scene.apply_view_state(view);
    scene.add_object(image_on({10.0, 60.0, 11.0, 61.0}), "ground");
    go::ImageItem air = image_on({10.2, 60.2, 10.8, 60.4}, 5000.0);
    air.opacity = 0.5;
    scene.add_object(air, "air");

    scene.render(device);
    REQUIRE(host.reads.size() == 1); // one file, for both
    CHECK(host.reads[0].path == "picture.png");
    CHECK(host.reads[0].request_id >= gimg::REQUESTS);
    CHECK(host.reads[0].max_size == 0.0);
    CHECK(scene.is_loading());
    CHECK(image_draws(scene.render(device)).empty()); // nothing until it comes
    CHECK(host.reads.size() == 1);

    device.caps.max_texture_size = 4;
    scene.image_ready(host.reads[0].request_id, 8, 4, pixels(8, 4, {255, 255, 255, 255}));
    CHECK(scene.is_loading()); // until its texture is made
    const gd::Frame frame = scene.render(device);
    CHECK_FALSE(scene.is_loading());
    const gimg::ImageFile* file = scene.images.file("picture.png");
    REQUIRE(file != nullptr);
    CHECK(file->state == gimg::FILE_LOADED);
    REQUIRE(device.textures.contains(file->texture));
    CHECK(device.textures.at(file->texture) == std::pair{4, 2}); // fitted to the device
    const std::vector<Drawn> draws = image_draws(frame);
    int on_tiles = 0;
    int in_the_air = 0;
    for (const Drawn& d : draws) {
        CHECK(d.draw.texture == file->texture);
        if (d.row[23] == 0.5f) {
            ++in_the_air;
            CHECK(d.row[32] == 1.0f); // the identity
            CHECK(d.row[37] == 1.0f);
            CHECK(d.row[42] == 1.0f);
            CHECK(d.draw.index_count == 32 * 32 * 6);
        } else {
            ++on_tiles;
            CHECK(d.row[23] == 1.0f);
        }
    }
    CHECK(on_tiles >= 1);
    CHECK(in_the_air >= 1);

    SUBCASE("picked: in the air, on the ground, under a fill") {
        CHECK(scene.object_at(400.0, 300.0).first == "air");
        // Off the image in the air, on the one on the ground: from where the camera looks
        const double lon[1] = {10.1};
        const double lat[1] = {60.9};
        const auto ground_point = scene.screen_points(lon, lat);
        REQUIRE(ground_point.seen.at(0));
        CHECK(scene.object_at(ground_point.x[0], ground_point.y[0]).first == "ground");
        go::ShapeItem fill;
        fill.rings = {{{10.05, 60.85, 0}, {10.15, 60.85, 0}, {10.15, 60.95, 0}, {10.05, 60.95, 0}}};
        fill.closed = true;
        fill.fill_colour = "#ff00ff00";
        scene.add_object(fill, "fill");
        scene.render(device);
        CHECK(scene.object_at(ground_point.x[0], ground_point.y[0]).first == "fill");
        // Not on it at all
        const double off_lon[1] = {11.3};
        const double off_lat[1] = {60.5};
        const auto beside = scene.screen_points(off_lon, off_lat);
        REQUIRE(beside.seen.at(0));
        CHECK(scene.object_at(beside.x[0], beside.y[0]).first.empty());
    }
    SUBCASE("given back, and read again after the GPU was lost") {
        scene.gpu_lost();
        scene.render(device);
        REQUIRE(host.reads.size() == 2);
        CHECK(host.reads[1].request_id != host.reads[0].request_id);
        scene.image_ready(host.reads[1].request_id, 2, 2, pixels(2, 2, {0, 0, 0, 255}));
        scene.render(device);
        const int texture = scene.images.file("picture.png")->texture;
        CHECK(device.textures.contains(texture));
        scene.remove_object_id("ground");
        scene.render(device);
        CHECK(device.textures.contains(texture)); // the one in the air still shows it
        scene.remove_object_id("air");
        scene.render(device);
        CHECK_FALSE(device.textures.contains(texture));
        CHECK(scene.images.files.empty());
    }
    SUBCASE("a file that cannot be read is asked for again when added again") {
        go::ImageItem missing = image_on({10.0, 60.0, 11.0, 61.0});
        missing.image = "missing.png";
        scene.add_object(missing, "missing");
        scene.render(device);
        REQUIRE(host.reads.size() == 2);
        scene.image_failed(host.reads[1].request_id, true, 0.0);
        CHECK(scene.images.file("missing.png")->state == gimg::FILE_FAILED);
        CHECK_FALSE(scene.is_loading());
        scene.render(device);
        CHECK(host.reads.size() == 2);
        scene.add_object(missing, "missing");
        scene.render(device);
        CHECK(host.reads.size() == 3);
    }
}
