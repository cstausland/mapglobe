// Overlays: images in the view's corners, given anew at each tick (a sensor's frame) and
// written into the same place of the atlas, without filling its pages or keeping the old
// images; given at other sizes, the old ones forgotten and the atlas started again when
// full; removed, forgotten.

#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_scene.hpp>

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <vector>

namespace ga = mapglobe::globe_atlas;
namespace gd = mapglobe::globe_device;
namespace gs = mapglobe::globe_scene;

namespace {

std::vector<std::uint8_t> pixels(int width, int height, int value) {
    return std::vector<std::uint8_t>(static_cast<std::size_t>(width) *
                                         static_cast<std::size_t>(height) * 4,
                                     static_cast<std::uint8_t>(value));
}

/// The images given to the atlas (the overlays') that it holds.
int given_images(const ga::Atlas& atlas) {
    int n = 0;
    for (const auto& image : atlas.images) {
        n += image->pixels ? 1 : 0;
    }
    return n;
}

std::size_t waiting_uploads(const ga::Atlas& atlas) {
    std::size_t n = 0;
    for (const ga::AtlasPage& page : atlas.pages) {
        n += page.uploads.size();
    }
    return n;
}

bool ready(const gs::GlobeScene& scene, const char* name) {
    const auto image = scene.atlas.find(scene.overlays.at(name).key);
    return image && image->state == ga::STATE_READY;
}

} // namespace

TEST_CASE("overlays: given anew at each tick without filling the atlas") {
    gd::Host host;
    gs::GlobeScene scene(host);
    scene.resize(800, 600, 1.5);
    gd::RecordingDevice device;
    // A sensor's frame of 320 x 240 at the ratio 1.5, under a legend in the same corner
    constexpr int W = 480;
    constexpr int H = 360;
    scene.set_overlay("legend", 200, 100, pixels(200, 100, 9), "top-left");
    scene.set_overlay("camera", W, H, pixels(W, H, 0), "top-left");
    scene.render(device);
    const ga::AtlasKey key = scene.overlays.at("camera").key;
    const auto first = scene.atlas.find(key);
    REQUIRE(first.get() != nullptr);
    REQUIRE(first->state == ga::STATE_READY);
    const int texture = scene.atlas.texture_of(*first);
    const auto [draws, rows] = scene.overlay_draws(1200.0, 900.0);
    REQUIRE(draws.size() == 2);
    CHECK(rows[1][1] > rows[0][1]); // the camera's frame under the legend
    const std::size_t pages = scene.atlas.pages.size();
    const std::size_t textures = device.textures.size();
    // Four pages hold about 80 of these: 200 ticks would fill them, each in a new place
    constexpr int TICKS = 200;

    SUBCASE("the same size: written into its place, frame after frame") {
        for (int tick = 1; tick <= TICKS; ++tick) {
            scene.set_overlay("camera", W, H, pixels(W, H, tick), "top-left");
            const std::size_t updates = device.updates.size();
            scene.render(device);
            REQUIRE(device.updates.size() == updates + 1);
            REQUIRE(device.updates.back() == std::tuple{texture, first->x, first->y, W, H});
        }
        CHECK(scene.overlays.at("camera").key == key);
        CHECK(scene.atlas.find(key).get() == first.get());
        CHECK(first->pixels->rgba[0] == TICKS);
        CHECK(scene.atlas.pages.size() == pages);
        CHECK(device.textures.size() == textures);
        CHECK(given_images(scene.atlas) == 2);
        // Drawn where it was, under the legend
        const auto [after, after_rows] = scene.overlay_draws(1200.0, 900.0);
        REQUIRE(after.size() == 2);
        CHECK(after_rows == rows);
    }
    SUBCASE("given while nothing is drawn (a hidden window): one upload waits") {
        for (int tick = 1; tick <= TICKS; ++tick) {
            scene.set_overlay("camera", W, H, pixels(W, H, tick), "top-left");
        }
        CHECK(waiting_uploads(scene.atlas) == 1);
        const std::size_t updates = device.updates.size();
        scene.render(device);
        CHECK(device.updates.size() == updates + 1);
        CHECK(waiting_uploads(scene.atlas) == 0);
    }
    SUBCASE("another size each time: the old ones forgotten, the atlas started again") {
        for (int tick = 1; tick <= TICKS; ++tick) {
            const int w = W - tick % 2; // never the size it had
            scene.set_overlay("camera", w, H, pixels(w, H, tick), "top-left");
            scene.render(device);
            REQUIRE(ready(scene, "camera"));
            REQUIRE(ready(scene, "legend"));
            REQUIRE(scene.overlay_draws(1200.0, 900.0).first.size() == 2);
            REQUIRE(given_images(scene.atlas) == 2);
            REQUIRE(static_cast<int>(scene.atlas.pages.size()) <= ga::MAX_PAGES);
            REQUIRE(device.textures.size() <= textures + ga::MAX_PAGES);
        }
        CHECK(scene.atlas.find(key).get() == nullptr);
    }
    SUBCASE("larger than a page: not drawn, and nothing started again") {
        const auto legend = scene.atlas.find(scene.overlays.at("legend").key);
        scene.set_overlay("camera", 3000, 100, pixels(3000, 100, 1), "top-left");
        CHECK_FALSE(ready(scene, "camera"));
        CHECK(scene.atlas.find(scene.overlays.at("legend").key).get() == legend.get()); // kept
        CHECK(scene.overlay_draws(1200.0, 900.0).first.size() == 1);
        CHECK(given_images(scene.atlas) == 2);
    }
    SUBCASE("removed: forgotten") {
        scene.remove_overlay("camera");
        CHECK(scene.atlas.find(key).get() == nullptr);
        CHECK(given_images(scene.atlas) == 1);
        CHECK(scene.overlay_draws(1200.0, 900.0).first.size() == 1);
    }
}
