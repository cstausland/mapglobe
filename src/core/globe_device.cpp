#include <mapglobe/core/globe_device.hpp>

#include <cstring>
#include <stdexcept>

namespace mapglobe::globe_device {

namespace {

BytesAnswer unsupported() {
    BytesAnswer answer;
    answer.result = BytesAnswer::Result::failed;
    answer.error = "this Host does not read tile bytes";
    return answer;
}

} // namespace

// A Host without a thread of its own and without a queue runs the task at once; one that
// has either overrides this.
void Host::post(std::function<void()> task) {
    task();
}

void Host::work(std::function<void()> job, std::function<void()> done) {
    post([job = std::move(job), done = std::move(done)] {
        job();
        done();
    });
}

void Host::read_tile_bytes(const StoreTile& /*tile*/, BytesCallback done) {
    post([done = std::move(done)] { done(unsupported()); });
}

void Host::read_file_bytes(const std::string& /*path*/, BytesCallback done) {
    post([done = std::move(done)] { done(unsupported()); });
}

void Host::fetch_tile_bytes(const std::string& /*url*/, const std::string& /*user_agent*/,
                            const StoreTile& /*tile*/, BytesCallback done) {
    post([done = std::move(done)] { done(unsupported()); });
}

DepthSlice::DepthSlice(double near_plane_, double far_plane_, double cut_near_,
                       double cut_far_, const Mat4& projection_,
                       std::array<double, 2> depth_range_, bool clear_depth_)
    : near_plane(near_plane_), far_plane(far_plane_), cut_near(cut_near_), cut_far(cut_far_),
      projection(projection_), depth_range(depth_range_), clear_depth(clear_depth_) {}

void DepthSlice::add(const std::vector<DrawCommand>& more, const std::vector<Row>& rows) {
    if (more.empty()) {
        return;
    }
    draws.insert(draws.end(), more.begin(), more.end());
    pending_.insert(pending_.end(), rows.begin(), rows.end());
}

void DepthSlice::finish() {
    if (pending_.empty()) {
        return;
    }
    draw_uniforms.reserve(draw_uniforms.size() + pending_.size() * DRAW_UNIFORM_FLOATS);
    for (const Row& row : pending_) {
        for (double v : row) {
            draw_uniforms.push_back(static_cast<float>(v));
        }
    }
    pending_.clear();
}

std::size_t RenderPass::draw_count() const {
    std::size_t count = 0;
    for (const DepthSlice& s : slices) {
        count += s.draws.size();
    }
    return count;
}

RecordingDevice::RecordingDevice() {
    caps.backend = "recording";
}

int RecordingDevice::create_buffer(int kind, std::span<const std::uint8_t> data) {
    const int handle = next_handle++;
    buffers[handle] = {kind, std::vector<std::uint8_t>(data.begin(), data.end())};
    return handle;
}

void RecordingDevice::destroy_buffer(int handle) {
    if (buffers.erase(handle) == 0) {
        throw std::runtime_error("destroy_buffer: no buffer " + std::to_string(handle));
    }
}

int RecordingDevice::create_texture(int width, int height, std::span<const std::uint8_t>,
                                    bool) {
    const int handle = next_handle++;
    textures[handle] = {width, height};
    return handle;
}

void RecordingDevice::update_texture(int handle, int x, int y, int width, int height,
                                     std::span<const std::uint8_t>) {
    if (textures.count(handle) == 0) {
        throw std::runtime_error("update_texture: no texture " + std::to_string(handle));
    }
    updates.emplace_back(handle, x, y, width, height);
}

int RecordingDevice::create_float_texture(int width, int height, std::span<const float> rgba) {
    if (!caps.float_textures) {
        throw std::runtime_error("create_float_texture: this device has no float textures");
    }
    if (rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        throw std::runtime_error("create_float_texture: not width x height x 4 values");
    }
    const int handle = next_handle++;
    textures[handle] = {width, height};
    float_textures[handle] = std::vector<float>(rgba.begin(), rgba.end());
    return handle;
}

int RecordingDevice::create_depth_target(int width, int height) {
    if (!caps.depth_targets) {
        throw std::runtime_error("create_depth_target: this device has no depth targets");
    }
    const int handle = next_handle++;
    textures[handle] = {width, height};
    depth_targets.insert(handle);
    return handle;
}

int RecordingDevice::create_colour_target(int width, int height) {
    const int handle = next_handle++;
    textures[handle] = {width, height};
    colour_targets.insert(handle);
    return handle;
}

int RecordingDevice::create_texture_3d(int width, int height, int depth,
                                       std::span<const std::uint8_t> rgba) {
    if (!caps.textures_3d) {
        throw std::runtime_error("create_texture_3d: this device has no 3D textures");
    }
    if (rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                           static_cast<std::size_t>(depth) * 4) {
        throw std::runtime_error("create_texture_3d: not width x height x depth x 4 bytes");
    }
    const int handle = next_handle++;
    textures[handle] = {width, height};
    textures_3d[handle] = {width, height, depth};
    return handle;
}

void RecordingDevice::destroy_texture(int handle) {
    if (textures.erase(handle) == 0) {
        throw std::runtime_error("destroy_texture: no texture " + std::to_string(handle));
    }
    float_textures.erase(handle);
    depth_targets.erase(handle);
    colour_targets.erase(handle);
    textures_3d.erase(handle);
}

std::vector<std::uint8_t> float_bytes(std::span<const float> values) {
    std::vector<std::uint8_t> bytes(values.size() * sizeof(float));
    if (!values.empty()) {
        std::memcpy(bytes.data(), values.data(), bytes.size());
    }
    return bytes;
}

} // namespace mapglobe::globe_device
