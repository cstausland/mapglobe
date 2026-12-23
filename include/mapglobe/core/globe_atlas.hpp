// GlobeAtlas: the images billboards draw (symbols, labels, icons), packed into textures.
//
// - No font or symbol rendering in the core: the Host draws symbols and label texts into
//   RGBA images (in Qt with QPainter, the same look as the 2D map) and decodes icon files.
//   Each image is described by a key, asked for once, at the device pixel size, and comes
//   back asynchronously (Host::draw_symbol, draw_label, read_image).
// - Images are packed on shelves into square pages of ATLAS_PAGE_SIZE pixels, one
//   texture each, uploaded region by region.
// - Images are counted by the sets that use them. When the pages are full, the atlas
//   starts again with only the images still in use; `version` tells the sets to look again.
// - Images the application gives (overlays) keep their pixels. One given anew at the same
//   size is written into its place (`replace`: a sensor's frame at each tick fills
//   nothing); one that nothing uses is forgotten at once, its place empty until the atlas
//   starts again.

#pragma once

#include <mapglobe/core/globe_device.hpp>

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_atlas {

// PAGE_SIZE in Python; libc defines a PAGE_SIZE macro (as Windows defines near and far).
constexpr int ATLAS_PAGE_SIZE = 2048;
constexpr int MAX_PAGES = 4;
constexpr int GAP = 1; // pixels between images
// Request ids above the tiles'.
constexpr globe_device::RequestId REQUEST_BASE = globe_device::RequestId{1} << 40;

constexpr int STATE_REQUESTED = 1;
constexpr int STATE_READY = 2;
constexpr int STATE_FAILED = 3;

/// What an image is (the Python tuple keys). Sizes in logical pixels; colours (r, g, b, a)
/// in 0..1.
/// - "symbol": name (circle, square, triangle, diamond, cross, x or star), size, colour
///   (the fill), outline, width (the outline's);
/// - "label": name (the text, lines split at newlines), size (the font's), colour,
///   outline (the background; alpha 0: no box), width (the padding);
/// - "icon": name (an image file), size (0: its own size; else its longer side);
/// - any other kind: an image the application gives (Atlas::give), such as an overlay;
///   serial tells its versions apart. Its pixels are kept, so it survives the atlas
///   starting again.
struct AtlasKey {
    std::string kind;
    std::string name;
    double size = 0.0;
    globe_device::Rgba colour = {0.0, 0.0, 0.0, 0.0};
    globe_device::Rgba outline = {0.0, 0.0, 0.0, 0.0};
    double width = 0.0;
    long long serial = 0;

    bool operator==(const AtlasKey&) const = default;
    std::partial_ordering operator<=>(const AtlasKey&) const = default;
};

AtlasKey symbol_key(const std::string& name, double size, const globe_device::Rgba& fill,
                    const globe_device::Rgba& outline, double outline_width);
AtlasKey label_key(const std::string& text, double font_size, const globe_device::Rgba& colour,
                   const globe_device::Rgba& background, double padding);
/// size 0: the file's own size.
AtlasKey icon_key(const std::string& path, double size = 0.0);
/// An image the application gives.
AtlasKey given_key(const std::string& kind, const std::string& name, long long serial);

/// The outline of a symbol of radius r (half its size) around (0, 0), y down; nothing for
/// a circle. The shapes a 2D map draws its symbols with.
std::optional<std::vector<std::array<double, 2>>> symbol_polygon(const std::string& name, double r);

/// The pixels of a given image.
struct Pixels {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

/// One image in the atlas. Owner: Atlas (sets keep it while they use it).
class AtlasImage {
public:
    explicit AtlasImage(AtlasKey key);

    AtlasKey key;
    int state = 0;
    int refs = 0;
    int page = -1;
    int x = 0;
    int y = 0;
    int width = 0; // device pixels
    int height = 0;
    std::shared_ptr<const Pixels> pixels; // of a given image (give)
};

struct Upload {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> rgba;
};

struct Shelf {
    int y = 0;
    int height = 0;
    int next_x = 0;
};

struct AtlasPage {
    int texture = 0;
    std::vector<Shelf> shelves;
    int next_y = 0;
    std::vector<Upload> uploads; // not yet on the GPU
};

/// Owner: GlobeScene.
class Atlas {
public:
    Atlas();

    std::vector<std::shared_ptr<AtlasImage>> images; // in the order they were first used
    std::vector<AtlasPage> pages;
    std::map<globe_device::RequestId, AtlasKey> requests;
    std::vector<AtlasKey> wanted; // keys to ask the Host for
    globe_device::RequestId next_request = REQUEST_BASE;
    double pixel_ratio = 1.0;
    long long version = 0; // changes when images are placed or the atlas starts again
    std::vector<int> retired_textures;

    /// A set starts using an image: ask for it if it is new.
    std::shared_ptr<AtlasImage> use(const AtlasKey& key);
    /// An image the application gives, with its pixels: placed at once, the atlas started
    /// again when the pages are full. Returns it (STATE_FAILED where it cannot fit at all).
    std::shared_ptr<AtlasImage> give(const AtlasKey& key, int width, int height,
                                     std::span<const std::uint8_t> rgba);
    /// A given image's pixels anew at the same size, written into its place (an upload not
    /// yet made there is dropped). False when it has no place of that size: give it anew.
    bool replace(const AtlasKey& key, int width, int height, std::span<const std::uint8_t> rgba);
    /// A set stops using an image. A given image that nothing uses is forgotten with its
    /// pixels and its upload not yet made; its place stays empty until the atlas starts
    /// again.
    void release(const AtlasKey& key);
    /// The image of a key, or nullptr.
    std::shared_ptr<AtlasImage> find(const AtlasKey& key) const;
    /// Images are drawn at the device pixel size: a new ratio draws them all again.
    void set_pixel_ratio(double ratio);

    // the Host
    void issue_requests(globe_device::Host& host);
    bool owns(globe_device::RequestId request_id) const;
    /// Place a drawn or decoded image. Returns true when something changed.
    bool image_ready(globe_device::RequestId request_id, int width, int height,
                     std::span<const std::uint8_t> rgba);
    bool image_failed(globe_device::RequestId request_id);

    // packing
    /// Shelf packing: the first shelf tall enough with room, else a new shelf, else a new
    /// page. False when there is no room at all.
    bool place(AtlasImage& image, int width, int height);
    /// Empty the pages and ask again for every image still in use.
    void start_again();

    // the GPU
    void upload(globe_device::RenderDevice& device);
    int texture_of(const AtlasImage& image) const;
    /// (u0, v0, u1, v1) of an image, v0 at its top row.
    std::array<double, 4> uv_rect(const AtlasImage& image) const;
    /// Every page is uploaded again when next used.
    void gpu_lost();
    bool has_pending() const;

private:
    std::map<AtlasKey, std::shared_ptr<AtlasImage>> by_key_;

    std::shared_ptr<AtlasImage> add_image(const AtlasKey& key);
    /// False when there is no room.
    bool place_given(AtlasImage& image);
    /// Drop the uploads not yet made into an image's place.
    void drop_uploads(const AtlasImage& image);
    static void put(AtlasImage& image, int page, int x, int y, int width, int height);
};

} // namespace mapglobe::globe_atlas
