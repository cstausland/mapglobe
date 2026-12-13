// The comparison of the shared test cases notices differences.

#include "case_runner.hpp"

#include <doctest/doctest.h>

using cases::json;

namespace {

bool agree(const json& e, const json& a) {
    return cases::compare(e, a, cases::Tolerance{1e-6, 1e-9}).empty();
}

} // namespace

TEST_CASE("the comparison notices differences") {
    CHECK(agree(json::array({1.0, "a", nullptr, true}), json::array({1.0 + 1e-9, "a", nullptr, true})));
    CHECK_FALSE(agree(json::array({1.0}), json::array({1.001})));
    CHECK_FALSE(agree(json::array({3}), json::array({4})));
    CHECK_FALSE(agree(json{{"a", 1}}, json{{"b", 1}}));
    CHECK_FALSE(agree(json::array({1, 2}), json::array({1})));
    CHECK_FALSE(agree("nan", 1.0));
    CHECK(agree("nan", "nan"));
    CHECK(agree(json{{"heading", 359.9999999999}}, json{{"heading", 0.0}}));
    CHECK_FALSE(agree(json{{"heading", 350.0}}, json{{"heading", 0.0}}));
    CHECK(agree(json{{"camera", {1.0, 2.0, 3.0, 360.0, 0.0}}},
                json{{"camera", {1.0, 2.0, 3.0, 0.0, 0.0}}}));
    CHECK_FALSE(agree(json{{"camera", {360.0, 2.0, 3.0, 0.0, 0.0}}},
                      json{{"camera", {0.0, 2.0, 3.0, 0.0, 0.0}}}));
    const json columns = {{"columns", {{-1000.0, 1000.0, 0.0, 500.0}}}};
    CHECK(agree(columns, json{{"columns", {{-1000.0, 1000.0, 1e-4, 500.0}}}}));
    CHECK_FALSE(agree(columns, json{{"columns", {{-1000.0, 1000.0, 1.0, 500.0}}}}));
}
