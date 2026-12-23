// A globe drawn by another program, steered by calls that travel as bytes: a page's globe
// (mapglobe::web) steered from Python.
//
// RemoteGlobe is the steering end: a GlobeView that never draws. A call is made on it first,
// so a wrong one is refused at once and with the same words as anywhere, and it knows what
// was set; then the call goes out as a message. state() has the messages that bring a globe
// that has seen nothing (a page opened late, or loaded again) to where this one is.
// apply() is the drawing end.
//
// A message: its length (4 bytes), the call's number in Calls (2 bytes), and the arguments
// (globe_wire). Messages follow one another without anything between them. Both ends must be
// of one version.

#pragma once

#include <mapglobe/core/globe_view.hpp>
#include <mapglobe/core/globe_wire.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace mapglobe::globe_remote {

using globe_view::GlobeView;
using Message = globe_wire::Bytes;

/// What only the drawing end has.
class PageCalls {
public:
    virtual ~PageCalls() = default;
    /// A file (a picture, an icon, a model) that items name by this path.
    virtual void set_file(const std::string& path, const std::vector<std::uint8_t>& bytes) = 0;
    virtual void set_max_pixel_ratio(double ratio) = 0;
    virtual void set_one_finger_for_page(bool on) = 0;
    /// The steering end has moved the camera this many times: the page says it back with
    /// where its camera is, so that an answer given before the last move is not believed.
    virtual void camera_calls(std::uint32_t count) = 0;
};

template <auto... F>
struct CallList {
    static constexpr std::size_t size = sizeof...(F);
};

/// The calls that travel; a call's number is its place here.
using Calls = CallList<
    &GlobeView::load_basemap_entries, &GlobeView::set_layers, &GlobeView::set_layer_visible,
    &GlobeView::set_layer_opacity, &GlobeView::set_layer_shading, &GlobeView::set_pole_feather,
    &GlobeView::set_height_sources, &GlobeView::set_terrain, &GlobeView::set_vertical_exaggeration,
    &GlobeView::add_lines, &GlobeView::remove_lines, &GlobeView::set_lines_visible,
    &GlobeView::add_points, &GlobeView::remove_points, &GlobeView::set_points_visible,
    &GlobeView::set_coastlines, &GlobeView::set_graticule, &GlobeView::add_object,
    &GlobeView::remove_object_id, &GlobeView::set_object_visible, &GlobeView::set_object_z,
    &GlobeView::set_object_highlighted, &GlobeView::set_object_pose, &GlobeView::set_object_poses,
    &GlobeView::set_object_range, &GlobeView::set_object_ranges, &GlobeView::set_object_transform,
    &GlobeView::set_object_transforms, &GlobeView::set_segments, &GlobeView::set_object_points,
    &GlobeView::set_grid_values, &GlobeView::set_tile_download_enabled, &GlobeView::set_handles,
    &GlobeView::set_selected_handle, &GlobeView::set_fixed_handles, &GlobeView::move_handle,
    &GlobeView::clear_handles, &GlobeView::cancel_handle_drag, &GlobeView::set_handle_guides,
    &GlobeView::set_ruler_enabled, &GlobeView::set_ruler, &GlobeView::start_ruler,
    &GlobeView::clear_ruler, &GlobeView::ruler_escape, &GlobeView::set_overlay_rgba,
    &GlobeView::remove_overlay, &GlobeView::set_attribution_overlay, &GlobeView::center_on,
    &GlobeView::set_sky, &GlobeView::fly_to, &GlobeView::zoom_to_bbox, &GlobeView::follow_object,
    &GlobeView::stop_following, &GlobeView::apply_view_state, &GlobeView::set_lighting,
    &GlobeView::set_night_brightness, &GlobeView::set_sun_follows_camera, &GlobeView::set_shadows,
    &GlobeView::set_shadow_distance, &GlobeView::set_field_of_view, &GlobeView::set_camera_pose,
    &GlobeView::set_camera_input, &GlobeView::set_max_distance, &GlobeView::set_star_rotation,
    &GlobeView::set_stars, &GlobeView::set_star_catalogue, &GlobeView::set_time,
    &GlobeView::set_double_click_zoom, &GlobeView::set_inertia, &GlobeView::set_keep_north,
    &GlobeView::set_depth_slicing, &GlobeView::set_tile_edges, &PageCalls::set_file,
    &PageCalls::set_max_pixel_ratio, &PageCalls::set_one_finger_for_page, &PageCalls::camera_calls>;

template <auto F>
struct Call {};

namespace detail {

template <auto F, auto... G>
constexpr std::size_t place_in(CallList<G...>) {
    std::size_t at = 0;
    const bool found = ((std::is_same_v<Call<F>, Call<G>> || (++at, false)) || ...);
    return found ? at : sizeof...(G);
}

/// What an argument is while it waits for the call.
template <typename A>
struct StoredAs {
    using type = std::remove_cvref_t<A>;
};
template <typename T>
struct StoredAs<std::span<const T>> {
    using type = std::vector<T>;
};
template <typename A>
using Stored = typename StoredAs<A>::type;

template <typename M>
struct Member;
template <typename R, typename C, typename... A>
struct Member<R (C::*)(A...)> {
    using Class = C;
    using Result = R;
    static void write(globe_wire::Writer& out, const std::remove_cvref_t<A>&... args) {
        (out.put(args), ...);
    }
    template <auto F>
    static void run(C& target, globe_wire::Reader& in) {
        std::tuple<Stored<A>...> args{in.get<Stored<A>>()...}; // in braces: in this order
        std::apply([&](auto&... a) { (target.*F)(a...); }, args);
    }
};

} // namespace detail

template <auto F>
inline constexpr std::size_t number_of = detail::place_in<F>(Calls{});
template <auto F>
inline constexpr bool is_page_call =
    std::is_same_v<typename detail::Member<decltype(F)>::Class, PageCalls>;

/// A call as a message.
template <auto F, typename... A>
Message message(const A&... args) {
    static_assert(number_of<F> < Calls::size, "not one of the calls that travel (Calls)");
    globe_wire::Writer out;
    out.put(std::uint32_t{0});
    out.put(static_cast<std::uint16_t>(number_of<F>));
    detail::Member<decltype(F)>::write(out, args...);
    const auto size = static_cast<std::uint32_t>(out.bytes.size() - sizeof(std::uint32_t));
    std::memcpy(out.bytes.data(), &size, sizeof(size));
    return std::move(out.bytes);
}

/// Make the calls of these messages, in order. One that fails (it cannot: the steering end
/// has made it) does not stop the others; returns what the last failure said, or "".
/// Throws std::runtime_error for bytes that are not messages.
std::string apply(std::span<const std::uint8_t> messages, GlobeView& view, PageCalls& page);

/// How state() has what a call set: from the globe itself (or not at all), or as the last
/// message of the call, or of the call for that name (its first argument).
enum class Kept { by_the_globe, last, last_by_name };
template <auto F>
inline constexpr Kept kept = Kept::by_the_globe;
template <>
inline constexpr Kept kept<&GlobeView::set_pole_feather> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::load_basemap_entries> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_height_sources> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::add_lines> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&GlobeView::set_lines_visible> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&GlobeView::add_points> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&GlobeView::set_points_visible> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&GlobeView::set_coastlines> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_graticule> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_tile_download_enabled> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_overlay_rgba> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&GlobeView::set_attribution_overlay> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_star_rotation> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_star_catalogue> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_double_click_zoom> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_inertia> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_depth_slicing> = Kept::last;
template <>
inline constexpr Kept kept<&GlobeView::set_tile_edges> = Kept::last;
template <>
inline constexpr Kept kept<&PageCalls::set_file> = Kept::last_by_name;
template <>
inline constexpr Kept kept<&PageCalls::set_max_pixel_ratio> = Kept::last;
template <>
inline constexpr Kept kept<&PageCalls::set_one_finger_for_page> = Kept::last;

/// The calls that move the camera.
template <auto F>
inline constexpr bool moves_camera = number_of<F> == number_of<&GlobeView::center_on> ||
                                     number_of<F> == number_of<&GlobeView::fly_to> ||
                                     number_of<F> == number_of<&GlobeView::zoom_to_bbox> ||
                                     number_of<F> == number_of<&GlobeView::follow_object> ||
                                     number_of<F> == number_of<&GlobeView::stop_following> ||
                                     number_of<F> == number_of<&GlobeView::apply_view_state> ||
                                     number_of<F> == number_of<&GlobeView::set_camera_pose>;

/// Where a page's globe is, as it tells the steering end.
struct PageView {
    globe_scene::ViewState camera; // lit too
    std::string followed;
    double width = 0.0; // logical pixels
    double height = 0.0;
    std::uint32_t camera_calls = 0; // PageCalls::camera_calls, said back
};

class RemoteGlobe : public GlobeView {
public:
    /// basemaps, heights: basemaps.json and heights.json as text, for the base layer and the
    /// built-in height sources the drawing end has from the start ("": none).
    explicit RemoteGlobe(const std::string& basemaps = "", const std::string& heights = "");
    ~RemoteGlobe() override;

    /// Who is given each message, as the call is made.
    void set_sink(std::function<void(const Message&)> sink) { sink_ = std::move(sink); }

    /// Make one of the calls: here, and then there. Throws as the call does, and then
    /// nothing goes out.
    template <auto F, typename... A>
    auto call(const A&... args) {
        using Result = typename detail::Member<decltype(F)>::Result;
        if constexpr (number_of<F> == number_of<&GlobeView::load_basemap_entries>) {
            check_sources(args...);
        } else if constexpr (number_of<F> == number_of<&GlobeView::set_height_sources>) {
            check_sources(std::get<0>(std::tie(args...)));
        }
        if constexpr (is_page_call<F>) {
            send<F>(args...);
        } else if constexpr (std::is_void_v<Result>) {
            (static_cast<GlobeView*>(this)->*F)(args...);
            after<F>(args...);
        } else {
            Result result = (static_cast<GlobeView*>(this)->*F)(args...);
            after<F>(args...);
            return result;
        }
    }

    /// The messages that bring a new globe to where this one is.
    Message state();

    // What the user does in the page: taken in here, and not sent back
    void page_view(const PageView& view);
    void page_handle(const std::string& handle_id, double lon, double lat);
    /// step: globe_editing::RULER_*; points: lon1, lat1, lon2, lat2.
    void page_ruler(bool enabled, int step, const std::array<double, 4>& points);

private:
    class QuietHost;

    std::shared_ptr<QuietHost> quiet_;
    std::function<void(const Message&)> sink_;
    /// The kept messages, by call and name; the number says which was made last.
    std::map<std::pair<std::size_t, std::string>, std::pair<long long, Message>> kept_;
    long long serial_ = 0;
    int calls_ = 0;
    std::uint32_t camera_calls_ = 0;
    bool placed_ = false; // the camera was last placed by set_camera_pose
    std::optional<Message> follow_;

    explicit RemoteGlobe(std::shared_ptr<QuietHost> host);
    /// Throws std::invalid_argument for a source without an address, or a place under root:
    /// the page cannot read this computer's files.
    static void check_sources(std::span<const globe_tiles::TileSet> sources,
                              const std::string& root = "");
    static void check_sources(std::span<const globe_heights::HeightSource> sources);
    void settle();
    void camera_moved();
    void keep(std::size_t call, const std::string& name, const Message& bytes);
    void forget(std::size_t call, const std::string& name) { kept_.erase({call, name}); }

    template <auto F, typename... A>
    void send(const A&... args) {
        const Message bytes = message<F>(args...);
        if constexpr (kept<F> == Kept::last) {
            keep(number_of<F>, "", bytes);
        } else if constexpr (kept<F> == Kept::last_by_name) {
            keep(number_of<F>, std::get<0>(std::tie(args...)), bytes);
        }
        if (sink_) {
            sink_(bytes);
        }
    }

    template <auto F, typename... A>
    void after(const A&... args) {
        if constexpr (moves_camera<F>) {
            camera_moved();
            placed_ = number_of<F> == number_of<&GlobeView::set_camera_pose>;
            follow_.reset();
            if constexpr (number_of<F> == number_of<&GlobeView::follow_object>) {
                follow_ = message<F>(args...);
            }
            // Said first: an answer that names it has seen the call, or is about to
            send<&PageCalls::camera_calls>(++camera_calls_);
        }
        send<F>(args...);
        if constexpr (number_of<F> == number_of<&GlobeView::remove_lines>) {
            forget(number_of<&GlobeView::add_lines>, args...);
            forget(number_of<&GlobeView::set_lines_visible>, args...);
        } else if constexpr (number_of<F> == number_of<&GlobeView::remove_points>) {
            forget(number_of<&GlobeView::add_points>, args...);
            forget(number_of<&GlobeView::set_points_visible>, args...);
        } else if constexpr (number_of<F> == number_of<&GlobeView::remove_overlay>) {
            forget(number_of<&GlobeView::set_overlay_rgba>, args...);
        }
        settle();
    }
};

} // namespace mapglobe::globe_remote
