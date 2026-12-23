#include <mapglobe/core/globe_atlas.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace mapglobe::globe_atlas {

namespace gd = globe_device;

std::optional<std::vector<std::array<double, 2>>> symbol_polygon(const std::string& name,
                                                                 double r) {
    using Points = std::vector<std::array<double, 2>>;
    if (name == "square") {
        return Points{{-r, -r}, {r, -r}, {r, r}, {-r, r}};
    }
    if (name == "triangle") {
        return Points{{0.0, -r}, {r, r * 0.8}, {-r, r * 0.8}};
    }
    if (name == "diamond") {
        return Points{{0.0, -r}, {r, 0.0}, {0.0, r}, {-r, 0.0}};
    }
    if (name == "cross" || name == "x") {
        const double a = std::max(r * 0.4, 1.0) * 0.5; // bars a fifth of the size wide
        Points points = {{-a, -r}, {a, -r}, {a, -a}, {r, -a}, {r, a},   {a, a},
                         {a, r},   {-a, r}, {-a, a}, {-r, a}, {-r, -a}, {-a, -a}};
        if (name == "x") {
            const double c = std::cos(45.0 * std::numbers::pi / 180.0);
            for (auto& [x, y] : points) {
                const double px = x;
                const double py = y;
                x = px * c - py * c;
                y = px * c + py * c;
            }
        }
        return points;
    }
    if (name == "star") {
        Points points;
        for (int k = 0; k < 10; ++k) {
            const double radius = k % 2 == 0 ? r : r * 0.45;
            const double angle = (-90.0 + 36.0 * k) * std::numbers::pi / 180.0;
            points.push_back({radius * std::cos(angle), radius * std::sin(angle)});
        }
        return points;
    }
    return std::nullopt;
}

AtlasKey symbol_key(const std::string& name, double size, const gd::Rgba& fill,
                    const gd::Rgba& outline, double outline_width) {
    return {"symbol", name, size, fill, outline, outline_width, 0};
}

AtlasKey label_key(const std::string& text, double font_size, const gd::Rgba& colour,
                   const gd::Rgba& background, double padding) {
    return {"label", text, font_size, colour, background, padding, 0};
}

AtlasKey icon_key(const std::string& path, double size) {
    AtlasKey key;
    key.kind = "icon";
    key.name = path;
    key.size = size;
    return key;
}

AtlasKey given_key(const std::string& kind, const std::string& name, long long serial) {
    AtlasKey key;
    key.kind = kind;
    key.name = name;
    key.serial = serial;
    return key;
}

AtlasImage::AtlasImage(AtlasKey key_) : key(std::move(key_)) {}

Atlas::Atlas() = default;

std::shared_ptr<AtlasImage> Atlas::add_image(const AtlasKey& key) {
    auto image = std::make_shared<AtlasImage>(key);
    images.push_back(image);
    by_key_[key] = image;
    return image;
}

std::shared_ptr<AtlasImage> Atlas::use(const AtlasKey& key) {
    std::shared_ptr<AtlasImage> image = find(key);
    if (!image) {
        image = add_image(key);
        wanted.push_back(key);
    }
    image->refs += 1;
    return image;
}

std::shared_ptr<AtlasImage> Atlas::give(const AtlasKey& key, int width, int height,
                                        std::span<const std::uint8_t> rgba) {
    std::shared_ptr<AtlasImage> image = find(key);
    if (!image) {
        image = add_image(key);
    }
    image->refs += 1;
    image->pixels = std::make_shared<const Pixels>(
        Pixels{width, height, std::vector<std::uint8_t>(rgba.begin(), rgba.end())});
    if (!place_given(*image) && width + GAP <= ATLAS_PAGE_SIZE && height + GAP <= ATLAS_PAGE_SIZE) {
        // The pages are full: start again with the images in use, this one among them (one
        // larger than a page fits nowhere, and starts nothing again)
        start_again();
        return find(key);
    }
    return image;
}

bool Atlas::replace(const AtlasKey& key, int width, int height,
                    std::span<const std::uint8_t> rgba) {
    const std::shared_ptr<AtlasImage> image = find(key);
    if (!image || !image->pixels || image->state != STATE_READY || image->page < 0 ||
        image->width != width || image->height != height) {
        return false;
    }
    // Uploads not yet made there are covered whole: dropped, so that images given while
    // nothing is drawn (a hidden window) do not pile up
    drop_uploads(*image);
    image->pixels = std::make_shared<const Pixels>(
        Pixels{width, height, std::vector<std::uint8_t>(rgba.begin(), rgba.end())});
    auto bytes =
        std::shared_ptr<const std::vector<std::uint8_t>>(image->pixels, &image->pixels->rgba);
    pages[static_cast<std::size_t>(image->page)].uploads.push_back(
        {image->x, image->y, width, height, std::move(bytes)});
    return true;
}

bool Atlas::place_given(AtlasImage& image) {
    const Pixels& p = *image.pixels;
    if (!place(image, p.width, p.height)) {
        image.state = STATE_FAILED;
        return false;
    }
    auto bytes =
        std::shared_ptr<const std::vector<std::uint8_t>>(image.pixels, &image.pixels->rgba);
    pages[static_cast<std::size_t>(image.page)].uploads.push_back(
        {image.x, image.y, p.width, p.height, std::move(bytes)});
    image.state = STATE_READY;
    version += 1;
    return true;
}

void Atlas::drop_uploads(const AtlasImage& image) {
    if (image.page < 0 || image.page >= static_cast<int>(pages.size())) {
        return;
    }
    // Images do not overlap: an upload of the same rectangle is this image's
    std::erase_if(pages[static_cast<std::size_t>(image.page)].uploads, [&](const Upload& u) {
        return u.x == image.x && u.y == image.y && u.width == image.width &&
               u.height == image.height;
    });
}

void Atlas::release(const AtlasKey& key) {
    const std::shared_ptr<AtlasImage> image = find(key);
    if (!image) {
        return;
    }
    image->refs -= 1;
    if (image->refs > 0 || !image->pixels) {
        return;
    }
    // A given image that nothing uses: forgotten (images given anew at each tick would
    // otherwise keep their pixels until the pages are full)
    if (image->state == STATE_READY) {
        drop_uploads(*image);
    }
    by_key_.erase(key);
    std::erase(images, image);
}

std::shared_ptr<AtlasImage> Atlas::find(const AtlasKey& key) const {
    const auto it = by_key_.find(key);
    return it == by_key_.end() ? nullptr : it->second;
}

void Atlas::set_pixel_ratio(double ratio) {
    if (ratio != pixel_ratio) {
        pixel_ratio = ratio;
        start_again();
    }
}

// ----------------------------------------------------------------- the Host

void Atlas::issue_requests(gd::Host& host) {
    const double ratio = pixel_ratio;
    for (const AtlasKey& key : wanted) {
        std::shared_ptr<AtlasImage> image = find(key);
        if (!image || image->state != 0) {
            continue;
        }
        const gd::RequestId request_id = next_request;
        next_request += 1;
        requests[request_id] = key;
        image->state = STATE_REQUESTED;
        if (key.kind == "symbol") {
            host.draw_symbol(request_id, key.name, key.size * ratio, key.colour, key.outline,
                             key.width * ratio);
        } else if (key.kind == "label") {
            host.draw_label(request_id, key.name, key.size * ratio, key.colour, key.outline,
                            key.width * ratio);
        } else if (key.size > 0.0) {
            host.read_image(key.name, request_id, key.size * ratio);
        } else {
            host.read_image(key.name, request_id, 0.0);
        }
    }
    wanted.clear();
}

bool Atlas::owns(gd::RequestId request_id) const {
    return requests.contains(request_id);
}

bool Atlas::image_ready(gd::RequestId request_id, int width, int height,
                        std::span<const std::uint8_t> rgba) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const AtlasKey key = it->second;
    requests.erase(it);
    std::shared_ptr<AtlasImage> image = find(key);
    if (!image) {
        return false;
    }
    if (width <= 0 || height <= 0) {
        image->state = STATE_FAILED;
        return true;
    }
    if (!place(*image, width, height)) {
        start_again();
        return true;
    }
    AtlasPage& page = pages[static_cast<std::size_t>(image->page)];
    page.uploads.push_back(
        {image->x, image->y, width, height,
         std::make_shared<const std::vector<std::uint8_t>>(rgba.begin(), rgba.end())});
    image->state = STATE_READY;
    version += 1;
    return true;
}

bool Atlas::image_failed(gd::RequestId request_id) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const AtlasKey key = it->second;
    requests.erase(it);
    if (std::shared_ptr<AtlasImage> image = find(key)) {
        image->state = STATE_FAILED;
        return true;
    }
    return false;
}

// ----------------------------------------------------------------- packing

bool Atlas::place(AtlasImage& image, int width, int height) {
    if (width + GAP > ATLAS_PAGE_SIZE || height + GAP > ATLAS_PAGE_SIZE) {
        return false;
    }
    for (std::size_t index = 0; index < pages.size(); ++index) {
        AtlasPage& page = pages[index];
        for (Shelf& shelf : page.shelves) {
            if (shelf.height >= height && shelf.height <= height * 2 + 4 &&
                shelf.next_x + width + GAP <= ATLAS_PAGE_SIZE) {
                put(image, static_cast<int>(index), shelf.next_x, shelf.y, width, height);
                shelf.next_x += width + GAP;
                return true;
            }
        }
        if (page.next_y + height + GAP <= ATLAS_PAGE_SIZE) {
            page.shelves.push_back({page.next_y, height, width + GAP});
            put(image, static_cast<int>(index), 0, page.next_y, width, height);
            page.next_y += height + GAP;
            return true;
        }
    }
    if (static_cast<int>(pages.size()) < MAX_PAGES) {
        pages.emplace_back();
        return place(image, width, height);
    }
    return false;
}

void Atlas::put(AtlasImage& image, int page, int x, int y, int width, int height) {
    image.page = page;
    image.x = x;
    image.y = y;
    image.width = width;
    image.height = height;
}

void Atlas::start_again() {
    for (const AtlasPage& page : pages) {
        if (page.texture != 0) {
            retired_textures.push_back(page.texture);
        }
    }
    pages.clear();
    std::vector<std::shared_ptr<AtlasImage>> old = std::move(images);
    images.clear();
    by_key_.clear();
    wanted.clear();
    std::vector<std::shared_ptr<AtlasImage>> given;
    for (const auto& image : old) {
        if (image->refs > 0) {
            std::shared_ptr<AtlasImage> kept = add_image(image->key);
            kept->refs = image->refs;
            kept->pixels = image->pixels;
            if (image->pixels) {
                given.push_back(kept);
            } else {
                wanted.push_back(image->key);
            }
        }
    }
    requests.clear();
    version += 1;
    for (const auto& image : given) {
        place_given(*image);
    }
}

// ----------------------------------------------------------------- the GPU

void Atlas::upload(gd::RenderDevice& device) {
    for (int handle : retired_textures) {
        device.destroy_texture(handle);
    }
    retired_textures.clear();
    for (AtlasPage& page : pages) {
        if (page.texture == 0 && (!page.uploads.empty() || !page.shelves.empty())) {
            const std::vector<std::uint8_t> blank(
                static_cast<std::size_t>(ATLAS_PAGE_SIZE) * ATLAS_PAGE_SIZE * 4, 0);
            page.texture = device.create_texture(ATLAS_PAGE_SIZE, ATLAS_PAGE_SIZE, blank, false);
        }
        for (const Upload& u : page.uploads) {
            device.update_texture(page.texture, u.x, u.y, u.width, u.height, *u.rgba);
        }
        page.uploads.clear();
    }
}

int Atlas::texture_of(const AtlasImage& image) const {
    return pages[static_cast<std::size_t>(image.page)].texture;
}

std::array<double, 4> Atlas::uv_rect(const AtlasImage& image) const {
    const double size = ATLAS_PAGE_SIZE;
    return {image.x / size, image.y / size, (image.x + image.width) / size,
            (image.y + image.height) / size};
}

void Atlas::gpu_lost() {
    for (AtlasPage& page : pages) {
        page.texture = 0;
        page.uploads.clear();
    }
    retired_textures.clear();
    start_again();
}

bool Atlas::has_pending() const {
    return !wanted.empty() || !requests.empty();
}

} // namespace mapglobe::globe_atlas
