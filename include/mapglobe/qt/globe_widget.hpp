// GlobeWidget: MapGlobe's 3D globe widget for C++.
//
// A thin shell over GlobeView: it turns Qt events into GlobeView calls and GlobeView's
// callbacks into Qt signals, named and typed as a 2D map widget's often are. The
// globe's API is GlobeView's (view()). It also shows the pointer shape and handles focus.

#pragma once

#include <mapglobe/qt/globe_view.hpp>

#include <QImage>
#include <QPoint>
#include <QRhiWidget>
#include <QString>
#include <QWidget>
#include <memory>

namespace mapglobe::qt {

class GlobeRhiWidget;

class GlobeWidget : public QWidget {
    Q_OBJECT

public:
    /// tiles_dir and tile_set_name: as GlobeView's. api: the graphics API, or Null for
    /// Qt's default (Direct3D 11 on Windows).
    explicit GlobeWidget(const QString& tiles_dir = {}, const QString& tile_set_name = {},
                         QWidget* parent = nullptr, QRhiWidget::Api api = QRhiWidget::Api::Null);
    ~GlobeWidget() override;

    /// The globe: layers, lines, objects, editing, the view (see GlobeView).
    GlobeView& view() { return *view_; }
    /// The GPU view inside (for focus, and grabs).
    QRhiWidget* rhi_widget();
    /// The current view as a QImage (renders a frame; tiles may still be loading). Needs a
    /// widget that has been shown: for headless use, set WA_DontShowOnScreen and show().
    QImage render_image();
    bool save_image(const QString& path);

Q_SIGNALS:
    void statusChanged(const QString& text);
    void viewChanged();
    /// object id or "", lon, lat, keyboard modifiers (Qt flags as an int).
    void doubleClicked(const QString& object_id, double lon, double lat, int modifiers);
    /// object id ("": none), lon, lat (NaN off the globe), the global position.
    void contextMenuRequested(const QString& object_id, double lon, double lat, QPoint position);
    void objectHovered(const QString& object_id); // "" when the cursor leaves the objects
    void objectClicked(const QString& object_id);
    void emptyClicked(double lon, double lat); // a click on no object (NaN off the globe)
    void pointHovered(const QString& object_id, int index);
    void pointClicked(const QString& object_id, int index, double lon, double lat);
    void handleDragged(const QString& handle_id, double lon, double lat);
    void handleReleased(const QString& handle_id, double lon, double lat);
    void handleClicked(const QString& handle_id);
    void handleDragRefused(const QString& handle_id);
    void rulerChanged();
    void rulerEnabledChanged(bool on);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    class Events;
    std::unique_ptr<GlobeView> view_;
    std::unique_ptr<Events> events_;
    GlobeRhiWidget* rhi_widget_;
};

} // namespace mapglobe::qt
