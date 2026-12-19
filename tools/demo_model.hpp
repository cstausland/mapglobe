// The demo's models, written as .glb files (gltf_writer.hpp) into the temporary folder when
// first asked for, so that no model file need be kept with the code. Shared by the C++ demo
// and the snapshot tool.
//
// demo_model_file, for the model copies (demo_objects.hpp, model_objects): a launcher on
// tracks. Its body is textured (a PNG drawn here); its turret and its rail are named nodes
// that can be turned ("turret", "rail"); its canopy is seen through (blend); its lamp glows
// (emissive); its flag is one sheet seen from both sides (double-sided). It is about 6 m
// wide and 10 m long, its front (glTF's +Z) where the rail points.
//
// demo_aircraft_file, for the moving aircraft (demo_moving.hpp): a white aircraft, to be
// tinted, 15 m long and 17 m across its wings, its nose at +Z, its canopy seen through.

#pragma once

#include "gltf_writer.hpp"

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QString>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::demo {

/// The body's texture: a camouflage of blotches with a white band round it (PNG bytes).
inline std::vector<std::uint8_t> demo_model_texture() {
    QImage image(128, 128, QImage::Format_ARGB32);
    image.fill(QColor(92, 110, 66));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(58, 72, 42));
    for (const QRectF& r :
         {QRectF(6, 10, 50, 30), QRectF(70, 60, 44, 36), QRectF(20, 84, 36, 30)}) {
        painter.drawEllipse(r);
    }
    painter.setBrush(QColor(132, 126, 86));
    for (const QRectF& r :
         {QRectF(66, 8, 40, 26), QRectF(8, 52, 34, 22), QRectF(84, 104, 30, 20)}) {
        painter.drawEllipse(r);
    }
    painter.setBrush(QColor(235, 235, 225));
    painter.drawRect(QRectF(0, 44, 128, 8));
    painter.setPen(QPen(QColor(30, 30, 30), 3));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(1.5, 1.5, 125, 125)); // the faces' edges
    painter.end();
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return {bytes.begin(), bytes.end()};
}

/// A model written into the temporary folder as name (a .glb): its path, or empty if it
/// could not be saved.
inline std::string written_model(const gltf_writer::Model& model, const char* name) {
    const std::vector<std::uint8_t> bytes = gltf_writer::glb(model);
    const QString file = QDir::temp().filePath(QString::fromLatin1(name));
    QFile out(file);
    if (out.open(QIODevice::WriteOnly) &&
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size())) ==
            static_cast<qint64>(bytes.size())) {
        return file.toStdString();
    }
    return {};
}

/// The model's file (a .glb), written the first time; empty if it could not be saved.
inline std::string demo_model_file() {
    static std::string path;
    if (!path.empty()) {
        return path;
    }
    namespace gw = gltf_writer;
    gw::Model m;
    gw::Material paint;
    paint.image = 0;
    gw::Material steel;
    steel.base_colour = {0.42, 0.44, 0.47, 1.0};
    gw::Material rail;
    rail.base_colour = {0.78, 0.78, 0.74, 1.0};
    gw::Material glass;
    glass.base_colour = {0.35, 0.6, 0.95, 0.45};
    glass.alpha_mode = "BLEND";
    gw::Material lamp;
    lamp.base_colour = {1.0, 0.45, 0.15, 1.0};
    lamp.emissive = {1.0, 0.35, 0.08};
    gw::Material flag;
    flag.base_colour = {0.85, 0.08, 0.08, 1.0};
    flag.double_sided = true;
    m.materials = {paint, steel, rail, glass, lamp, flag};
    m.images = {demo_model_texture()};

    m.meshes.push_back(gw::box({6.0f, 1.5f, 10.0f}, {0.0f, 0.75f, 0.0f}, 0)); // the body
    m.meshes.push_back(gw::box({3.0f, 1.2f, 3.0f}, {0.0f, 0.6f, 0.0f}, 1));   // the turret
    m.meshes.push_back(gw::cylinder(0.35f, 6.0f, 16, 2));                     // the rail, along +Z
    m.meshes.push_back(gw::box({1.6f, 1.0f, 1.6f}, {0.0f, 0.5f, 0.0f}, 3));   // the canopy
    m.meshes.push_back(gw::box({0.5f, 0.5f, 0.5f}, {0.0f, 0.25f, 0.0f}, 4));  // the lamp
    m.meshes.push_back(gw::box({0.12f, 3.0f, 0.12f}, {0.0f, 1.5f, 0.0f}, 1)); // the pole
    // The flag: one sheet in x = 0, facing +X (anticlockwise seen from there)
    gw::Mesh sheet;
    sheet.material = 5;
    sheet.positions = {0.0f, 2.1f, 0.0f, 0.0f, 2.1f, -1.6f, 0.0f, 3.0f, -1.6f, 0.0f, 3.0f, 0.0f};
    sheet.normals = {1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0};
    sheet.indices = {0, 1, 2, 0, 2, 3};
    m.meshes.push_back(sheet);

    const auto node = [](const char* name, int mesh, std::array<double, 3> at,
                         std::vector<int> children = {}) {
        gw::Node n;
        n.name = name;
        n.mesh = mesh;
        n.translation = at;
        n.children = std::move(children);
        return n;
    };
    m.nodes = {node("body", 0, {0.0, 0.0, 0.0}, {1, 3, 5}),
               node("turret", 1, {0.0, 1.5, -1.0}, {2, 4}),
               node("rail", 2, {0.0, 0.9, -1.0}),
               node("canopy", 3, {1.8, 1.5, 3.2}),
               node("lamp", 4, {-1.0, 1.2, -1.0}),
               node("pole", 5, {-2.6, 1.5, -4.4}, {6}),
               node("flag", 6, {0.0, 0.0, 0.0})};
    m.roots = {0};

    path = written_model(m, "mapglobe-demo-launcher.glb");
    return path;
}

/// The aircraft's file (a .glb), written the first time; empty if it could not be saved.
inline std::string demo_aircraft_file() {
    static std::string path;
    if (!path.empty()) {
        return path;
    }
    namespace gw = gltf_writer;
    gw::Model m;
    gw::Material paint; // white: the tint gives each aircraft its colour
    paint.base_colour = {0.95, 0.95, 0.95, 1.0};
    gw::Material dark;
    dark.base_colour = {0.25, 0.25, 0.28, 1.0};
    gw::Material glass;
    glass.base_colour = {0.3, 0.45, 0.6, 0.55};
    glass.alpha_mode = "BLEND";
    m.materials = {paint, dark, glass};
    m.meshes.push_back(gw::cylinder(0.9f, 15.0f, 20, 0));                     // the fuselage
    m.meshes.push_back(gw::box({17.0f, 0.25f, 2.6f}, {0.0f, 0.0f, 0.0f}, 0)); // the wings
    m.meshes.push_back(gw::box({6.0f, 0.2f, 1.4f}, {0.0f, 0.0f, 0.0f}, 0));   // the tail
    m.meshes.push_back(gw::box({0.2f, 2.6f, 1.8f}, {0.0f, 1.3f, 0.0f}, 1));   // the fin
    m.meshes.push_back(gw::box({0.9f, 0.6f, 2.2f}, {0.0f, 0.3f, 0.0f}, 2));   // the canopy
    const auto node = [](const char* name, int mesh, std::array<double, 3> at) {
        gw::Node n;
        n.name = name;
        n.mesh = mesh;
        n.translation = at;
        return n;
    };
    m.nodes = {node("aircraft", -1, {0.0, 0.0, 0.0}), node("fuselage", 0, {0.0, 0.0, -7.5}),
               node("wings", 1, {0.0, 0.0, 0.8}),     node("tail", 2, {0.0, 0.3, -6.5}),
               node("fin", 3, {0.0, 0.5, -6.6}),      node("canopy", 4, {0.0, 0.7, 4.2})};
    m.nodes[0].children = {1, 2, 3, 4, 5};
    m.roots = {0};
    path = written_model(m, "mapglobe-demo-aircraft.glb");
    return path;
}

/// The satellite's file (a .glb): a body in gold foil, two solar panels and a camera under
/// it (glTF's -Y); written the first time, empty if it could not be saved.
inline std::string demo_satellite_file() {
    static std::string path;
    if (!path.empty()) {
        return path;
    }
    namespace gw = gltf_writer;
    gw::Model m;
    gw::Material foil;
    foil.base_colour = {0.85, 0.66, 0.25, 1.0};
    gw::Material panel;
    panel.base_colour = {0.08, 0.12, 0.35, 1.0};
    gw::Material dark;
    dark.base_colour = {0.15, 0.15, 0.17, 1.0};
    m.materials = {foil, panel, dark};
    m.meshes.push_back(gw::box({1.6f, 1.6f, 2.4f}, {0.0f, 0.0f, 0.0f}, 0));   // the body
    m.meshes.push_back(gw::box({5.0f, 0.06f, 1.6f}, {0.0f, 0.0f, 0.0f}, 1));  // a panel
    m.meshes.push_back(gw::box({0.6f, 0.5f, 0.6f}, {0.0f, -0.25f, 0.0f}, 2)); // the camera
    const auto node = [](const char* name, int mesh, std::array<double, 3> at) {
        gw::Node n;
        n.name = name;
        n.mesh = mesh;
        n.translation = at;
        return n;
    };
    m.nodes = {node("satellite", 0, {0.0, 0.0, 0.0}), node("left panel", 1, {3.4, 0.4, 0.0}),
               node("right panel", 1, {-3.4, 0.4, 0.0}), node("camera", 2, {0.0, -0.8, 0.4})};
    m.nodes[0].children = {1, 2, 3};
    m.roots = {0};
    path = written_model(m, "mapglobe-demo-satellite.glb");
    return path;
}

} // namespace mapglobe::demo
