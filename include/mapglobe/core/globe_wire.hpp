// The bytes that values become on their way from one program to another (globe_remote): from
// Python to the globe in a page. Numbers little endian as they are in memory, texts and lists
// with their count first, structs field by field.
//
// Both ends are built from the same source: there are no versions of a value. A struct's
// fields are listed here once (MAPGLOBE_WIRE_FIELDS); one that gets another field no longer
// compiles until it is listed too.

#pragma once

#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_scene.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace mapglobe::globe_wire {

static_assert(std::endian::native == std::endian::little, "globe_wire is little endian");

using Bytes = std::vector<std::uint8_t>;

/// How a struct's fields are visited, in order: of(x, f) calls f(field, field, ...).
template <typename T>
struct Fields;

// The binding fails to compile when the struct has more or fewer fields than are named
#define MAPGLOBE_WIRE_FIELDS(TYPE, ...)                                                            \
    template <>                                                                                    \
    struct Fields<TYPE> {                                                                          \
        template <typename X, typename F>                                                          \
        static void of(X& x, F&& f) {                                                              \
            auto& [__VA_ARGS__] = x;                                                               \
            f(__VA_ARGS__);                                                                        \
        }                                                                                          \
    };

MAPGLOBE_WIRE_FIELDS(Vec3, x1, y1, z1)
MAPGLOBE_WIRE_FIELDS(Mat3, m1)
MAPGLOBE_WIRE_FIELDS(globe_grids::LonLatFrame, a, b, c, d)
MAPGLOBE_WIRE_FIELDS(globe_grids::LocalFrame, a, b, c, d, e, g, h, i)
MAPGLOBE_WIRE_FIELDS(globe_grids::PolarFrame, a, b, c, d, e, g)
MAPGLOBE_WIRE_FIELDS(globe_grids::CornerFrame, a, b)
MAPGLOBE_WIRE_FIELDS(globe_models::NodeMove, a, b, c, d)
MAPGLOBE_WIRE_FIELDS(globe_objects::Transform, a, b)
MAPGLOBE_WIRE_FIELDS(globe_objects::Pose, a, b, c, d, e, g)
MAPGLOBE_WIRE_FIELDS(globe_objects::PointSetItem, a, b, c, d, e, g, h, i, j, k, l, m)
MAPGLOBE_WIRE_FIELDS(globe_objects::LabelItem, a, b, c, d, e, g, h, i, j, k, l)
MAPGLOBE_WIRE_FIELDS(globe_objects::ShapeItem, a, b, c, d, e, g, h, i, j, k, l, m, n, o, p, q, r, s,
                     t, u, v, w)
MAPGLOBE_WIRE_FIELDS(globe_objects::MeshItem, a, b, c, d, e, g)
MAPGLOBE_WIRE_FIELDS(globe_objects::SphereItem, a, b, c, d, e, g, h, i, j, k, l, m, n, o, p, q)
MAPGLOBE_WIRE_FIELDS(globe_objects::ConeItem, a, b, c, d, e, g, h, i, j, k, l, m, n, o, p, q, r, s,
                     t, u, v, w, y, z)
MAPGLOBE_WIRE_FIELDS(globe_objects::ImageItem, a, b, c, d, e, g)
MAPGLOBE_WIRE_FIELDS(globe_objects::GridItem, a, b, c, d, e, g, h, i, j, k)
MAPGLOBE_WIRE_FIELDS(globe_objects::ModelItem, a, b, c, d, e, g, h, i, j, k, l, m, n)
MAPGLOBE_WIRE_FIELDS(globe_objects::Grid3DItem, a, b, c, d, e, g, h, i, j, k, l, m, n)
MAPGLOBE_WIRE_FIELDS(globe_scene::ViewState, a, b, c, d, e, g, h)
MAPGLOBE_WIRE_FIELDS(globe_stars::Star, a, b, c, d, e, g, h, i)
MAPGLOBE_WIRE_FIELDS(globe_stars::Catalogue, a, b)

#undef MAPGLOBE_WIRE_FIELDS

template <typename T, template <typename...> class Of>
inline constexpr bool is_a = false;
template <template <typename...> class Of, typename... A>
inline constexpr bool is_a<Of<A...>, Of> = true;
template <typename T>
inline constexpr bool is_span = false;
template <typename T>
inline constexpr bool is_span<std::span<T>> = true;
template <typename T>
inline constexpr bool is_array = std::is_array_v<T>;
template <typename T, std::size_t N>
inline constexpr bool is_array<std::array<T, N>> = true;
/// Copied as it lies in memory: numbers, and arrays of them.
template <typename T>
inline constexpr bool is_plain = std::is_arithmetic_v<T>;
template <>
inline constexpr bool is_plain<bool> = false;
template <typename T, std::size_t N>
inline constexpr bool is_plain<std::array<T, N>> = is_plain<T>;
template <typename T, std::size_t N>
inline constexpr bool is_plain<T[N]> = is_plain<T>;

class Writer {
public:
    Bytes bytes;

    void raw(const void* data, std::size_t size) {
        const auto* from = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), from, from + size);
    }
    void count(std::size_t n) {
        if (n > 0xffffffffu) {
            throw std::length_error("too much for one message");
        }
        put(static_cast<std::uint32_t>(n));
    }

    template <typename T>
    void put(const T& value) {
        if constexpr (is_plain<T>) {
            raw(&value, sizeof(T));
        } else if constexpr (std::is_same_v<T, bool>) {
            bytes.push_back(value ? 1 : 0);
        } else if constexpr (std::is_same_v<T, std::string>) {
            count(value.size());
            raw(value.data(), value.size());
        } else if constexpr (is_a<T, std::vector> || is_span<T>) {
            count(value.size());
            if constexpr (is_plain<std::remove_const_t<typename T::value_type>>) {
                raw(value.data(), value.size() * sizeof(typename T::value_type));
            } else {
                for (const auto& v : value) {
                    put(v);
                }
            }
        } else if constexpr (is_array<T>) {
            for (const auto& v : value) {
                put(v);
            }
        } else if constexpr (is_a<T, std::optional>) {
            put(value.has_value());
            if (value) {
                put(*value);
            }
        } else if constexpr (is_a<T, std::pair> || is_a<T, std::tuple>) {
            std::apply([this](const auto&... v) { (this->put(v), ...); }, value);
        } else if constexpr (is_a<T, std::map>) {
            count(value.size());
            for (const auto& [key, v] : value) {
                put(key);
                put(v);
            }
        } else if constexpr (is_a<T, std::variant>) {
            put(static_cast<std::uint8_t>(value.index()));
            std::visit([this](const auto& v) { this->put(v); }, value);
        } else if constexpr (std::is_same_v<T, globe_tiles::TileSet>) {
            put(value.name);
            put(globe_tiles::tile_set_entry(value));
            put(value.api_key); // never in the entry
        } else if constexpr (std::is_same_v<T, globe_heights::HeightSource>) {
            put(value.tile_set.name);
            put(value.tile_set.entry); // what it was read from
            put(value.tile_set.api_key);
        } else {
            Fields<T>::of(value, [this](const auto&... v) { (this->put(v), ...); });
        }
    }
};

/// Reads what a Writer wrote. Throws std::runtime_error when the bytes end too early or say
/// something that cannot be.
class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : left_(bytes) {}

    bool at_end() const { return left_.empty(); }
    std::span<const std::uint8_t> take(std::size_t size) {
        if (size > left_.size()) {
            throw std::runtime_error("a message ends too early");
        }
        const auto out = left_.first(size);
        left_ = left_.subspan(size);
        return out;
    }

    template <typename T>
    T get() {
        T value{};
        read(value);
        return value;
    }

    template <typename T>
    void read(T& value) {
        if constexpr (is_plain<T>) {
            std::memcpy(&value, take(sizeof(T)).data(), sizeof(T));
        } else if constexpr (std::is_same_v<T, bool>) {
            value = take(1)[0] != 0;
        } else if constexpr (std::is_same_v<T, std::string>) {
            const auto text = take(get<std::uint32_t>());
            value.assign(text.begin(), text.end());
        } else if constexpr (is_a<T, std::vector>) {
            using V = typename T::value_type;
            const std::size_t n = get<std::uint32_t>();
            if constexpr (is_plain<V>) {
                if (n > left_.size() / sizeof(V)) {
                    throw std::runtime_error("a message ends too early");
                }
                const auto data = take(n * sizeof(V));
                value.resize(n);
                if (n > 0) {
                    std::memcpy(value.data(), data.data(), data.size());
                }
            } else {
                if (n > left_.size()) { // each takes a byte or more
                    throw std::runtime_error("a message ends too early");
                }
                value.clear();
                for (std::size_t i = 0; i < n; ++i) {
                    value.push_back(get<V>());
                }
            }
        } else if constexpr (is_array<T>) {
            for (auto& v : value) {
                read(v);
            }
        } else if constexpr (is_a<T, std::optional>) {
            value.reset();
            if (get<bool>()) {
                value = get<typename T::value_type>();
            }
        } else if constexpr (is_a<T, std::pair> || is_a<T, std::tuple>) {
            std::apply([this](auto&... v) { (this->read(v), ...); }, value);
        } else if constexpr (is_a<T, std::map>) {
            value.clear();
            const std::size_t n = get<std::uint32_t>();
            for (std::size_t i = 0; i < n; ++i) {
                auto key = get<typename T::key_type>();
                value[std::move(key)] = get<typename T::mapped_type>();
            }
        } else if constexpr (is_a<T, std::variant>) {
            read_variant(value, get<std::uint8_t>(),
                         std::make_index_sequence<std::variant_size_v<T>>());
        } else if constexpr (std::is_same_v<T, globe_tiles::TileSet>) {
            const auto name = get<std::string>();
            value = globe_tiles::parse_tile_set(name, get<std::string>());
            read(value.api_key);
        } else if constexpr (std::is_same_v<T, globe_heights::HeightSource>) {
            const auto name = get<std::string>();
            value = globe_heights::parse_height_source(name, get<std::string>());
            read(value.tile_set.api_key);
        } else {
            Fields<T>::of(value, [this](auto&... v) { (this->read(v), ...); });
        }
    }

private:
    std::span<const std::uint8_t> left_;

    template <typename V, std::size_t... I>
    void read_variant(V& value, std::size_t index, std::index_sequence<I...>) {
        const bool known =
            ((index == I ? (value = get<std::variant_alternative_t<I, V>>(), true) : false) || ...);
        if (!known) {
            throw std::runtime_error("a message has an unknown kind of value");
        }
    }
};

} // namespace mapglobe::globe_wire
