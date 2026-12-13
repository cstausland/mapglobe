// The shared test cases (tests/cases), as far as the port has come. A case whose
// function is not ported yet is counted, not failed; the summary says how many.

#include "case_runner.hpp"

#include <doctest/doctest.h>

#include <functional>
#include <set>
#include <sstream>

namespace {

using cases::json;

void register_all() {
    static bool done = false;
    if (!done) {
        done = true;
        cases::register_globe_math();
        cases::register_globe_tiles();
        cases::register_globe_camera();
        cases::register_globe_depth();
        cases::register_globe_editing();
        cases::register_globe_chunks();
        cases::register_globe_lines();
        cases::register_globe_points();
        cases::register_globe_meshes();
        cases::register_globe_polygons();
        cases::register_globe_objects();
        cases::register_globe_picking();
    }
}

} // namespace

TEST_CASE("shared cases: calls") {
    register_all();
    const json document = cases::load("calls");
    const cases::Tolerance file_tolerance =
        cases::tolerance_of(document.value("tolerance", json()), cases::default_tolerance("calls"));
    int run = 0;
    int waiting = 0;
    std::set<std::string> not_ported;
    for (const json& c : document["cases"]) {
        const std::string function = c["function"].get<std::string>();
        const auto found = cases::calls().find(function);
        if (found == cases::calls().end()) {
            not_ported.insert(function);
            ++waiting;
            continue;
        }
        ++run;
        const cases::Tolerance tolerance =
            cases::tolerance_of(c.value("tolerance", json()), file_tolerance);
        json actual;
        try {
            actual = found->second(c["args"]);
        } catch (const std::exception& e) {
            FAIL_CHECK(function << " threw: " << e.what());
            continue;
        }
        const std::vector<std::string> problems = cases::compare(c["result"], actual, tolerance);
        if (!problems.empty()) {
            std::ostringstream out;
            out << function << " " << c["args"].dump().substr(0, 160);
            for (const std::string& p : problems) {
                out << "\n  " << p;
            }
            FAIL_CHECK(out.str());
        }
    }
    MESSAGE("calls: " << run << " cases run, " << waiting << " waiting for " << not_ported.size()
                      << " functions not ported yet");
}

namespace {

/// Runs every case of a file whose kind is ported, comparing what `run` gives with the
/// outputs the file holds under `key`.
void check_file(const std::string& name, const std::string& key,
                const std::function<json(const json&)>& run) {
    const json document = cases::load(name);
    const std::string kind = document["kind"].get<std::string>();
    const cases::Tolerance file_tolerance =
        cases::tolerance_of(document.value("tolerance", json()), cases::default_tolerance(kind));
    int count = 0;
    for (const json& c : document["cases"]) {
        ++count;
        const cases::Tolerance tolerance =
            cases::tolerance_of(c.value("tolerance", json()), file_tolerance);
        json actual;
        try {
            actual = run(c);
        } catch (const std::exception& e) {
            FAIL_CHECK(name << " / " << c.value("name", "?") << " threw: " << e.what());
            continue;
        }
        const std::vector<std::string> problems = cases::compare(c[key], actual[key], tolerance);
        if (!problems.empty()) {
            std::ostringstream out;
            out << name << " / " << c.value("name", "?");
            for (const std::string& p : problems) {
                out << "\n  " << p;
            }
            FAIL_CHECK(out.str());
        }
    }
    MESSAGE(name << ": " << count << " cases run");
}

} // namespace

TEST_CASE("shared cases: camera") {
    check_file("camera", "result", cases::run_camera);
}

TEST_CASE("shared cases: gestures") {
    check_file("gestures", "outputs", cases::run_gestures);
}

static void check_scene_file(const std::string& name) {
    register_all();
    const json document = cases::load(name);
    const std::string tile_sets = document["tile_sets"].get<std::string>();
    check_file(name, "outputs", [&](const json& c) { return cases::run_scene(c, tile_sets); });
}

TEST_CASE("shared cases: scene_tiles") {
    check_scene_file("scene_tiles");
}

TEST_CASE("shared cases: scene_objects") {
    check_scene_file("scene_objects");
}

TEST_CASE("shared cases: scene_editing") {
    check_scene_file("scene_editing");
}
