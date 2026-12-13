// A picture for the demo's images (demo_objects.hpp, image_objects), drawn when first asked
// for into the temporary folder, so that no image file need be kept with the code. Shared by
// the C++ demo and the snapshot tool. Its top is marked (an arrow and "TOP"), its corners
// are clear (rounded), and its colours run from blue at the left to orange at the right.

#pragma once

#include <QColor>
#include <QDir>
#include <QFont>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QString>
#include <string>

namespace mapglobe::demo {

/// The picture's file (a PNG, 512 x 384 pixels), drawn the first time; empty if it could not
/// be saved.
inline std::string demo_picture_file() {
    static std::string path;
    if (!path.empty()) {
        return path;
    }
    const int width = 512;
    const int height = 384;
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath frame;
    frame.addRoundedRect(QRectF(2, 2, width - 4, height - 4), 48, 48);
    QLinearGradient across(0, 0, width, 0);
    across.setColorAt(0.0, QColor(40, 90, 200, 235));
    across.setColorAt(1.0, QColor(240, 140, 40, 235));
    painter.fillPath(frame, across);
    painter.setClipPath(frame);
    painter.setPen(QPen(QColor(255, 255, 255, 150), 2));
    for (int x = 64; x < width; x += 64) {
        painter.drawLine(x, 0, x, height);
    }
    for (int y = 64; y < height; y += 64) {
        painter.drawLine(0, y, width, y);
    }
    painter.setClipping(false);
    painter.setPen(QPen(QColor(20, 20, 20), 6));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(frame);
    // The top: an arrow pointing up, and its word
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255));
    painter.drawPolygon(QPolygonF({QPointF(width / 2.0, 30), QPointF(width / 2.0 + 50, 110),
                                   QPointF(width / 2.0 - 50, 110)}));
    painter.drawRect(QRectF(width / 2.0 - 16, 108, 32, 90));
    QFont font = painter.font();
    font.setPixelSize(64);
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(QColor(255, 255, 255));
    painter.drawText(QRectF(0, 220, width, 100), Qt::AlignCenter, QStringLiteral("TOP"));
    painter.end();
    const QString file = QDir::temp().filePath(QStringLiteral("mapglobe-demo-picture.png"));
    if (image.save(file)) {
        path = file.toStdString();
    }
    return path;
}

} // namespace mapglobe::demo
