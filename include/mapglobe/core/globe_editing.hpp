// GlobeEditing: what an application edits with on the globe: drag handles with their
// guide lines, and the ruler. They behave as a 2D map widget's often do, so an
// application can drive both alike.
//
// Handles: markers the application puts on the ground (lon/lat), drawn above everything:
// white with a dark outline, the selected one yellow, in the point symbols. GlobeScene
// reports a press and release without moving as a click, and a drag as positions under
// the cursor and then a release. The application decides where a handle really goes
// (move_handle, set_handles). A fixed handle can only be clicked. Guides: dashed lines
// between handles, on the ground.
//
// Ruler: a geodesic line from a start to an end, a dashed circle round the start through
// the end, a disc at each end and a label with the distance (km and nmi) and the azimuth.

#pragma once

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_objects.hpp>

#include <array>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace mapglobe::globe_editing {

constexpr double HANDLE_SIZE = 11.0; // pixels
constexpr globe_device::Rgba HANDLE_FILL = {1.0, 1.0, 1.0, 1.0};
constexpr globe_device::Rgba HANDLE_SELECTED_FILL = {1.0, 200.0 / 255.0, 0.0, 1.0}; // #ffc800
constexpr globe_device::Rgba HANDLE_OUTLINE = {0.125, 0.125, 0.125, 1.0};           // #202020
constexpr double HANDLE_OUTLINE_WIDTH = 1.5;
constexpr double HIT_TOLERANCE = 3.0;  // pixels around a handle or ruler end
constexpr double CLICK_MAX_MOVE = 4.0; // pixels: more between press and release is a drag
inline const globe_lines::LineStyle GUIDE_STYLE = {
    {0.125, 0.125, 0.125, 0.8}, 1.0, 4.0, 4.0, 0.0, 0.0};
constexpr globe_device::Rgba RULER_COLOUR = {1.0, 0.0, 1.0, 1.0}; // #ff00ff
constexpr double RULER_WIDTH = 2.0;
constexpr int RULER_CIRCLE_POINTS = 360;
constexpr double RULER_END_SIZE = 9.0;
constexpr double RULER_LABEL_OFFSET = 12.0; // pixels from the end to the label box
constexpr globe_device::Rgba RULER_LABEL_BACKGROUND = {1.0, 1.0, 1.0, 215.0 / 255.0};
constexpr double RULER_FONT_SIZE = 12.0;
constexpr double LABEL_PADDING = 3.0;
constexpr double METRES_PER_NAUTICAL_MILE = 1852.0;
constexpr double DENSIFY_STEP = 0.1; // degrees between densified points
constexpr double ON_TOP = 1e12;      // z: handles and the ruler above every object

constexpr int RULER_EMPTY = 0;     // no ruler
constexpr int RULER_MEASURING = 1; // the start is set; the end follows the cursor
constexpr int RULER_PLACED = 2;    // both ends are set

inline const globe_chunks::SetId SET_GUIDES = {"__editing", "guides", true};
inline const globe_chunks::SetId SET_RULER_LINE = {"__editing", "ruler line", true};
inline const globe_chunks::SetId SET_RULER_CIRCLE = {"__editing", "ruler circle", true};
inline const globe_chunks::SetId SET_RULER_ENDS = {"__editing", "ruler ends", true};
inline const globe_chunks::SetId SET_RULER_LABEL = {"__editing", "ruler label", true};
/// The handles of one symbol, selected or not (Python's ("__editing", "handles", symbol,
/// selected)).
globe_chunks::SetId handles_set_id(const std::string& symbol, bool selected);

/// value with at most this many decimals, without trailing zeros: "12.5", "500".
std::string trimmed_number(double value, int decimals);
/// A distance for people: "12.345 km", "750 m".
std::string range_text(double metres);
/// Clockwise from north as three digits: "045°", "012.5°", 360 -> "000°" (UTF-8).
std::string azimuth_text(double azimuth);

struct RulerMeasure {
    double distance = 0.0; // metres
    double azimuth = 0.0;  // degrees at the start, 0 <= azimuth < 360
};
/// The geodesic from the start to the end.
RulerMeasure ruler_measure(double lon1, double lat1, double lon2, double lat2);
/// The ruler's label: "12.345 km (6.666 nmi)" and "045.2°" on a second line (no azimuth
/// when the ends are at the same place).
std::string ruler_text(double distance, double azimuth);

struct Handle {
    std::string handle_id;
    double lon = 0.0;
    double lat = 0.0;
    std::string symbol;
};

/// A guide line: lons and lats.
using Guide = std::pair<std::vector<double>, std::vector<double>>;

/// The ruler: start, end, distance (m) and azimuth (degrees).
struct Ruler {
    double lon1 = 0.0;
    double lat1 = 0.0;
    double lon2 = 0.0;
    double lat2 = 0.0;
    double distance = 0.0;
    double azimuth = 0.0;
};

/// The handles, guides and ruler of a scene, and the point and line sets that draw them
/// (GlobeScene adds them to its sets; they belong to no object, so they are never picked).
class Editing {
public:
    std::vector<Handle> handles; // in the order given
    std::string selected;
    std::set<std::string> fixed;
    std::vector<Guide> guides;
    bool ruler_on = false;
    int ruler_step = RULER_EMPTY;
    std::array<double, 4> ruler_points = {0.0, 0.0, 0.0, 0.0};
    bool dirty = true;
    std::vector<std::pair<globe_objects::PartKind, globe_chunks::SetId>> drawn; // in the scene

    // handles
    /// handles: (id, lon, lat, symbol); the others are removed.
    void set_handles(const std::vector<std::tuple<std::string, double, double, std::string>>& list);
    const Handle* find_handle(const std::string& handle_id) const;
    void move_handle(const std::string& handle_id, double lon, double lat);
    void set_selected(const std::string& handle_id);
    void set_fixed(const std::vector<std::string>& handle_ids);
    /// Dashed lines on the ground.
    void set_guides(std::vector<Guide> lines);

    // the ruler
    void set_ruler(int step, double lon1, double lat1, double lon2, double lat2);
    std::optional<Ruler> ruler() const;

    // drawing
    /// The point and line sets that draw the handles, guides and ruler now.
    std::vector<globe_objects::Part> build() const;
    std::vector<globe_objects::Part> ruler_sets() const;
};

double screen_distance(std::array<double, 2> a, std::array<double, 2> b);

} // namespace mapglobe::globe_editing
