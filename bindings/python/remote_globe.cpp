// mapglobe._core.RemoteGlobe: the globe a page draws, steered from Python (mapglobe.Globe).
//
// Each open page has an outbox (GlobePage): a call puts its message in all of them, and the
// thread that serves the page takes them out. Every call here holds Python's lock (the GIL)
// from beginning to end and runs no Python code, so threads never see a call half made; only
// the wait in GlobePage.take() lets go of it.

#include "view_calls.hpp"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace mapglobe_python {

namespace {

namespace gr = mapglobe::globe_remote;

class Outbox {
public:
    /// More than this waiting, and the page is let go: it has stopped reading.
    static constexpr std::size_t LIMIT = std::size_t{512} << 20;

    void put(const gr::Message& bytes) {
        {
            const std::lock_guard lock(mutex_);
            if (closed_) {
                return;
            }
            if (waiting_.size() + bytes.size() > LIMIT && !waiting_.empty()) {
                closed_ = true;
                waiting_ = {};
            } else {
                waiting_.insert(waiting_.end(), bytes.begin(), bytes.end());
                sent_ += bytes.size();
            }
        }
        there_is_.notify_all();
    }
    /// What waits, or nothing after so many seconds, or std::nullopt when closed.
    std::optional<gr::Message> take(double seconds) {
        std::unique_lock lock(mutex_);
        there_is_.wait_for(lock, std::chrono::duration<double>(seconds),
                           [&] { return closed_ || !waiting_.empty(); });
        if (closed_) {
            return std::nullopt;
        }
        return std::exchange(waiting_, {});
    }
    void close() {
        {
            const std::lock_guard lock(mutex_);
            closed_ = true;
            waiting_ = {};
        }
        there_is_.notify_all();
    }
    bool closed() {
        const std::lock_guard lock(mutex_);
        return closed_;
    }
    /// The bytes put in so far.
    std::uint64_t sent() {
        const std::lock_guard lock(mutex_);
        return sent_;
    }

private:
    std::mutex mutex_;
    std::condition_variable there_is_;
    gr::Message waiting_;
    std::uint64_t sent_ = 0;
    bool closed_ = false;
};

class PagedGlobe : public gr::RemoteGlobe {
public:
    PagedGlobe(const std::string& basemaps, const std::string& heights)
        : RemoteGlobe(basemaps, heights) {
        set_sink([this](const gr::Message& bytes) {
            std::erase_if(pages_, [](const auto& page) { return page->closed(); });
            for (const auto& page : pages_) {
                page->put(bytes);
            }
        });
    }
    std::shared_ptr<Outbox> open_page() {
        auto page = std::make_shared<Outbox>();
        page->put(state());
        pages_.push_back(page);
        return page;
    }

private:
    std::vector<std::shared_ptr<Outbox>> pages_;
};

py::bytes bytes_of(const gr::Message& message) {
    return py::bytes(reinterpret_cast<const char*>(message.data()), message.size());
}

} // namespace

void bind_remote_globe(py::module_& m) {
    m.attr("MOD_SHIFT") = mapglobe::globe_camera::MOD_SHIFT;
    m.attr("MOD_CTRL") = mapglobe::globe_camera::MOD_CTRL;
    m.attr("MOD_ALT") = mapglobe::globe_camera::MOD_ALT;
    m.def("format_lon_lat", &mapglobe::globe_view::format_lon_lat);

    py::class_<Outbox, std::shared_ptr<Outbox>>(m, "GlobePage",
                                                "The calls on their way to one open page.")
        .def(
            "take",
            [](Outbox& page, double seconds) -> py::object {
                std::optional<gr::Message> message;
                {
                    const py::gil_scoped_release release;
                    message = page.take(seconds);
                }
                return message ? py::object(bytes_of(*message)) : py::none();
            },
            py::arg("seconds"),
            "What waits, b\"\" when nothing came for so many seconds, None when closed.")
        .def("close", &Outbox::close)
        .def("sent", &Outbox::sent);

    py::class_<gr::RemoteGlobe> globe(m, "RemoteGlobe",
                                      "A globe that a page draws (use mapglobe.Globe).");
    globe
        .def(py::init([](const std::string& basemaps, const std::string& heights) {
                 return std::unique_ptr<gr::RemoteGlobe>(new PagedGlobe(basemaps, heights));
             }),
             py::arg("basemaps") = "", py::arg("heights") = "")
        .def("open_page",
             [](gr::RemoteGlobe& g) { return static_cast<PagedGlobe&>(g).open_page(); })
        .def("load_basemaps",
             [](gr::RemoteGlobe& g, const std::string& json, const std::string& root) {
                 return g.call<&GlobeView::load_basemap_entries>(
                     mapglobe::globe_tiles::parse_tile_sets(json), root);
             })
        .def("polar_tile_sets", &GlobeView::polar_tile_sets)
        .def("set_file",
             [](gr::RemoteGlobe& g, const std::string& path, const py::bytes& bytes) {
                 const std::string_view b = bytes;
                 g.call<&gr::PageCalls::set_file>(path,
                                                  std::vector<std::uint8_t>(b.begin(), b.end()));
             })
        .def("set_max_pixel_ratio",
             [](gr::RemoteGlobe& g, double ratio) {
                 g.call<&gr::PageCalls::set_max_pixel_ratio>(ratio);
             })
        .def("set_one_finger_for_page",
             [](gr::RemoteGlobe& g, bool on) {
                 g.call<&gr::PageCalls::set_one_finger_for_page>(on);
             })
        // what the user does in the page
        .def("page_view",
             [](gr::RemoteGlobe& g, const py::dict& camera, const std::string& followed,
                double width, double height, std::uint32_t camera_calls) {
                 g.page_view({view_state_of(camera), followed, width, height, camera_calls});
             })
        .def("page_handle", &gr::RemoteGlobe::page_handle)
        .def("page_ruler", &gr::RemoteGlobe::page_ruler);
    bind_view_calls(globe);
}

} // namespace mapglobe_python
