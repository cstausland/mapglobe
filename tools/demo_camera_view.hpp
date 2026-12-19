// The satellite camera's view as the demo shows it (demo_sensor.hpp): its frame, drawn off
// the screen, with a border and the angle it looks to the side. Shared by the C++ demo and
// the snapshot tool.

#pragma once

#include <QColor>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QRectF>
#include <QString>
#include <cmath>

namespace mapglobe::demo {

/// The frame (device pixels, at ratio device pixels a logical one) with a border and where
/// the camera looks: `look` degrees to the right of the track (negative: to the left).
inline QImage camera_overlay(QImage image, double look, double ratio) {
    if (image.isNull()) {
        return image;
    }
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(255, 224, 102), 2.0 * ratio));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(
        QRectF(ratio, ratio, image.width() - 2.0 * ratio, image.height() - 2.0 * ratio));
    QFont font = painter.font();
    font.setPixelSize(static_cast<int>(std::lround(12.0 * ratio)));
    painter.setFont(font);
    const QString text = QStringLiteral("Camera: %1° %2 of the track")
                             .arg(std::abs(look), 0, 'f', 1)
                             .arg(look >= 0.0 ? QStringLiteral("right") : QStringLiteral("left"));
    const QRectF box(6.0 * ratio, 4.0 * ratio, image.width() - 12.0 * ratio, 18.0 * ratio);
    painter.setPen(QColor(0, 0, 0, 200));
    painter.drawText(box.translated(ratio, ratio), Qt::AlignLeft | Qt::AlignVCenter, text);
    painter.setPen(QColor(255, 255, 255));
    painter.drawText(box, Qt::AlignLeft | Qt::AlignVCenter, text);
    painter.end();
    return image;
}

} // namespace mapglobe::demo
