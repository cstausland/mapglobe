#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_picking.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace mapglobe::globe_scene {

namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gdepth = globe_depth;
namespace ge = globe_editing;
namespace gm = globe_math;
namespace go = globe_objects;
namespace gt = globe_tiles;

namespace {

gc::SetId named(const std::string& set_id) {
    return {set_id, "", false};
}

std::optional<double> z_of(const gc::ChunkedSet* set) {
    return set ? std::optional<double>(set->z) : std::nullopt;
}

bool starts_with(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

GlobeScene::GlobeScene(gd::Host& host_)
    : host(host_), controller(camera, heights, *this), points(atlas), listener(&default_listener_),
      start_time(host_.now()) {
    surface.heights = &heights; // the ground under the surface's meshes
}

gc::ChunkedSets& GlobeScene::sets_of(go::PartKind kind) {
    switch (kind) {
    case go::PartKind::lines:
        return lines;
    case go::PartKind::points:
        return points;
    case go::PartKind::images:
    case go::PartKind::grids:
        return images;
    case go::PartKind::models:
        return models;
    default:
        return meshes;
    }
}

// ----------------------------------------------------------------- setup

void GlobeScene::set_listener(SceneListener& scene_listener) {
    listener = &scene_listener;
}

void GlobeScene::set_layers(const std::vector<std::shared_ptr<gt::ImageryLayer>>& new_layers) {
    surface.set_layers(new_layers);
    host.request_redraw();
    listener->view_changed();
}

std::vector<std::shared_ptr<gt::ImageryLayer>> GlobeScene::layers() const {
    return surface.layers;
}

void GlobeScene::set_layer_visible(const std::string& layer_id, bool on) {
    if (gt::ImageryLayer* layer = surface.layer(layer_id)) {
        layer->visible = on;
        host.request_redraw();
        listener->view_changed();
    }
}

void GlobeScene::set_layer_opacity(const std::string& layer_id, double opacity) {
    if (gt::ImageryLayer* layer = surface.layer(layer_id)) {
        layer->opacity = std::max(0.0, std::min(1.0, opacity));
        host.request_redraw();
    }
}

void GlobeScene::set_layer_shading(const std::string& layer_id, double shading) {
    if (!globe_light::valid_fraction(shading)) {
        throw std::invalid_argument("shading must be from 0 to 1");
    }
    if (gt::ImageryLayer* layer = surface.layer(layer_id)) {
        layer->shading = shading;
        host.request_redraw();
    }
}

void GlobeScene::set_pole_feather(double degrees) {
    surface.feather = std::max(0.0, degrees);
    host.request_redraw();
}

void GlobeScene::set_user_agent(const std::string& user_agent) {
    surface.user_agent = user_agent;
}

void GlobeScene::set_lines(const std::string& set_id, std::span<const double> lons,
                           std::span<const double> lats, std::span<const std::int64_t> starts,
                           const std::string& colour, double width, double dash, double gap,
                           double height, double densify_step) {
    const gd::Rgba rgba = gt::parse_colour(colour).value_or(gd::Rgba{0.0, 0.0, 0.0, 1.0});
    const globe_lines::LineStyle style = {rgba, width, dash, gap, 0.0, 0.0};
    // Above the ellipsoid: drawn as exaggerated, about sea level (kept, to be made again)
    const double factor = heights.exaggeration();
    double heights_one[1] = {height};
    globe_lines::HeightBase base;
    if (height != 0.0 && factor != 1.0) {
        if (heights.layer()) {
            base = [this, factor](std::span<const double> at_lons, std::span<const double> at_lats,
                                  std::span<double> at_heights) {
                std::vector<double> sea(at_heights.size());
                heights.sea_level(at_lons, at_lats, sea);
                for (std::size_t i = 0; i < at_heights.size(); ++i) {
                    at_heights[i] = sea[i] + factor * (at_heights[i] - sea[i]);
                }
            };
        } else {
            heights_one[0] = factor * height;
        }
    }
    auto line_set = std::make_shared<globe_lines::LineSet>(
        named(set_id), lons, lats, starts, style, heights_one, densify_step, "lonlat", base);
    line_set->z = take_z(z_of(lines.find(named(set_id))));
    lines.add(line_set);
    if (height != 0.0) {
        raised_lines[set_id] = {std::vector<double>(lons.begin(), lons.end()),
                                std::vector<double>(lats.begin(), lats.end()),
                                std::vector<std::int64_t>(starts.begin(), starts.end()),
                                colour,
                                width,
                                dash,
                                gap,
                                height,
                                densify_step};
    } else {
        raised_lines.erase(set_id);
    }
    host.request_redraw();
}

void GlobeScene::remove_lines(const std::string& set_id) {
    lines.remove(named(set_id));
    raised_lines.erase(set_id);
    host.request_redraw();
}

void GlobeScene::set_lines_visible(const std::string& set_id, bool on) {
    if (gc::ChunkedSet* line_set = lines.find(named(set_id))) {
        line_set->visible = on;
        host.request_redraw();
    }
}

void GlobeScene::set_graticule(bool on) {
    lines.graticule_on = on;
    host.request_redraw();
}

void GlobeScene::set_points(const std::string& set_id, std::span<const double> lons,
                            std::span<const double> lats, std::span<const double> point_heights,
                            const std::string& colour, double size,
                            const std::string& outline_colour, double outline_width) {
    globe_points::PointStyle style;
    style.colour = gt::parse_colour(colour).value_or(gd::Rgba{1.0, 0.0, 0.0, 1.0});
    style.size = size;
    style.outline_colour = gt::parse_colour(outline_colour).value_or(gd::Rgba{1.0, 1.0, 1.0, 1.0});
    style.outline_width = outline_width;
    // Above the ellipsoid: drawn as exaggerated, about sea level (kept, to be made again);
    // all at 0, on the ground
    const bool raised =
        std::any_of(point_heights.begin(), point_heights.end(), [](double h) { return h != 0.0; });
    std::vector<double> drawn(point_heights.begin(), point_heights.end());
    const double factor = heights.exaggeration();
    if (raised && factor != 1.0) {
        if (drawn.size() == 1 && lons.size() > 1) {
            drawn.assign(lons.size(), drawn[0]);
        }
        std::vector<double> sea(drawn.size(), 0.0);
        heights.sea_level(lons.first(drawn.size()), lats.first(drawn.size()), sea);
        for (std::size_t i = 0; i < drawn.size(); ++i) {
            drawn[i] = sea[i] + factor * (drawn[i] - sea[i]);
        }
    }
    auto point_set = std::make_shared<globe_points::PointSet>(named(set_id), lons, lats, drawn,
                                                              style.image_key());
    point_set->z = take_z(z_of(points.find(named(set_id))));
    points.add(point_set);
    if (raised) {
        raised_points[set_id] = {std::vector<double>(lons.begin(), lons.end()),
                                 std::vector<double>(lats.begin(), lats.end()),
                                 std::vector<double>(point_heights.begin(), point_heights.end()),
                                 colour,
                                 size,
                                 outline_colour,
                                 outline_width};
    } else {
        raised_points.erase(set_id);
    }
    host.request_redraw();
}

void GlobeScene::remove_points(const std::string& set_id) {
    points.remove(named(set_id));
    raised_points.erase(set_id);
    host.request_redraw();
}

void GlobeScene::set_points_visible(const std::string& set_id, bool on) {
    if (gc::ChunkedSet* point_set = points.find(named(set_id))) {
        point_set->visible = on;
        host.request_redraw();
    }
}

double GlobeScene::take_z(std::optional<double> old_z) {
    if (old_z) {
        return *old_z;
    }
    const double z = next_z;
    next_z += 1.0;
    return z;
}

// ----------------------------------------------------------------- objects

void GlobeScene::add_object(const go::Item& item, const std::string& object_id) {
    // A 3D grid is drawn by the volumes, not by parts (made first: it may be refused)
    std::optional<globe_grids3d::Volume> volume;
    if (const auto* grid3d = std::get_if<go::Grid3DItem>(&item)) {
        volume = go::volume_of(*grid3d, &heights);
    }
    const auto old = objects.find(object_id);
    SceneObject entry;
    entry.item = item;
    entry.follows_ground = go::follows_ground(item);
    entry.follows_sea = go::follows_sea(item);
    entry.z = take_z(old != objects.end() ? std::optional<double>(old->second.z) : std::nullopt);
    if (old != objects.end()) {
        entry.visible = old->second.visible;
        entry.highlighted = old->second.highlighted;
        remove_parts(old->second);
    }
    if (volume) {
        grids3d.set(object_id, std::move(*volume)); // the same levels keep their texture
        grids3d.set_visible(object_id, entry.visible);
    } else {
        grids3d.remove(object_id);
    }
    for (go::Part& part : go::build_parts(item, object_id, ground_floor, &heights)) {
        part.set->z = entry.z;
        part.set->owner = object_id;
        part.set->visible = entry.visible;
        part.set->highlighted = entry.highlighted;
        gc::ChunkedSets& kind = sets_of(part.kind);
        kind.add(part.set);
        entry.parts.emplace_back(&kind, part.set);
    }
    entry.built = go::placement_of(item, &heights);
    if (old == objects.end()) {
        object_order.push_back(object_id);
    }
    objects[object_id] = std::move(entry);
    host.request_redraw();
}

void GlobeScene::set_object_z(const std::string& object_id, double z) {
    const auto it = objects.find(object_id);
    if (it == objects.end() || it->second.z == z) {
        return;
    }
    SceneObject& entry = it->second;
    entry.z = z;
    for (auto& [kind, part] : entry.parts) {
        part->z = entry.z;
    }
    next_z = std::max(next_z, entry.z + 1.0);
    host.request_redraw();
}

void GlobeScene::remove_object_id(const std::string& object_id) {
    const auto it = objects.find(object_id);
    if (it != objects.end()) {
        if (object_id == followed) {
            stop_following();
        }
        remove_parts(it->second);
        grids3d.remove(object_id);
        objects.erase(it);
        object_order.erase(std::find(object_order.begin(), object_order.end(), object_id));
        host.request_redraw();
    }
}

void GlobeScene::set_object_visible(const std::string& object_id, bool on) {
    const auto it = objects.find(object_id);
    if (it != objects.end()) {
        it->second.visible = on;
        for (auto& [kind, part] : it->second.parts) {
            part->visible = on;
        }
        grids3d.set_visible(object_id, on);
        host.request_redraw();
    }
}

void GlobeScene::set_object_highlighted(const std::string& object_id, bool on) {
    const auto it = objects.find(object_id);
    if (it != objects.end()) {
        it->second.highlighted = on;
        for (auto& [kind, part] : it->second.parts) {
            part->highlighted = on;
        }
        host.request_redraw();
    }
}

void GlobeScene::set_object_pose(const std::string& object_id, const go::Pose& pose) {
    const std::string ids[1] = {object_id};
    const go::Pose poses[1] = {pose};
    set_object_poses(ids, poses);
}

void GlobeScene::set_object_poses(std::span<const std::string> object_ids,
                                  std::span<const go::Pose> poses) {
    if (object_ids.size() != poses.size()) {
        throw std::invalid_argument("set_object_poses needs one pose for each object");
    }
    std::vector<std::pair<std::unordered_map<std::string, SceneObject>::iterator, go::Item>> due;
    due.reserve(object_ids.size());
    for (std::size_t i = 0; i < object_ids.size(); ++i) {
        const auto it = objects.find(object_ids[i]);
        if (it == objects.end()) {
            throw std::invalid_argument("there is no object " + object_ids[i]);
        }
        due.emplace_back(it, go::with_pose(it->second.item, poses[i]));
    }
    for (auto& [it, item] : due) {
        move_object(it->first, it->second, std::move(item));
    }
    if (!due.empty()) {
        host.request_redraw();
    }
}

void GlobeScene::set_object_range(const std::string& object_id, double from, double to) {
    const std::string ids[1] = {object_id};
    const double froms[1] = {from};
    const double tos[1] = {to};
    set_object_ranges(ids, froms, tos);
}

void GlobeScene::set_object_ranges(std::span<const std::string> object_ids,
                                   std::span<const double> froms, std::span<const double> tos) {
    if (object_ids.size() != froms.size() || object_ids.size() != tos.size()) {
        throw std::invalid_argument("set_object_ranges needs one range for each object");
    }
    std::vector<SceneObject*> due;
    due.reserve(object_ids.size());
    for (std::size_t i = 0; i < object_ids.size(); ++i) {
        const auto it = objects.find(object_ids[i]);
        if (it == objects.end()) {
            throw std::invalid_argument("there is no object " + object_ids[i]);
        }
        go::set_range(it->second.item, froms[i], tos[i], true);
        due.push_back(&it->second);
    }
    for (std::size_t i = 0; i < due.size(); ++i) {
        go::set_range(due[i]->item, froms[i], tos[i]);
        const gc::MeasureRange range = {froms[i], tos[i]};
        for (auto& [kind, part] : due[i]->parts) {
            if (!part->chunk_measures.empty()) {
                part->range = range;
            }
        }
    }
    if (!due.empty()) {
        host.request_redraw();
    }
}

void GlobeScene::set_object_transform(const std::string& object_id,
                                      const std::optional<go::Transform>& transform) {
    if (transform) {
        const std::string ids[1] = {object_id};
        const go::Transform transforms[1] = {*transform};
        set_object_transforms(ids, transforms);
        return;
    }
    const auto it = objects.find(object_id);
    if (it == objects.end()) {
        throw std::invalid_argument("there is no object " + object_id);
    }
    SceneObject& entry = it->second;
    if (auto* shape_item = std::get_if<go::ShapeItem>(&entry.item)) {
        shape_item->transform.reset();
    } else if (auto* mesh_item = std::get_if<go::MeshItem>(&entry.item)) {
        mesh_item->transform.reset();
    } else {
        throw std::invalid_argument("only a shape or a mesh takes a transform");
    }
    for (auto& [kind, part] : entry.parts) {
        part->set_motion(std::nullopt);
    }
    host.request_redraw();
}

void GlobeScene::set_object_transforms(std::span<const std::string> object_ids,
                                       std::span<const go::Transform> transforms) {
    if (object_ids.size() != transforms.size()) {
        throw std::invalid_argument("set_object_transforms needs one transform for each object");
    }
    std::vector<SceneObject*> due;
    due.reserve(object_ids.size());
    for (std::size_t i = 0; i < object_ids.size(); ++i) {
        const auto it = objects.find(object_ids[i]);
        if (it == objects.end()) {
            throw std::invalid_argument("there is no object " + object_ids[i]);
        }
        if (go::transform_of(it->second.item)) {
            go::check_transform(transforms[i]); // the item was checked when it took one
        } else {
            go::check_transform(it->second.item, transforms[i]);
        }
        due.push_back(&it->second);
    }
    for (std::size_t i = 0; i < due.size(); ++i) {
        SceneObject& entry = *due[i];
        if (auto* shape_item = std::get_if<go::ShapeItem>(&entry.item)) {
            if (!shape_item->transform) {
                // Its first: built again, its lines in few chunks (globe_lines::LineSet's
                // whole), which are cheaper to move
                go::ShapeItem moved = *shape_item;
                moved.transform = transforms[i];
                add_object(moved, object_ids[i]);
                continue;
            }
            shape_item->transform = transforms[i];
        } else {
            std::get<go::MeshItem>(entry.item).transform = transforms[i];
        }
        const Motion motion = go::motion_of(transforms[i]);
        for (auto& [kind, part] : entry.parts) {
            part->set_motion(motion);
        }
    }
    if (!due.empty()) {
        host.request_redraw();
    }
}

void GlobeScene::set_segments(const std::string& object_id, std::span<const go::GeoPoint> starts,
                              std::span<const go::GeoPoint> ends,
                              std::span<const std::string> colours, double width) {
    if (ends.size() != starts.size() || (colours.size() != 1 && colours.size() != starts.size())) {
        throw std::invalid_argument(
            "set_segments needs an end for each start, and one colour or one for each segment");
    }
    if (!(std::isfinite(width) && width > 0.0)) {
        throw std::invalid_argument("the segments' width must be above 0");
    }
    go::ShapeItem item;
    item.interpolation = "straight";
    item.altitude_mode = "ellipsoid";
    item.width = width;
    item.rings.reserve(starts.size());
    for (std::size_t i = 0; i < starts.size(); ++i) {
        for (const go::GeoPoint& p : {starts[i], ends[i]}) {
            if (!std::isfinite(p[0]) || !std::isfinite(p[2]) || !(std::abs(p[1]) <= 90.0)) {
                throw std::invalid_argument(
                    "a segment's ends must be numbers, their latitudes -90 to 90");
            }
        }
        item.rings.push_back({starts[i], ends[i]});
    }
    if (colours.size() == 1) {
        item.colour = colours[0];
    } else {
        item.line_colours.assign(colours.begin(), colours.end());
    }
    add_object(item, object_id);
}

void GlobeScene::set_object_points(const std::string& object_id, std::span<const double> lons,
                                   std::span<const double> lats, std::span<const double> alts) {
    const auto it = objects.find(object_id);
    if (it == objects.end()) {
        throw std::invalid_argument("there is no object " + object_id);
    }
    if (!std::holds_alternative<go::PointSetItem>(it->second.item)) {
        throw std::invalid_argument("only a point set takes points");
    }
    if (lats.size() != lons.size() || (!alts.empty() && alts.size() != lons.size())) {
        throw std::invalid_argument(
            "set_object_points needs a latitude (and an alt, if any) for each longitude");
    }
    std::vector<go::GeoPoint> given(lons.size());
    for (std::size_t i = 0; i < given.size(); ++i) {
        given[i] = {lons[i], lats[i], alts.empty() ? 0.0 : alts[i]};
        if (!std::isfinite(lons[i]) || !std::isfinite(given[i][2]) ||
            !(std::abs(lats[i]) <= 90.0)) {
            throw std::invalid_argument("a point set's points must be numbers, their latitudes "
                                        "-90 to 90");
        }
    }
    go::Item item = it->second.item;
    std::get<go::PointSetItem>(item).points = std::move(given);
    add_object(item, object_id);
}

void GlobeScene::set_grid_values(const std::string& object_id, std::span<const float> levels) {
    const auto it = objects.find(object_id);
    if (it == objects.end()) {
        throw std::invalid_argument("there is no object " + object_id);
    }
    auto* grid = std::get_if<go::GridItem>(&it->second.item);
    if (grid == nullptr) {
        throw std::invalid_argument("only a grid takes values");
    }
    if (static_cast<long long>(levels.size()) != static_cast<long long>(grid->rows) * grid->cols) {
        throw std::invalid_argument("a grid needs rows x cols levels");
    }
    grid->levels.assign(levels.begin(), levels.end());
    for (auto& [kind, part] : it->second.parts) {
        if (auto* cells = dynamic_cast<globe_grids::GridPart*>(part.get())) {
            cells->set_levels(levels);
        }
    }
    host.request_redraw();
}

void GlobeScene::move_object(const std::string& object_id, SceneObject& entry, go::Item item) {
    if (!entry.built || go::heights_all_zero(item) != go::heights_all_zero(entry.item)) {
        add_object(item, object_id); // on the ground now, or no longer: made again
        return;
    }
    const go::Placement now = *go::placement_of(item, &heights);
    const Motion motion = go::motion_between(*entry.built, now);
    entry.item = std::move(item);
    const bool terrain = heights.layer() != nullptr;
    bool footprint = false;
    for (auto& [kind, part] : entry.parts) {
        if (kind == &models) {
            static_cast<globe_models::ModelPart&>(*part).move_to(now.frame, now.height);
        } else if (part->set_id.second.rfind("footprint ", 0) == 0) {
            footprint = true; // made again below
        } else if (kind == &points) {
            // A label: its point where it is now (follow_ground places it from there)
            auto& label = static_cast<globe_points::PointSet&>(*part);
            const auto& at = std::get<go::LabelItem>(entry.item);
            label.lons.assign(1, at.lon);
            label.lats.assign(1, at.lat);
            label.heights.assign(1, now.height);
            if (label.ground && (terrain || label.on_terrain)) {
                // On the terrain: placed on it again at the next frame
                label.ground_signatures.assign(label.chunks.size(), ~std::uint64_t{0});
                label.set_motion(std::nullopt);
            } else {
                label.set_motion(motion);
            }
        } else {
            part->set_motion(motion);
        }
    }
    if (footprint) {
        std::vector<std::pair<gc::ChunkedSets*, std::shared_ptr<gc::ChunkedSet>>> kept;
        for (auto& [kind, part] : entry.parts) {
            if (part->set_id.second.rfind("footprint ", 0) == 0) {
                kind->remove(part->set_id);
            } else {
                kept.emplace_back(kind, part);
            }
        }
        entry.parts = std::move(kept);
        const auto& cone = std::get<go::ConeItem>(entry.item);
        for (go::Part& part : go::footprint_parts(cone, object_id, ground_floor, &heights)) {
            part.set->z = entry.z;
            part.set->owner = object_id;
            part.set->visible = entry.visible;
            part.set->highlighted = entry.highlighted;
            gc::ChunkedSets& kind = sets_of(part.kind);
            kind.add(part.set);
            entry.parts.emplace_back(&kind, part.set);
        }
    }
}

std::vector<std::string> GlobeScene::object_ids() const {
    return object_order;
}

void GlobeScene::remove_parts(SceneObject& entry) {
    for (auto& [kind, part] : entry.parts) {
        kind->remove(part->set_id);
    }
    entry.parts.clear();
}

// ----------------------------------------------------------------- editing: handles

void GlobeScene::set_handles(
    const std::vector<std::tuple<std::string, double, double, std::string>>& list) {
    editing.set_handles(list);
    // Copies: cancelling clears them.
    for (const std::string& handle_id : std::array<std::string, 2>{press_handle, drag_handle}) {
        if (!handle_id.empty() && !editing.find_handle(handle_id)) {
            cancel_handle_drag();
        }
    }
    host.request_redraw();
}

void GlobeScene::set_selected_handle(const std::string& handle_id) {
    editing.set_selected(handle_id);
    host.request_redraw();
}

void GlobeScene::set_fixed_handles(const std::vector<std::string>& handle_ids) {
    editing.set_fixed(handle_ids);
}

void GlobeScene::move_handle(const std::string& handle_id, double lon, double lat) {
    editing.move_handle(handle_id, lon, lat);
    host.request_redraw();
}

void GlobeScene::clear_handles() {
    cancel_handle_drag();
    editing.set_handles({});
    editing.set_guides({});
    host.request_redraw();
}

std::vector<std::string> GlobeScene::handle_ids() const {
    std::vector<std::string> ids;
    for (const ge::Handle& h : editing.handles) {
        ids.push_back(h.handle_id);
    }
    return ids;
}

bool GlobeScene::handle_drag_active() const {
    return !drag_handle.empty() || !press_handle.empty();
}

void GlobeScene::cancel_handle_drag() {
    press_handle.clear();
    drag_handle.clear();
    drag_refused = false;
}

void GlobeScene::set_handle_guides(std::vector<ge::Guide> guide_lines) {
    editing.set_guides(std::move(guide_lines));
    host.request_redraw();
}

// ----------------------------------------------------------------- editing: the ruler

void GlobeScene::set_ruler_enabled(bool on) {
    if (on == editing.ruler_on) {
        return;
    }
    editing.ruler_on = on;
    ruler_end = 0;
    ruler_dragging = false;
    if (!on) {
        clear_ruler();
    }
    update_pointer_shape(cursor_x, cursor_y);
    host.request_redraw();
    listener->ruler_enabled_changed(on);
}

bool GlobeScene::ruler_enabled() const {
    return editing.ruler_on;
}

void GlobeScene::set_ruler(double lon1, double lat1, double lon2, double lat2, bool measuring) {
    const int step = measuring ? ge::RULER_MEASURING : ge::RULER_PLACED;
    if (step == editing.ruler_step &&
        editing.ruler_points == std::array<double, 4>{lon1, lat1, lon2, lat2}) {
        return;
    }
    editing.set_ruler(step, lon1, lat1, lon2, lat2);
    host.request_redraw();
    listener->ruler_changed();
}

void GlobeScene::start_ruler(double lon, double lat) {
    set_ruler(lon, lat, lon, lat, true);
}

void GlobeScene::clear_ruler() {
    if (editing.ruler_step == ge::RULER_EMPTY) {
        return;
    }
    ruler_end = 0;
    ruler_dragging = false;
    editing.set_ruler(ge::RULER_EMPTY, 0.0, 0.0, 0.0, 0.0);
    host.request_redraw();
    listener->ruler_changed();
}

std::optional<ge::Ruler> GlobeScene::ruler() const {
    return editing.ruler();
}

bool GlobeScene::ruler_measuring() const {
    return editing.ruler_step == ge::RULER_MEASURING;
}

void GlobeScene::ruler_escape() {
    if (editing.ruler_step != ge::RULER_EMPTY) {
        clear_ruler();
    } else {
        set_ruler_enabled(false);
    }
}

// ----------------------------------------------------------------- the ground

std::optional<Vec3> GlobeScene::ground_under(const globe_camera::GlobeCamera& cam, double x,
                                             double y) const {
    if (heights.layer()) {
        const globe_camera::Ray ray = cam.pixel_ray(x, y);
        if (const std::optional<double> t = surface.ray_ground(ray.origin, ray.direction)) {
            return ray.origin + ray.direction * *t;
        }
    }
    return cam.ground_point(x, y);
}

std::vector<Vec3> GlobeScene::ground_points(std::span<const double> lons,
                                            std::span<const double> lats) const {
    std::vector<double> ground(lons.size(), 0.0);
    if (!heights.layer()) {
        return gm::geodetic_to_ecef(lons, lats, ground);
    }
    heights.ground_heights(lons, lats, ground);
    std::vector<Vec3> out = gm::geodetic_to_ecef(lons, lats, ground);
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (const auto g = surface.drawn_ground(lons[i], lats[i])) {
            out[i] = g->point;
        }
    }
    return out;
}

const gt::SurfaceTiles* GlobeScene::terrain_drawn() const {
    return heights.layer() ? &surface : nullptr;
}

std::optional<Vec3> GlobeScene::ground_point(const globe_camera::GlobeCamera& cam, double x,
                                             double y) {
    return ground_under(cam, x, y);
}

double GlobeScene::ground_height(double lon, double lat) {
    if (!heights.layer()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    double ground = heights.ground_height(lon, lat);
    if (const auto g = surface.drawn_ground(lon, lat)) {
        ground = std::max(ground, gm::point_to_geodetic(g->point).height);
    }
    return ground;
}

// ----------------------------------------------------------------- editing: the pointer

std::optional<std::array<double, 2>> GlobeScene::ground_lonlat(double x, double y) const {
    const std::optional<Vec3> point = ground_under(camera, x, y);
    if (!point) {
        return std::nullopt;
    }
    const gm::Geodetic g = gm::point_to_geodetic(*point);
    return std::array<double, 2>{g.lon, g.lat};
}

GlobeScene::ScreenPoints GlobeScene::screen_points(std::span<const double> lons,
                                                   std::span<const double> lats) const {
    const std::vector<Vec3> ecef = ground_points(lons, lats);
    const globe_picking::Projected p = globe_picking::project(camera, ecef);
    const std::vector<bool> behind = globe_picking::behind_the_earth(camera, ecef);
    ScreenPoints out{p.x, p.y, {}};
    for (std::size_t i = 0; i < ecef.size(); ++i) {
        out.seen.push_back(p.in_front[i] && !behind[i]);
    }
    return out;
}

std::string GlobeScene::handle_at(double x, double y) const {
    if (editing.handles.empty() || editing.ruler_on) {
        return "";
    }
    std::vector<double> lons;
    std::vector<double> lats;
    for (const ge::Handle& h : editing.handles) {
        lons.push_back(h.lon);
        lats.push_back(h.lat);
    }
    const ScreenPoints s = screen_points(lons, lats);
    const double reach = ge::HANDLE_SIZE * 0.5 + ge::HIT_TOLERANCE;
    std::string found;
    for (std::size_t k = 0; k < editing.handles.size(); ++k) {
        if (s.seen[k] && std::abs(s.x[k] - x) <= reach && std::abs(s.y[k] - y) <= reach) {
            found = editing.handles[k].handle_id;
            if (found == editing.selected) {
                return found;
            }
        }
    }
    return found;
}

int GlobeScene::ruler_end_at(double x, double y) const {
    if (editing.ruler_step != ge::RULER_PLACED) {
        return 0;
    }
    const auto& p = editing.ruler_points;
    const double lons[2] = {p[0], p[2]};
    const double lats[2] = {p[1], p[3]};
    const ScreenPoints s = screen_points(lons, lats);
    const double reach = ge::RULER_END_SIZE * 0.5 + ge::HIT_TOLERANCE;
    for (int end : {2, 1}) {
        const auto k = static_cast<std::size_t>(end - 1);
        if (s.seen[k] && std::abs(s.x[k] - x) <= reach && std::abs(s.y[k] - y) <= reach) {
            return end;
        }
    }
    return 0;
}

bool GlobeScene::editing_press(double x, double y) {
    press_x = x;
    press_y = y;
    if (editing.ruler_on) {
        const int end = ruler_end_at(x, y);
        if (end == 0) {
            return false;
        }
        const auto& p = editing.ruler_points;
        const double lon[1] = {p[static_cast<std::size_t>(2 * end - 2)]};
        const double lat[1] = {p[static_cast<std::size_t>(2 * end - 1)]};
        const ScreenPoints s = screen_points(lon, lat);
        grab_x = x - s.x[0];
        grab_y = y - s.y[0];
        ruler_end = end;
        ruler_dragging = false;
        return true;
    }
    const std::string handle_id = handle_at(x, y);
    if (handle_id.empty()) {
        return false;
    }
    const ge::Handle& handle = *editing.find_handle(handle_id);
    const double lon[1] = {handle.lon};
    const double lat[1] = {handle.lat};
    const ScreenPoints s = screen_points(lon, lat);
    grab_x = x - s.x[0];
    grab_y = y - s.y[0];
    drag_lon = handle.lon;
    drag_lat = handle.lat;
    press_handle = handle_id;
    drag_refused = false;
    return true;
}

bool GlobeScene::editing_move(double x, double y) {
    const double moved = std::abs(x - press_x) + std::abs(y - press_y);
    if (ruler_end > 0) {
        if (!ruler_dragging) {
            if (moved <= ge::CLICK_MAX_MOVE) {
                return true;
            }
            ruler_dragging = true;
        }
        drag_ruler_end_to(x, y);
        return true;
    }
    if (!drag_handle.empty()) {
        drag_handle_to(x, y);
        return true;
    }
    if (!press_handle.empty()) {
        if (moved > ge::CLICK_MAX_MOVE) {
            if (!editing.fixed.contains(press_handle)) {
                drag_handle = press_handle;
                press_handle.clear();
                drag_handle_to(x, y);
            } else if (!drag_refused) {
                drag_refused = true;
                listener->handle_drag_refused(press_handle);
            }
        }
        return true;
    }
    return false;
}

bool GlobeScene::editing_release(double x, double y) {
    if (ruler_end > 0) {
        if (ruler_dragging) {
            drag_ruler_end_to(x, y);
        } else { // a click on an end: measure again from there
            const auto& p = editing.ruler_points;
            const double lon = p[static_cast<std::size_t>(2 * ruler_end - 2)];
            const double lat = p[static_cast<std::size_t>(2 * ruler_end - 1)];
            set_ruler(lon, lat, lon, lat, true);
        }
        ruler_end = 0;
        ruler_dragging = false;
        update_pointer_shape(x, y);
        return true;
    }
    if (!drag_handle.empty()) {
        drag_handle_to(x, y);
        const std::string handle_id = drag_handle;
        drag_handle.clear();
        update_pointer_shape(x, y);
        listener->handle_released(handle_id, drag_lon, drag_lat);
        return true;
    }
    if (!press_handle.empty()) {
        const std::string handle_id = press_handle;
        const bool refused = drag_refused;
        press_handle.clear();
        drag_refused = false;
        if (!refused) {
            listener->handle_clicked(handle_id);
        }
        return true;
    }
    return false;
}

void GlobeScene::drag_handle_to(double x, double y) {
    const auto lonlat = ground_lonlat(x - grab_x, y - grab_y);
    if (!lonlat) {
        return;
    }
    drag_lon = (*lonlat)[0];
    drag_lat = (*lonlat)[1];
    editing.move_handle(drag_handle, drag_lon, drag_lat);
    host.request_redraw();
    listener->handle_dragged(drag_handle, drag_lon, drag_lat);
}

void GlobeScene::drag_ruler_end_to(double x, double y) {
    const auto lonlat = ground_lonlat(x - grab_x, y - grab_y);
    if (!lonlat) {
        return;
    }
    std::array<double, 4> p = editing.ruler_points;
    p[static_cast<std::size_t>(2 * ruler_end - 2)] = (*lonlat)[0];
    p[static_cast<std::size_t>(2 * ruler_end - 1)] = (*lonlat)[1];
    set_ruler(p[0], p[1], p[2], p[3]);
}

void GlobeScene::ruler_click(double x, double y) {
    const auto lonlat = ground_lonlat(x, y);
    if (!lonlat) {
        return;
    }
    const auto [lon, lat] = *lonlat;
    if (editing.ruler_step != ge::RULER_MEASURING) {
        set_ruler(lon, lat, lon, lat, true);
        return;
    }
    const auto p = editing.ruler_points;
    const double start_lon[1] = {p[0]};
    const double start_lat[1] = {p[1]};
    const ScreenPoints s = screen_points(start_lon, start_lat);
    if (s.seen[0] && std::abs(s.x[0] - x) + std::abs(s.y[0] - y) <= ge::CLICK_MAX_MOVE) {
        return; // a click on the start (a double click)
    }
    set_ruler(p[0], p[1], lon, lat);
}

void GlobeScene::ruler_hover(double x, double y) {
    if (editing.ruler_step != ge::RULER_MEASURING) {
        return;
    }
    if (const auto lonlat = ground_lonlat(x, y)) {
        const auto p = editing.ruler_points;
        set_ruler(p[0], p[1], (*lonlat)[0], (*lonlat)[1], true);
    }
}

void GlobeScene::update_pointer_shape(double x, double y) {
    std::string new_shape;
    if (!drag_handle.empty() || ruler_dragging) {
        new_shape = "move";
    } else if (editing.ruler_on) {
        new_shape = ruler_end_at(x, y) > 0 ? "move" : "cross";
    } else {
        const std::string handle_id = handle_at(x, y);
        if (!handle_id.empty()) {
            new_shape = editing.fixed.contains(handle_id) ? "point" : "move";
        }
    }
    if (new_shape != shape) {
        shape = new_shape;
        listener->pointer_shape(shape);
    }
}

void GlobeScene::update_floor() {
    double wanted = 0.0;
    if (heights.layer()) {
        wanted = std::min(globe_terrain::GEOID_LOWEST - 10.0,
                          std::floor((heights.min_height() - 10.0) / 100.0) * 100.0);
        if (ground_floor < 0.0) {
            wanted = std::min(wanted, ground_floor);
        }
    }
    if (wanted == ground_floor) {
        return;
    }
    ground_floor = wanted;
    const std::vector<std::string> order = object_order;
    for (const std::string& object_id : order) {
        const auto it = objects.find(object_id);
        if (it != objects.end() && go::reaches_floor(it->second.item)) {
            const go::Item item = it->second.item;
            add_object(item, object_id);
        }
    }
}

bool GlobeScene::update_object_heights() {
    const int generation = heights.generation();
    const int revision = heights.revision();
    const bool new_generation = generation != objects_generation;
    if (!new_generation && revision == objects_revision) {
        return false;
    }
    // Exaggerated, heights above the ellipsoid move with sea level too
    const bool exaggerated = heights.exaggeration() != 1.0;
    std::vector<std::string> due;
    for (const std::string& object_id : object_order) {
        const SceneObject& entry = objects.at(object_id);
        if (entry.follows_ground || (new_generation && (entry.follows_sea || exaggerated))) {
            due.push_back(object_id);
        }
    }
    if (new_generation && exaggerated) {
        raise_sets();
    }
    const double now = host.now();
    if (!due.empty() && !new_generation && now - objects_placed_at < OBJECTS_FOLLOW_SECONDS) {
        host.request_redraw_after(OBJECTS_FOLLOW_SECONDS - (now - objects_placed_at));
        return true;
    }
    objects_generation = generation;
    objects_revision = revision;
    if (due.empty()) {
        return false;
    }
    objects_placed_at = now;
    for (const std::string& object_id : due) {
        const go::Item item = objects.at(object_id).item;
        add_object(item, object_id);
    }
    return false;
}

void GlobeScene::raise_sets() {
    const auto line_sets = raised_lines;
    for (const auto& [set_id, l] : line_sets) {
        set_lines(set_id, l.lons, l.lats, l.starts, l.colour, l.width, l.dash, l.gap, l.height,
                  l.densify_step);
    }
    const auto point_sets = raised_points;
    for (const auto& [set_id, p] : point_sets) {
        set_points(set_id, p.lons, p.lats, p.heights, p.colour, p.size, p.outline_colour,
                   p.outline_width);
    }
}

void GlobeScene::update_editing() {
    if (!editing.dirty) {
        return;
    }
    for (const auto& [kind, set_id] : editing.drawn) {
        sets_of(kind).remove(set_id);
    }
    std::vector<std::pair<go::PartKind, gc::SetId>> drawn;
    for (go::Part& part : editing.build()) {
        sets_of(part.kind).add(part.set);
        drawn.emplace_back(part.kind, part.set->set_id);
    }
    editing.drawn = std::move(drawn);
    editing.dirty = false;
}

void GlobeScene::set_download_enabled(bool on) {
    surface.download_enabled = on;
    heights.set_download(on);
    host.request_redraw();
}

// ----------------------------------------------------------------- overlays

void GlobeScene::set_overlay(const std::string& name, int width, int height,
                             std::span<const std::uint8_t> rgba, const std::string& corner,
                             double margin) {
    if (std::none_of(std::begin(OVERLAY_CORNERS), std::end(OVERLAY_CORNERS),
                     [&](const char* c) { return corner == c; })) {
        throw std::invalid_argument(
            "corner must be one of top-left, top-right, bottom-left, bottom-right");
    }
    const auto old = overlays.find(name);
    if (old != overlays.end()) {
        if (atlas.replace(old->second.key, width, height, rgba)) {
            // The same size: written into its place
            old->second.corner = corner;
            old->second.margin = margin;
            host.request_redraw();
            return;
        }
        atlas.release(old->second.key);
    }
    overlay_serial += 1;
    const globe_atlas::AtlasKey key = globe_atlas::given_key("overlay", name, overlay_serial);
    atlas.give(key, width, height, rgba);
    const long long order = old != overlays.end() ? old->second.order : overlay_serial;
    overlays[name] = Overlay{key, corner, margin, order};
    host.request_redraw();
}

void GlobeScene::remove_overlay(const std::string& name) {
    const auto old = overlays.find(name);
    if (old != overlays.end()) {
        atlas.release(old->second.key);
        overlays.erase(old);
        host.request_redraw();
    }
}

std::pair<std::vector<gd::DrawCommand>, std::vector<gd::Row>>
GlobeScene::overlay_draws(double device_width, double device_height) const {
    std::vector<gd::DrawCommand> draws;
    std::vector<gd::Row> rows;
    const double ratio = camera.pixel_ratio;
    std::map<std::string, double> used;
    std::vector<const Overlay*> order;
    for (const auto& [name, overlay] : overlays) {
        order.push_back(&overlay);
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const Overlay* a, const Overlay* b) { return a->order < b->order; });
    for (const Overlay* overlay : order) {
        const std::shared_ptr<globe_atlas::AtlasImage> image = atlas.find(overlay->key);
        if (!image || image->state != globe_atlas::STATE_READY || image->page < 0) {
            continue;
        }
        const double margin = overlay->margin * ratio;
        const auto it = used.find(overlay->corner);
        const double offset = it != used.end() ? it->second : margin;
        const double w = image->width;
        const double h = image->height;
        const double x = ends_with(overlay->corner, "left") ? margin : device_width - margin - w;
        const double y = starts_with(overlay->corner, "top") ? offset : device_height - offset - h;
        used[overlay->corner] = offset + h + margin;
        gd::Row row{};
        row[0] = x;
        row[1] = y;
        row[2] = w;
        row[3] = h;
        const std::array<double, 4> uv = atlas.uv_rect(*image);
        for (int k = 0; k < 4; ++k) {
            row[static_cast<std::size_t>(4 + k)] = uv[static_cast<std::size_t>(k)];
        }
        draws.push_back({gd::PIPELINE_OVERLAY, 0, 0, 0, atlas.texture_of(*image), 0, 0});
        rows.push_back(row);
    }
    return {draws, rows};
}

void GlobeScene::resize(double width, double height, double pixel_ratio) {
    camera.set_viewport(width, height, pixel_ratio);
    atlas.set_pixel_ratio(pixel_ratio);
    host.request_redraw();
}

void GlobeScene::prepare_atmosphere(gd::RenderDevice& device) {
    if (atmosphere_texture != 0 || !device.capabilities().float_textures) {
        return;
    }
    if (!atmosphere->asked) {
        atmosphere->asked = true;
        // About a tenth of a second: on a worker where the Host has one. Until then the lit
        // look is drawn without them. The scene may be gone when they are done.
        auto computed = std::make_shared<std::shared_ptr<const globe_atmosphere::Tables>>();
        const std::weak_ptr<AtmosphereTables> waiting = atmosphere;
        gd::Host* to_redraw = &host;
        host.work([computed] { *computed = globe_atmosphere::earth_tables(); },
                  [computed, waiting, to_redraw] {
                      if (const std::shared_ptr<AtmosphereTables> a = waiting.lock()) {
                          a->tables = *computed;
                          to_redraw->request_redraw();
                      }
                  });
    }
    if (atmosphere->tables) { // (a Host without a worker has them at once)
        atmosphere_texture = device.create_float_texture(globe_atmosphere::TABLES_WIDTH,
                                                         globe_atmosphere::TABLES_HEIGHT,
                                                         atmosphere->tables->rgba);
    }
}

void GlobeScene::gpu_lost() {
    star_buffer = 0;
    star_corner_buffer = 0;
    retired_star_buffers.clear();
    atmosphere_texture = 0;
    shadow_map = 0;
    shadow_signature = 0;
    camera_depth.clear();
    range_target = 0;
    grids3d.gpu_lost();
    surface.gpu_lost();
    lines.gpu_lost();
    points.gpu_lost();
    meshes.gpu_lost();
    images.gpu_lost();
    models.gpu_lost();
    atlas.gpu_lost();
}

// ----------------------------------------------------------------- input from the shell

bool GlobeScene::pointer_press(double x, double y, int button, int modifiers) {
    if (button == globe_camera::BUTTON_LEFT && editing_press(x, y)) {
        return true;
    }
    controller.press(x, y, button, modifiers, host.now());
    host.request_redraw();
    return false;
}

void GlobeScene::pointer_move(double x, double y) {
    cursor_x = x;
    cursor_y = y;
    cursor_inside = true;
    if (editing_move(x, y)) {
        update_cursor();
        return;
    }
    if (controller.move(x, y, host.now())) {
        host.request_redraw();
    }
    update_cursor();
    if (!controller.is_dragging()) {
        update_hover(x, y);
        if (editing.ruler_on) {
            ruler_hover(x, y);
        }
        update_pointer_shape(x, y);
    }
}

void GlobeScene::pointer_release(double x, double y, int button, int) {
    if (button == globe_camera::BUTTON_LEFT && editing_release(x, y)) {
        return;
    }
    controller.release(x, y, button, host.now());
    host.request_redraw();
}

void GlobeScene::pointer_double_click(double x, double y, int button, int modifiers) {
    // On a handle, and in ruler mode, a second press (as on the 2D map)
    if (button == globe_camera::BUTTON_LEFT && (editing.ruler_on || !handle_at(x, y).empty())) {
        pointer_press(x, y, button, modifiers);
        return;
    }
    double_click_modifiers = modifiers;
    controller.double_click(x, y, button, host.now());
    host.request_redraw();
}

void GlobeScene::pointer_leave() {
    cursor_inside = false;
    listener->cursor_changed();
    set_hovered("", -1);
}

namespace {

// A finger wavers: this far (pixels) it is still a tap. Two taps this near, in pixels and
// seconds, are a double click.
constexpr double TAP_WAVER = 8.0;
constexpr double TAPS_APART = 30.0;
constexpr double TAPS_SECONDS = 0.35;

const globe_camera::TouchPoint* finger_of(std::span<const globe_camera::TouchPoint> fingers,
                                          long long id) {
    const auto it = std::find_if(fingers.begin(), fingers.end(),
                                 [id](const auto& finger) { return finger.id == id; });
    return it != fingers.end() ? &*it : nullptr;
}

} // namespace

void GlobeScene::touch(std::span<const globe_camera::TouchPoint> fingers,
                       std::optional<double> when) {
    using Doing = Touch::Doing;
    constexpr int LEFT = globe_camera::BUTTON_LEFT;
    globe_camera::TouchPoint& first = touching.fingers[0];
    globe_camera::TouchPoint& second = touching.fingers[1];
    if (touching.doing == Doing::editing || touching.doing == Doing::one) {
        const globe_camera::TouchPoint* finger = finger_of(fingers, first.id);
        const bool other_joins = touching.doing == Doing::one && fingers.size() > 1;
        if (finger && !other_joins) {
            if (!touching.moved && std::hypot(finger->x - touching.start_x,
                                              finger->y - touching.start_y) <= TAP_WAVER) {
                return;
            }
            touching.moved = true;
            first = *finger;
            pointer_move(first.x, first.y);
            return;
        }
        if (!finger) {
            // Lifted, where it was last (a tap: where it came down)
            pointer_release(first.x, first.y, LEFT, 0);
            if (touching.doing == Doing::one && !touching.moved) {
                touching.tap_time = when.value_or(host.now());
                touching.tap_x = first.x;
                touching.tap_y = first.y;
            }
            touching.doing = Doing::over;
        }
    }
    if (fingers.empty()) {
        if (touching.doing == Doing::two) {
            controller.end_drag();
        }
        touching.doing = Doing::nothing;
        pointer_leave(); // no cursor stays behind
        return;
    }
    if (touching.doing == Doing::editing) {
        return; // the others wait for the one with the handle
    }
    if (fingers.size() > 1) {
        const globe_camera::TouchPoint* a = finger_of(fingers, first.id);
        const globe_camera::TouchPoint* b = finger_of(fingers, second.id);
        if (touching.doing == Doing::two && a && b) {
            first = *a;
            second = *b;
            if (controller.move_two_fingers(first, second)) {
                host.request_redraw();
            }
            return;
        }
        first = fingers[0];
        second = fingers[1];
        touching.doing = Doing::two;
        controller.begin_two_fingers(first, second);
        return;
    }
    // One finger: the first to come down, or the one that is left
    const bool left_over = touching.doing != Doing::nothing;
    first = fingers[0];
    touching.start_x = first.x;
    touching.start_y = first.y;
    touching.moved = left_over;
    touching.doing = Doing::one;
    if (left_over) {
        controller.end_drag();
        controller.press(first.x, first.y, LEFT, 0, host.now());
        controller.moved = true; // no click when it is lifted
    } else if (when.value_or(host.now()) - touching.tap_time < TAPS_SECONDS &&
               std::hypot(first.x - touching.tap_x, first.y - touching.tap_y) < TAPS_APART) {
        touching.tap_time = -1e9;
        touching.moved = true; // this one is no first tap
        pointer_double_click(first.x, first.y, LEFT, 0);
        if (handle_drag_active() || ruler_end > 0) { // on a handle: a second press
            touching.doing = Doing::editing;
            touching.moved = false;
        }
    } else if (pointer_press(first.x, first.y, LEFT, 0)) {
        touching.doing = Doing::editing;
    }
}

void GlobeScene::touch_cancel() {
    if (touching.doing == Touch::Doing::editing) {
        cancel_handle_drag();
        ruler_end = 0;
        ruler_dragging = false;
    }
    controller.end_drag();
    touching.doing = Touch::Doing::nothing;
    pointer_leave();
}

// ----------------------------------------------------------------- picking

std::pair<std::string, long long> GlobeScene::object_at(double x, double y) const {
    const auto found = globe_picking::pick(camera, points, lines, meshes, x, y, terrain_drawn(),
                                           &images, &models, &grids3d);
    if (!found) {
        return {"", -1};
    }
    return {found->object_id, found->index};
}

void GlobeScene::update_hover(double x, double y) {
    const auto [object_id, index] = object_at(x, y);
    set_hovered(object_id, index);
}

void GlobeScene::set_hovered(const std::string& object_id, long long index) {
    if (std::make_pair(object_id, index) != hovered) {
        hovered = {object_id, index};
        listener->object_hovered(object_id, index);
    }
}

void GlobeScene::wheel(double x, double y, double delta, int modifiers) {
    controller.wheel(x, y, delta, modifiers, host.now());
    host.request_redraw();
}

bool GlobeScene::key(const std::string& name, int modifiers) {
    if (name == "L") {
        set_lighting(!light.lit);
        return true;
    }
    if (name == "T") {
        show_tile_edges = !show_tile_edges;
        host.request_redraw();
        return true;
    }
    const bool used = controller.key(name, modifiers, host.now());
    if (used) {
        host.request_redraw();
    }
    return used;
}

// ----------------------------------------------------------------- view

void GlobeScene::set_sky(bool on, const std::optional<std::string>& zenith,
                         const std::optional<std::string>& horizon,
                         std::optional<double> height_scale) {
    if (height_scale) {
        if (!(0.0 < *height_scale && *height_scale <= MAX_SKY_HEIGHT_SCALE)) {
            throw std::invalid_argument("height_scale must be above 0 and at most 50");
        }
        sky_height_scale = *height_scale;
    }
    sky_on = on;
    if (zenith) {
        if (const auto rgba = gt::parse_colour(*zenith)) {
            sky_zenith = *rgba;
        }
    }
    if (horizon) {
        if (const auto rgba = gt::parse_colour(*horizon)) {
            sky_horizon = *rgba;
        }
    }
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_lighting(bool on) {
    light.lit = on;
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_shadows(bool on) {
    light.shadows = on;
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_shadow_distance(double metres) {
    if (!(metres >= 0.0) || !std::isfinite(metres)) {
        throw std::invalid_argument("the shadow distance must be 0 (automatic) or more");
    }
    light.shadow_distance = metres;
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_vertical_exaggeration(double factor) {
    if (factor == heights.exaggeration()) {
        return;
    }
    heights.set_exaggeration(factor); // throws for 0 or less: nothing changes then
    // The terrain's meshes are made again (a new generation); every object above the ground
    // and every set above the ellipsoid now, as the handles and the ruler on the ground
    const std::vector<std::string> order = object_order;
    for (const std::string& object_id : order) {
        const go::Item item = objects.at(object_id).item;
        add_object(item, object_id);
    }
    raise_sets();
    objects_generation = heights.generation();
    objects_revision = heights.revision();
    editing.dirty = true;
    controller.keep_above_ground(); // the cursor's height is true: it stays as it was
    host.request_redraw();
    listener->view_changed();
}

double GlobeScene::vertical_exaggeration() const {
    return heights.exaggeration();
}

void GlobeScene::set_field_of_view(double degrees) {
    if (!(degrees >= globe_camera::MIN_FIELD_OF_VIEW &&
          degrees <= globe_camera::MAX_FIELD_OF_VIEW)) {
        throw std::invalid_argument("the field of view must be from 0.01 to 120 degrees");
    }
    if (degrees == camera.fov_y) {
        return;
    }
    camera.fov_y = degrees; // read by every frame, pick and drag from now on
    host.request_redraw();
    listener->view_changed();
}

double GlobeScene::field_of_view() const {
    return camera.fov_y;
}

void GlobeScene::set_camera_pose(Vec3 eye, Vec3 forward, Vec3 up) {
    const auto finite = [](Vec3 v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };
    if (!finite(eye) || !finite(forward) || !finite(up)) {
        throw std::invalid_argument("a camera pose's values must be numbers");
    }
    const double length = norm(forward);
    if (!(length > 0.0)) {
        throw std::invalid_argument("a camera pose's forward must have a length");
    }
    const Vec3 f = forward / length;
    const Vec3 square = up - f * dot(f, up);
    const double up_length = norm(square);
    if (!(up_length > 1e-9 * norm(up))) {
        throw std::invalid_argument("a camera pose's up must not lie along its forward");
    }
    controller.stop_animations();
    stop_following();
    controller.mode = globe_camera::MODE_NONE; // a drag ends
    camera.set_pose_with_roll(eye, f, square / up_length);
    controller.placed = true;
    update_cursor();
    host.request_redraw();
    listener->view_changed();
}

globe_camera::Pose GlobeScene::camera_pose() const {
    return camera.pose();
}

void GlobeScene::set_camera_input(bool on) {
    controller.input_enabled = on;
    if (!on) {
        // The user's own motion ends: a drag, inertia, the wheel's zoom (a flight or the
        // following the application started goes on)
        controller.mode = globe_camera::MODE_NONE;
        controller.inertia_axis.reset();
        controller.wheel_remaining = 0.0;
    }
}

bool GlobeScene::camera_input() const {
    return controller.input_enabled;
}

void GlobeScene::set_max_distance(double metres) {
    if (!(metres >= globe_camera::MIN_MAX_DISTANCE && metres <= globe_camera::MAX_DISTANCE)) {
        throw std::invalid_argument("the largest distance must be from 2 Earth radii to 1e10 m");
    }
    camera.max_distance = metres;
}

double GlobeScene::max_distance() const {
    return camera.max_distance;
}

void GlobeScene::set_star_rotation(std::optional<Mat3> j2000_to_ecef) {
    if (j2000_to_ecef && !is_rotation(*j2000_to_ecef)) {
        throw std::invalid_argument("the stars' rotation must be a rotation matrix");
    }
    star_rotation_ = j2000_to_ecef;
    host.request_redraw();
}

void GlobeScene::set_night_brightness(double brightness) {
    if (!globe_light::valid_fraction(brightness)) {
        throw std::invalid_argument("the night's brightness must be from 0 to 1");
    }
    light.night_brightness = brightness;
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_sun_follows_camera(bool on) {
    light.sun_follows_camera = on;
    host.request_redraw();
    listener->view_changed();
}

Vec3 GlobeScene::sun_direction() const {
    if (!light.sun_follows_camera) {
        return globe_light::sun_direction_ecef(view_time());
    }
    const std::optional<Vec3> centre =
        ground_under(camera, camera.view_width * 0.5, camera.view_height * 0.5);
    const Vec3 place = centre ? *centre : gm::geodetic_point(camera.lon, camera.lat, 0.0);
    return globe_light::sun_following_view(camera.view_rotation(), place);
}

void GlobeScene::set_stars(bool on, std::optional<double> brightness) {
    if (brightness) {
        if (!(0.0 <= *brightness && *brightness <= MAX_STAR_BRIGHTNESS)) {
            throw std::invalid_argument("brightness must be from 0 to 100");
        }
        star_brightness = *brightness;
    }
    stars_on = on;
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::set_star_catalogue(const globe_stars::Catalogue& catalogue) {
    star_data = globe_stars::star_instances(catalogue);
    star_count = static_cast<int>(catalogue.stars.size());
    if (star_buffer != 0) {
        retired_star_buffers.push_back(star_buffer);
        star_buffer = 0;
    }
    host.request_redraw();
}

void GlobeScene::set_time(std::optional<double> unix_seconds) {
    if (unix_seconds && !std::isfinite(*unix_seconds)) {
        throw std::invalid_argument("the time must be a finite number of seconds");
    }
    light.time_override = unix_seconds;
    host.request_redraw();
    listener->view_changed();
}

std::optional<double> GlobeScene::time() const {
    return light.time_override;
}

double GlobeScene::view_time() const {
    return light.time_override ? *light.time_override : host.wall_time();
}

gd::Row GlobeScene::star_row(const gd::DepthSlice& slice) const {
    // to_ecef and the projection, column-major; then brightness and the sky on.
    const Mat3 to_ecef = star_rotation_ ? *star_rotation_ : globe_stars::j2000_to_ecef(view_time());
    gd::Row row{};
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            row[static_cast<std::size_t>(c * 4 + r)] = to_ecef.m[r][c];
        }
    }
    row[15] = 1.0;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            row[static_cast<std::size_t>(16 + c * 4 + r)] = slice.projection.m[r][c];
        }
    }
    row[32] = star_brightness;
    row[33] = sky_on ? 1.0 : 0.0;
    return row;
}

void GlobeScene::fly_to(double lon, double lat, double range_m, double heading, double tilt,
                        double duration) {
    const globe_camera::LookAt end = {
        gm::wrap_lon(lon), lat,  heights.ground_height(lon, lat),
        heading,           tilt, std::max(range_m, camera.min_height * 2.0)};
    controller.fly_to_look_at(end, host.now(), duration);
    host.request_redraw();
}

void GlobeScene::centre_on(double lon, double lat) {
    const globe_camera::LookAt start = controller.current_look_at();
    fly_to(lon, lat, start.range_m, start.heading, start.tilt, -1.0);
}

void GlobeScene::zoom_to_bbox(double west, double south, double east, double north) {
    if (east < west) {
        east += 360.0;
    }
    const double lon = gm::wrap_lon((west + east) * 0.5);
    const double lat = (south + north) * 0.5;
    const double width_m = py::radians(east - west) * gm::WGS84_A * std::cos(py::radians(lat));
    const double height_m = py::radians(north - south) * gm::WGS84_A;
    const double th = camera.tan_half_fov();
    double range_m = std::max(height_m * 0.5 / th, width_m * 0.5 / (th * camera.aspect())) * 1.15;
    range_m = std::min(std::max(range_m, 50.0), 3.0 * gm::WGS84_A);
    fly_to(lon, lat, range_m, 0.0, 0.0, -1.0);
}

void GlobeScene::follow_object(const std::string& object_id, std::optional<double> range_m,
                               std::optional<double> heading, std::optional<double> tilt, bool turn,
                               double duration) {
    const auto it = objects.find(object_id);
    if (it == objects.end()) {
        throw std::invalid_argument("there is no object " + object_id);
    }
    const std::optional<globe_camera::FollowTarget> target = follow_target(it->second.item);
    if (!target) {
        throw std::invalid_argument("only an object with a pose can be followed: a model, a "
                                    "sphere, a cone or a label");
    }
    if (range_m && !(*range_m > 0.0 && std::isfinite(*range_m))) {
        throw std::invalid_argument("the range must be a number above 0");
    }
    if (heading && !std::isfinite(*heading)) {
        throw std::invalid_argument("the heading must be a number");
    }
    if (tilt && !(*tilt >= 0.0 && *tilt <= 175.0)) {
        throw std::invalid_argument("the tilt must be from 0 to 175");
    }
    followed = object_id;
    controller.start_following(*target, heading, tilt, range_m, turn, host.now(), duration);
    host.request_redraw();
}

void GlobeScene::stop_following() {
    controller.stop_following();
    followed.clear();
}

std::string GlobeScene::followed_object() const {
    return controller.follow ? followed : std::string();
}

std::optional<globe_camera::FollowTarget> GlobeScene::follow_target(const go::Item& item) {
    const std::optional<go::Placement> at = go::placement_of(item, &heights);
    if (!at) {
        return std::nullopt;
    }
    const gm::Geodetic g = gm::point_to_geodetic(at->frame.origin);
    globe_camera::FollowTarget target{gm::wrap_lon(g.lon), g.lat, at->height, 0.0};
    if (const auto* model = std::get_if<go::ModelItem>(&item)) {
        target.heading = model->heading;
    } else if (const auto* sphere = std::get_if<go::SphereItem>(&item)) {
        target.heading = sphere->heading;
    } else if (const auto* cone = std::get_if<go::ConeItem>(&item)) {
        target.heading = cone->azimuth;
    } else if (go::heights_all_zero(item)) {
        target.height = controller.ground_height(target.lon, target.lat); // drawn on it
    }
    return target;
}

SavedView GlobeScene::view_state() const {
    return {camera.state(), light.lit};
}

void GlobeScene::apply_view_state(const ViewState& state) {
    controller.stop_animations();
    stop_following();
    globe_camera::CameraState s = camera.state();
    s.lon = state.lon.value_or(camera.lon);
    s.lat = state.lat.value_or(camera.lat);
    s.height = state.height.value_or(camera.height);
    s.heading = state.heading.value_or(camera.heading);
    s.tilt = state.tilt.value_or(camera.tilt);
    s.roll = state.roll.value_or(0.0); // a view is level unless it says otherwise
    camera.apply_state(s);
    controller.placed = false;
    if (state.lit) {
        light.lit = *state.lit;
    }
    host.request_redraw();
    listener->view_changed();
}

bool GlobeScene::is_loading() const {
    return !surface.is_idle() || images.loading() || models.loading();
}

// ----------------------------------------------------------------- CameraListener

void GlobeScene::camera_changed() {
    host.request_redraw();
    listener->view_changed();
}

void GlobeScene::context_menu(double x, double y) {
    const auto found = globe_picking::pick(camera, points, lines, meshes, x, y, terrain_drawn(),
                                           &images, &models, &grids3d);
    const std::string object_id = found ? found->object_id : "";
    std::optional<Vec3> point = ground_under(camera, x, y);
    if (!point && found) {
        point = found->point; // an object against the sky
    }
    if (!point) {
        listener->context_menu_requested(x, y, 0.0, 0.0, false, object_id);
        return;
    }
    const gm::Geodetic g = gm::point_to_geodetic(*point);
    listener->context_menu_requested(x, y, g.lon, g.lat, true, object_id);
}

void GlobeScene::clicked(double x, double y) {
    if (editing.ruler_on) { // measures instead of clicking objects
        ruler_click(x, y);
        return;
    }
    const auto found = globe_picking::pick(camera, points, lines, meshes, x, y, terrain_drawn(),
                                           &images, &models, &grids3d);
    if (found) {
        const gm::Geodetic g = gm::point_to_geodetic(found->point);
        listener->object_clicked(found->object_id, found->index, g.lon, g.lat);
        return;
    }
    const std::optional<Vec3> point = ground_under(camera, x, y);
    double lon = std::numeric_limits<double>::quiet_NaN();
    double lat = lon;
    if (point) {
        const gm::Geodetic g = gm::point_to_geodetic(*point);
        lon = g.lon;
        lat = g.lat;
    }
    listener->empty_clicked(lon, lat);
}

void GlobeScene::double_clicked(double x, double y) {
    const std::optional<Vec3> point = ground_under(camera, x, y);
    if (point) {
        const auto found = globe_picking::pick(camera, points, lines, meshes, x, y, terrain_drawn(),
                                               &images, &models, &grids3d);
        const std::string object_id = found ? found->object_id : "";
        const gm::Geodetic g = gm::point_to_geodetic(*point);
        listener->double_clicked(object_id, g.lon, g.lat, double_click_modifiers);
    }
}

// ----------------------------------------------------------------- HostListener

void GlobeScene::image_ready(gd::RequestId request_id, int width, int height,
                             std::span<const std::uint8_t> rgba) {
    if (images.owns(request_id)) {
        if (images.image_ready(request_id, width, height, rgba)) {
            host.request_redraw();
        }
    } else if (models.owns(request_id)) {
        if (models.image_ready(request_id, width, height, rgba)) {
            host.request_redraw();
        }
    } else if (atlas.owns(request_id)) {
        if (atlas.image_ready(request_id, width, height, rgba)) {
            host.request_redraw();
        }
    } else if (surface.image_ready(request_id, width, height, rgba)) {
        host.request_redraw();
    }
}

void GlobeScene::image_failed(gd::RequestId request_id, bool missing, double retry_after) {
    if (images.owns(request_id)) {
        if (images.image_failed(request_id)) {
            host.request_redraw();
        }
    } else if (models.owns(request_id)) {
        if (models.image_failed(request_id)) {
            host.request_redraw();
        }
    } else if (atlas.owns(request_id)) {
        if (atlas.image_failed(request_id)) {
            host.request_redraw();
        }
    } else {
        // Held here: image_failed forgets the request.
        const auto found = surface.requests.find(request_id);
        const std::shared_ptr<gt::ImageryTile> imagery =
            found == surface.requests.end() ? nullptr : found->second;
        if (surface.image_failed(request_id, missing, retry_after, host.now())) {
            host.request_redraw();
            // A tile that waits is tried again only in a frame after its retry_at, and a
            // still view draws none: ask for one then.
            if (imagery && imagery->state == gt::STATE_WAITING) {
                host.request_redraw_after(std::max(0.0, imagery->retry_at - host.now()));
            }
        }
    }
}

void GlobeScene::tile_missing(gd::RequestId request_id) {
    if (surface.tile_missing(request_id)) {
        host.request_redraw();
    }
}

// ----------------------------------------------------------------- frames

void GlobeScene::update_cursor() {
    if (!cursor_inside) {
        return;
    }
    const std::optional<Vec3> point = ground_under(camera, cursor_x, cursor_y);
    cursor_on_ground = point.has_value();
    cursor_height = std::numeric_limits<double>::quiet_NaN();
    if (point) {
        const gm::Geodetic g = gm::point_to_geodetic(*point);
        cursor_lon = g.lon;
        cursor_lat = g.lat;
        if (heights.layer()) {
            const double lon[1] = {g.lon};
            const double lat[1] = {g.lat};
            double sea[1] = {0.0};
            heights.sea_level(lon, lat, sea);
            cursor_height = (g.height - sea[0]) / heights.exaggeration(); // true, not drawn
        }
    }
    listener->cursor_changed();
}

std::vector<float> GlobeScene::frame_uniforms(double device_width, double device_height,
                                              const gd::DeviceCapabilities& caps) const {
    std::vector<float> params(gd::FRAME_UNIFORM_FLOATS, 0.0f);
    auto set = [&](int i, double v) {
        params[static_cast<std::size_t>(i)] = static_cast<float>(v);
    };
    set(0, device_width);
    set(1, device_height);
    set(2, camera.pixel_ratio);
    set(3, host.now() - start_time);
    const Vec3 sun = sun_direction();
    set(4, sun.x);
    set(5, sun.y);
    set(6, sun.z);
    set(8, light.lit ? 1.0 : 0.0);
    set(9, light.night_brightness);
    set(12, show_tile_edges ? 1.0 : 0.0);
    const Mat4 view = gm::view_matrix_4(camera.view_rotation());
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            set(16 + c * 4 + r, view.m[r][c]); // .T flattened: column-major
        }
    }
    const Vec3 eye = camera.eye();
    for (int k = 0; k < 3; ++k) {
        const float high = static_cast<float>(eye[k]);
        params[static_cast<std::size_t>(32 + k)] = high;
        set(36 + k, eye[k] - static_cast<double>(high));
    }
    set(35, camera.height);
    const double th = camera.tan_half_fov();
    set(40, th * camera.aspect());
    set(41, th);
    set(42, caps.clip_correction.m[1][1] > 0.0 ? 1.0 : -1.0);
    for (int k = 0; k < 4; ++k) {
        set(44 + k, sky_zenith[static_cast<std::size_t>(k)]);
        set(48 + k, sky_horizon[static_cast<std::size_t>(k)]);
        set(52 + k, space_colour[static_cast<std::size_t>(k)]);
    }
    set(56, SKY_GLOW_HEIGHT * sky_height_scale);
    set(57, SKY_SCALE_HEIGHT * sky_height_scale);
    if (light.lit) {
        // The air's tables (atmosphere.glsl), once they are bound, and its height scale
        set(10, atmosphere_texture != 0 ? 1.0 : 0.0);
        set(58, sky_height_scale);
    }
    return params;
}

void GlobeScene::set_depth_slicing(int mode, double max_ratio) {
    depth_mode = mode;
    max_depth_ratio = std::max(max_ratio, 2.0);
    host.request_redraw();
}

void GlobeScene::set_range_image(bool on) {
    range_image = on;
    host.request_redraw();
}

std::vector<gd::DepthSlice> GlobeScene::make_slices(const gd::DeviceCapabilities& caps,
                                                    double near_plane, double ground_near,
                                                    double far_plane) const {
    const std::vector<gdepth::SliceBounds> bounds =
        gdepth::plan_slices(near_plane, ground_near, far_plane, max_depth_ratio, depth_mode);
    std::vector<gd::DepthSlice> slices;
    for (std::size_t k = 0; k < bounds.size(); ++k) {
        const gdepth::SliceBounds& b = bounds[k];
        const Mat4 projection =
            caps.clip_correction * camera.projection_gl(b.near_plane, b.far_plane);
        const int count = static_cast<int>(bounds.size());
        const std::array<double, 2> depth_range =
            gdepth::slice_depth_range(depth_mode, static_cast<int>(k), count);
        const bool clear_depth = depth_mode != gdepth::DEPTH_RANGE && k > 0;
        slices.emplace_back(b.near_plane, b.far_plane, b.cut_near, b.cut_far, projection,
                            depth_range, clear_depth);
    }
    return slices;
}

gd::Frame GlobeScene::render(gd::RenderDevice& device) {
    const double start = host.now();
    frame_no += 1;
    surface.release_retired(device);
    if (controller.follow) {
        // The followed object as it is now (made again without a pose: no longer followed)
        const auto it = objects.find(followed);
        const std::optional<globe_camera::FollowTarget> target =
            it != objects.end() ? follow_target(it->second.item) : std::nullopt;
        if (target) {
            controller.follow->target = *target;
        } else {
            stop_following();
        }
    }
    if (controller.tick(start)) {
        update_cursor();
        listener->view_changed();
    } else if (controller.keep_above_ground()) {
        // Higher ground came under a still camera
        update_cursor();
        listener->view_changed();
    }
    update_editing();
    update_floor();
    const bool objects_waiting = update_object_heights();
    const globe_camera::GlobeCamera& cam = camera;
    const Vec3 eye = cam.eye();
    const gd::DeviceCapabilities& caps = device.capabilities();
    const double ground = heights.ground_height(cam.lon, cam.lat);
    const std::optional<Vec3> centre = ground_under(cam, cam.view_width * 0.5, cam.view_height * 0.5);
    double centre_range = cam.height - ground;
    if (centre) {
        centre_range = norm(*centre - eye);
    }

    // Near and far: far from the horizon and the highest terrain or
    // object; near from the height above the ground and the nearest object. Culling uses
    // the smallest near plane, since the near plane depends on what is visible. The models'
    // files are read and made first, so that a model is drawn in the frame it is ready.
    models.issue_requests(host);
    models.upload(device);
    gc::ChunkedSets* objects_kinds[5] = {&lines, &points, &meshes, &images, &models};
    for (gc::ChunkedSets* kind : objects_kinds) {
        kind->choose(cam, centre_range);
    }
    double max_height = heights.max_height();
    for (gc::ChunkedSets* kind : objects_kinds) {
        max_height = std::max(max_height, kind->max_height());
    }
    // On terrain, a slope can come nearer than the ground below (the last frame's meshes)
    const double nearest_ground =
        heights.layer() ? surface.nearest_ground(eye, std::max(cam.height - ground, 0.01))
                        : std::numeric_limits<double>::infinity();
    const globe_camera::NearFar nf = cam.near_far(ground, max_height, nearest_ground);
    const double ground_near = nf.near_plane;
    const double far_plane = nf.far_plane;
    const gt::SelectionContext context(cam, gdepth::MIN_NEAR, far_plane);
    double nearest = std::numeric_limits<double>::infinity();
    for (gc::ChunkedSets* kind : objects_kinds) {
        kind->cull(context);
        nearest = std::min(nearest, kind->nearest_distance(eye, cam.height));
    }
    const double near_plane = gdepth::frame_near(ground_near, nearest);
    std::vector<gd::DepthSlice> slices = make_slices(caps, near_plane, ground_near, far_plane);
    if (sky_on) {
        // Behind everything: the first draw of the far slice (it uses only the frame block).
        slices[0].add({gd::DrawCommand{gd::PIPELINE_SKY, 0, 0, 0, 0, 0, 0}}, {gd::Row{}});
    }
    for (int handle : retired_star_buffers) {
        device.destroy_buffer(handle);
    }
    retired_star_buffers.clear();
    if (light.lit) {
        prepare_atmosphere(device);
    }
    if (stars_on && star_count > 0 && star_brightness > 0.0) {
        // Just after the sky, added to it; everything else is drawn over them.
        if (star_corner_buffer == 0) {
            star_corner_buffer =
                device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(globe_points::CORNERS));
        }
        if (star_buffer == 0) {
            star_buffer = device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(star_data));
        }
        slices[0].add({gd::DrawCommand{gd::PIPELINE_STARS, star_corner_buffer, 0, 0, 0,
                                       star_buffer, star_count}},
                      {star_row(slices[0])});
    }

    const std::vector<gt::SurfaceTile*> tiles = surface.select(context, frame_no);
    if (heights.layer()) {
        // Terrain: the heights of the tiles drawn, and of
        // those finer ones stand in for until their heights come
        std::vector<globe_terrain::TileArea> areas;
        areas.reserve(tiles.size() + surface.held_for.size());
        for (const std::vector<gt::SurfaceTile*>* group :
             {&tiles, &std::as_const(surface.held_for)}) {
            for (const gt::SurfaceTile* t : *group) {
                areas.push_back({t->z, t->x, t->y, t->west, t->south, t->east, t->north});
            }
        }
        heights.update(areas, frame_no, start);
    }
    surface.upload_decoded(device, gt::UPLOADS_PER_FRAME);
    const double surface_gap =
        gdepth::height_gap(cam.height, heights.min_height(), heights.max_height());
    surface.lit = light.lit;
    // The images and grids: the images' files asked for, the textures made, those on the
    // ground drawn on the surface's tiles
    images.issue_requests(host);
    images.upload(device);
    grids3d.upload(device);
    surface.ground_images = images.ground_images();
    surface.build_draws(device, tiles, cam, slices, surface_gap, frame_no, start);
    surface.issue_requests(host);
    surface.evict(device, frame_no);
    // Points on the ground: on the surface drawn (a frame late for culling, which used
    // where they were)
    const bool more_points = points.follow_ground(device, surface, heights, POINTS_PLACED_PER_FRAME);
    // The order of drawing: on the ground fills, then lines (both in z order);
    // opaque meshes and models; lines in the air; images and grids in the air; translucent
    // meshes, farthest first, and models seen through; billboards. (Images and grids on the
    // ground are drawn with the surface.)
    for (gc::ChunkedSets* kind : objects_kinds) {
        kind->begin_draws(device);
    }
    models.prepare(device, cam, eye, frame_no);
    atlas.issue_requests(host);
    atlas.upload(device);
    if (heights.layer()) {
        // On terrain: what lies on the ground, draped on the tiles drawn
        meshes.build_drape_draws(device, cam, eye, slices, near_plane, frame_no, surface);
        lines.build_drape_draws(device, cam, eye, slices, near_plane, frame_no, surface);
    } else {
        meshes.build_draws(device, cam, eye, slices, near_plane, frame_no,
                           globe_meshes::LAYER_GROUND);
        lines.build_draws(device, cam, eye, slices, near_plane, frame_no, true);
    }
    meshes.build_draws(device, cam, eye, slices, near_plane, frame_no, globe_meshes::LAYER_OPAQUE);
    models.build_draws(cam, eye, slices, near_plane, globe_meshes::LAYER_OPAQUE);
    lines.build_draws(device, cam, eye, slices, near_plane, frame_no, false);
    images.build_draws(device, cam, eye, slices, frame_no, light.lit);
    meshes.build_draws(device, cam, eye, slices, near_plane, frame_no,
                       globe_meshes::LAYER_TRANSLUCENT);
    models.build_draws(cam, eye, slices, near_plane, globe_meshes::LAYER_TRANSLUCENT);
    // Volumes after what they may hold (translucent objects in them are not sorted against
    // them); points and labels over them
    const int ranges = make_range_target(device, range_image && caps.depth_targets);
    const std::vector<int> depth_targets = camera_depth_targets(
        device, slices.size(), ranges != 0 || (!grids3d.empty() && caps.textures_3d));
    const bool volumes_drawn = grids3d.build_draws(cam, eye, slices, depth_targets, caps);
    points.build_draws(device, cam, eye, slices, near_plane, frame_no);
    // Overlays last, on top of everything (the last slice is drawn last).
    auto [draws, rows] =
        overlay_draws(cam.view_width * cam.pixel_ratio, cam.view_height * cam.pixel_ratio);
    if (!draws.empty()) {
        slices.back().add(draws, rows);
    }
    for (gd::DepthSlice& slice : slices) {
        slice.finish();
    }

    gd::RenderPass main_pass;
    main_pass.target = 0;
    main_pass.clear_color = space_colour;
    main_pass.frame_uniforms =
        frame_uniforms(cam.view_width * cam.pixel_ratio, cam.view_height * cam.pixel_ratio, caps);
    main_pass.atmosphere = atmosphere_texture;
    main_pass.slices = std::move(slices);
    std::optional<gd::RenderPass> shadows =
        shadow_pass(device, near_plane, far_plane, ground, max_height);
    if (shadow_map != 0 && !shadow_plan.cascades.empty()) {
        main_pass.shadow_map = shadow_map;
        main_pass.shadow_uniforms = globe_shadows::uniforms(shadow_plan, caps.y_up_in_framebuffer);
    }

    // Objects waiting to follow the heights have asked for their frame
    ground_pending = more_points || surface.drapes_wanted || objects_waiting;
    if (controller.is_animating() || surface.has_pending_uploads() || more_points ||
        surface.drapes_wanted) {
        host.request_redraw();
    }
    stats.tiles = surface.last_tile_count;
    stats.draws = main_pass.draw_count();
    stats.slices = main_pass.slices.size();
    stats.near_plane = near_plane;
    stats.far_plane = far_plane;
    stats.line_segments = lines.last_item_count;
    stats.points = points.last_item_count;
    stats.triangles = meshes.last_item_count + models.last_item_count;
    stats.max_level = surface.last_max_level;
    stats.textures = surface.loaded_count;
    stats.loading = surface.in_flight() + static_cast<int>(surface.decoded.size());
    stats.build_ms = (host.now() - start) * 1000.0;
    gd::Frame frame;
    if (shadows) {
        frame.passes.push_back(std::move(*shadows));
    }
    if (volumes_drawn || ranges != 0) {
        // Where the volumes' rays stop, and the ground and objects are: each slice's opaque
        // draws again, depth only
        for (std::size_t k = 0; k < depth_targets.size() && k < main_pass.slices.size(); ++k) {
            frame.passes.push_back(
                globe_grids3d::camera_depth_pass(main_pass.slices[k], depth_targets[k]));
        }
    }
    if (ranges != 0 && !depth_targets.empty()) {
        // Each slice's distances, far first, so that a nearer slice's stand. Cleared to
        // +infinity (0x7f800000).
        gd::RenderPass range_pass;
        range_pass.target = ranges;
        range_pass.clear_color = {0.0, 0.0, 128.0 / 255.0, 127.0 / 255.0};
        const gd::DepthSlice& far = main_pass.slices.front();
        gd::DepthSlice distances(far.near_plane, far.far_plane, far.cut_near, far.cut_far,
                                 far.projection, {0.0, 1.0}, false);
        for (std::size_t k = 0; k < depth_targets.size() && k < main_pass.slices.size(); ++k) {
            const auto [k1, k2] =
                gdepth::view_depth_constants(main_pass.slices[k].projection, caps.clip_correction);
            gd::Row row{};
            row[0] = k1;
            row[1] = k2;
            gd::DrawCommand draw;
            draw.pipeline = gd::PIPELINE_RANGE;
            draw.depth_texture = depth_targets[k];
            distances.add({draw}, {row});
        }
        distances.finish();
        range_pass.slices.push_back(std::move(distances));
        frame.passes.push_back(std::move(range_pass));
    }
    frame.passes.push_back(std::move(main_pass));
    return frame;
}

std::vector<int> GlobeScene::camera_depth_targets(gd::RenderDevice& device, std::size_t slices,
                                                  bool wanted) {
    const int width = static_cast<int>(std::lround(camera.view_width * camera.pixel_ratio));
    const int height = static_cast<int>(std::lround(camera.view_height * camera.pixel_ratio));
    wanted = wanted && device.capabilities().depth_targets && width > 0 && height > 0;
    if (!wanted || width != camera_depth_width || height != camera_depth_height) {
        for (int handle : camera_depth) {
            device.destroy_texture(handle);
        }
        camera_depth.clear();
    }
    if (!wanted) {
        return {};
    }
    camera_depth_width = width;
    camera_depth_height = height;
    while (camera_depth.size() < slices) {
        camera_depth.push_back(device.create_depth_target(width, height));
    }
    return {camera_depth.begin(), camera_depth.begin() + static_cast<std::ptrdiff_t>(slices)};
}

int GlobeScene::make_range_target(gd::RenderDevice& device, bool wanted) {
    const int width = static_cast<int>(std::lround(camera.view_width * camera.pixel_ratio));
    const int height = static_cast<int>(std::lround(camera.view_height * camera.pixel_ratio));
    wanted = wanted && width > 0 && height > 0;
    if (range_target != 0 &&
        (!wanted || width != range_target_width || height != range_target_height)) {
        device.destroy_texture(range_target);
        range_target = 0;
    }
    if (wanted && range_target == 0) {
        range_target = device.create_colour_target(width, height);
        range_target_width = width;
        range_target_height = height;
    }
    return range_target;
}

std::optional<gd::RenderPass> GlobeScene::shadow_pass(gd::RenderDevice& device, double near_plane,
                                                      double far_plane, double ground,
                                                      double max_height) {
    namespace gsh = globe_shadows;
    const gd::DeviceCapabilities& caps = device.capabilities();
    if (!light.lit || !light.shadows || !caps.depth_targets) {
        shadow_plan = gsh::Plan();
        if (shadow_map != 0) {
            device.destroy_texture(shadow_map);
            shadow_map = 0;
            shadow_signature = 0;
        }
        return std::nullopt;
    }
    const globe_camera::GlobeCamera& cam = camera;
    const double wanted = light.shadow_distance > 0.0
                              ? light.shadow_distance
                              : gsh::auto_distance(std::max(cam.height - ground, 0.0));
    const Vec3 sun = sun_direction();
    // Casters stand at most this far above the lowest ground, the sun this high over the
    // place in view
    const double lowest = heights.layer() ? std::min(heights.min_height(), 0.0) : 0.0;
    const double sun_sine = dot(gm::surface_normal(cam.lon, cam.lat), sun);
    shadow_plan = gsh::plan_cascades(cam, sun, near_plane, std::min(wanted, far_plane),
                                     gsh::caster_reach(max_height - lowest, sun_sine));
    if (shadow_plan.cascades.empty()) {
        return std::nullopt;
    }
    if (shadow_map == 0) {
        shadow_map = device.create_depth_target(gsh::MAP_SIZE, gsh::MAP_SIZE);
        shadow_signature = 0;
    }
    // The terrain casts (the ellipsoid alone shades itself only as night does), and so do
    // the opaque meshes and models in view
    std::vector<gsh::Caster> casters;
    if (heights.layer()) {
        casters = surface.shadow_casters();
    }
    const std::vector<gsh::Caster> mesh_casters = meshes.shadow_casters();
    casters.insert(casters.end(), mesh_casters.begin(), mesh_casters.end());
    const std::vector<gsh::Caster> model_casters = models.shadow_casters();
    casters.insert(casters.end(), model_casters.begin(), model_casters.end());
    gd::RenderPass pass =
        gsh::shadow_pass(shadow_plan, shadow_map, cam.eye(), casters, caps.clip_correction);
    const std::uint64_t drawn = gsh::signature(pass);
    if (drawn == shadow_signature) {
        return std::nullopt; // the map holds it already
    }
    shadow_signature = drawn;
    return pass;
}

} // namespace mapglobe::globe_scene
