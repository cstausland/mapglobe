// The data that the Qt layer bundles as resources, and its functions that read them.

#include <mapglobe/qt/globe_view.hpp>

#include <doctest/doctest.h>

#include <memory>
#include <thread>

using namespace mapglobe;

TEST_CASE("bundled_geoid: EGM2008 from the resources, decoded once for every thread") {
    std::shared_ptr<const globe_geoid::Geoid> on_other_thread;
    std::thread other([&] { on_other_thread = qt::bundled_geoid(); });
    const std::shared_ptr<const globe_geoid::Geoid> geoid = qt::bundled_geoid();
    other.join();
    REQUIRE(geoid != nullptr);
    CHECK(on_other_thread == geoid);
    CHECK(qt::bundled_geoid() == geoid);
    CHECK(geoid->title() == "EGM2008 geoid heights, 5' grid");
    CHECK(geoid->height(0.0, 0.0) == doctest::Approx(17.226).epsilon(1e-12));
    CHECK(geoid->height(0.0, 90.0) == doctest::Approx(14.898).epsilon(1e-12));
}
