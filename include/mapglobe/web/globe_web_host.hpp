// The Host in a browser, without Qt: the page's fetch, its image decoders, its 2D canvas for
// labels and symbols, and its timers. One thread, the page's: no threads are needed, so
// the site needs no special headers. Nothing is kept beyond what the browser caches itself.

#pragma once

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_view.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::web {

class WebHost : public globe_device::Host {
public:
    /// redraw: called for each request_redraw().
    explicit WebHost(std::function<void()> redraw);
    ~WebHost() override;
    WebHost(const WebHost&) = delete;
    WebHost& operator=(const WebHost&) = delete;

    /// Who gets the images' answers (nullptr: nobody).
    void set_listener(globe_device::HostListener* listener) { listener_ = listener; }
    /// Stop everything on its way; nothing answers after this.
    void shutdown();
    /// A file that read_image and read_file_bytes find under this path (an icon, say): a
    /// page has no files of its own.
    void set_file(const std::string& path, std::vector<std::uint8_t> bytes);
    /// The labels' font, as CSS names it (default "system-ui, sans-serif").
    void set_font(const std::string& family) { font_ = family; }
    const std::string& font() const { return font_; }
    /// A text drawn as an image now, as draw_label draws it.
    globe_view::LabelImage paint_label(const std::string& text, double font_size,
                                       const globe_device::Rgba& colour,
                                       const globe_device::Rgba& background, double padding) const;

    void request_redraw() override;
    void request_redraw_after(double seconds) override;
    double now() override;
    double wall_time() override;
    /// A file given with set_file(), or an address (http or https), which is fetched.
    void read_image(const std::string& path, globe_device::RequestId request_id,
                    double max_size) override;
    bool decode_image(std::vector<std::uint8_t> bytes, globe_device::RequestId request_id,
                      double max_size) override;
    /// The browser sends its own User-Agent. Another site's address must allow the page to
    /// fetch it (CORS).
    void fetch_image(const std::string& url, const std::string& user_agent,
                     const std::string& save_path, globe_device::RequestId request_id) override;
    void read_tile(const globe_device::StoreTile& tile,
                   globe_device::RequestId request_id) override;
    void fetch_tile(const std::string& url, const std::string& user_agent,
                    const globe_device::StoreTile& tile,
                    globe_device::RequestId request_id) override;
    void draw_symbol(globe_device::RequestId request_id, const std::string& name, double size,
                     const globe_device::Rgba& fill, const globe_device::Rgba& outline,
                     double outline_width) override;
    void draw_label(globe_device::RequestId request_id, const std::string& text, double font_size,
                    const globe_device::Rgba& colour, const globe_device::Rgba& background,
                    double padding) override;
    void cancel_requests() override;
    void post(std::function<void()> task) override;
    bool can_download() const override { return !stopped_; }
    void read_tile_bytes(const globe_device::StoreTile& tile,
                         globe_device::BytesCallback done) override;
    /// As read_image: a file given, or an address (a model, say).
    void read_file_bytes(const std::string& path, globe_device::BytesCallback done) override;
    void fetch_tile_bytes(const std::string& url, const std::string& user_agent,
                          const globe_device::StoreTile& tile,
                          globe_device::BytesCallback done) override;

    // The page's answers (globe_web.js), by the ticket each request went out with.
    void image_came(int ticket, int width, int height, std::span<const std::uint8_t> rgba);
    void bytes_came(int ticket, std::span<const std::uint8_t> bytes);
    /// status: the HTTP status, or 0 (no answer, or not an image).
    void request_failed(int ticket, int status, double retry_after, const std::string& error);

private:
    /// What an answer is for: an image (request_id), or bytes (done).
    struct Request {
        globe_device::RequestId request_id = 0;
        globe_device::BytesCallback done;
    };

    int id_; // the page knows the host by it
    std::function<void()> redraw_;
    globe_device::HostListener* listener_ = nullptr;
    bool stopped_ = false;
    std::string font_ = "system-ui, sans-serif";
    int next_ticket_ = 1;
    std::map<int, Request> requests_;
    std::map<std::string, std::vector<std::uint8_t>> files_;
    std::deque<std::function<void()>> tasks_;
    int task_timer_ = 0;

    int add_request(Request request);
    void deliver(globe_device::RequestId request_id, globe_view::LabelImage image);
    void fail_later(globe_device::RequestId request_id);
    void schedule_tasks();
    void run_tasks();
};

} // namespace mapglobe::web
