// tests/cases/depth_slices.json (its own format).

#include "case_runner.hpp"

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <doctest/doctest.h>

#include <cmath>

namespace gd = mapglobe::globe_depth;
using cases::json;

TEST_CASE("depth slices: tests/cases/depth_slices.json") {
    const json document = cases::load("depth_slices");
    for (const json& c : document["cases"]) {
        const std::string name = c["name"].get<std::string>();
        const auto slices = gd::plan_slices(cases::number(c["near"]), cases::number(c["ground_near"]),
                                            cases::number(c["far"]), cases::number(c["max_ratio"]),
                                            cases::number(c["slice_ratio"]));
        REQUIRE_MESSAGE(slices.size() == c["slices"].size(), name);
        for (std::size_t i = 0; i < slices.size(); ++i) {
            const double got[4] = {slices[i].near_plane, slices[i].far_plane, slices[i].cut_near,
                                   slices[i].cut_far};
            for (int k = 0; k < 4; ++k) {
                const double expected = cases::number(c["slices"][i][k]);
                CHECK_MESSAGE(std::abs(got[k] - expected) <= std::abs(expected) * 1e-9, name);
            }
        }
    }
}

TEST_CASE("depth slices meet and stay within the ratio") {
    const double inputs[4][3] = {
        {0.5, 1500.0, 430000.0}, {5.0, 2.0, 3.0e6}, {0.1, 0.5, 4000.0}, {2.0, 20000.0, 9.0e6}};
    for (const auto& in : inputs) {
        const auto s = gd::plan_slices(in[0], in[1], in[2], 5000.0, 2500.0);
        REQUIRE(s.size() == 2);
        const double split = s[0].cut_near;
        CHECK(s[1].cut_far == split);
        CHECK(s[0].cut_far == gd::NO_CUT);
        CHECK(s[1].cut_near == 0.0);
        CHECK(s[0].near_plane < split);
        CHECK(s[1].far_plane > split);
        CHECK(s[1].near_plane == in[0]);
        CHECK(s[0].far_plane == in[2]);
        CHECK(in[2] / s[0].near_plane <= 2500.0 * gd::SLICE_MARGIN * 1.000001);
        CHECK(s[1].far_plane / in[0] <= 2500.0 * gd::SLICE_MARGIN * 1.000001);
    }
}

TEST_CASE("fitted pull: a few depth steps where the draw ends, never more than the pull") {
    namespace gc = mapglobe::globe_chunks;
    const double near_plane = 300.0;
    const double far_plane = near_plane * 5000.0;
    const mapglobe::Mat4 p = mapglobe::globe_math::perspective_gl(40.0, 1.5, near_plane, far_plane);
    // Depth 0..1 at a view distance d
    const auto depth = [&](double d) {
        const double z = p.m[2][2] * -d + p.m[2][3];
        const double w = p.m[3][2] * -d + p.m[3][3];
        return 0.5 * (z / w + 1.0);
    };
    double before = 0.0;
    for (const double d : {300.0, 2000.0, 15000.0, 60000.0, 200000.0, 1.0e6}) {
        const double pull = gc::fitted_pull(d, near_plane);
        CHECK(pull >= before);
        before = pull;
        CHECK(pull <= gc::DEPTH_PULL);
        if (pull < gc::DEPTH_PULL) {
            // FITTED_STEPS steps of depth in half the range (two slices sharing it)
            const double steps = 0.5 * (depth(d) - depth(d * (1.0 - pull))) / gc::DEPTH_STEP;
            CHECK(steps >= gc::FITTED_STEPS);
            CHECK(steps <= gc::FITTED_STEPS * 1.01);
        }
    }
    CHECK(gc::fitted_pull(15000.0, near_plane) < 0.1 * gc::DEPTH_PULL);
    CHECK(gc::fitted_pull(1.0e6, near_plane) == gc::DEPTH_PULL);
    CHECK(gc::fitted_pull(1000.0, 0.0) == gc::DEPTH_PULL);
}
