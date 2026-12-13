#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/qt/globe_widget.hpp>

#include <QCloseEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <map>
#include <rhi/qrhi.h>

namespace mapglobe::qt {

namespace gcam = globe_camera;

namespace {

int globe_button(Qt::MouseButton button) {
    switch (button) {
    case Qt::LeftButton:
        return gcam::BUTTON_LEFT;
    case Qt::RightButton:
        return gcam::BUTTON_RIGHT;
    case Qt::MiddleButton:
        return gcam::BUTTON_MIDDLE;
    default:
        return 0;
    }
}

int globe_modifiers(Qt::KeyboardModifiers modifiers) {
    int result = 0;
    if (modifiers & Qt::ShiftModifier) {
        result |= gcam::MOD_SHIFT;
    }
    if (modifiers & Qt::ControlModifier) {
        result |= gcam::MOD_CTRL;
    }
    if (modifiers & Qt::AltModifier) {
        result |= gcam::MOD_ALT;
    }
    return result;
}

/// globe_camera MOD_* -> Qt keyboard modifier flags as an int (as MapWidget sends them).
int qt_modifier_flags(int modifiers) {
    int flags = 0;
    if (modifiers & gcam::MOD_SHIFT) {
        flags |= Qt::ShiftModifier;
    }
    if (modifiers & gcam::MOD_CTRL) {
        flags |= Qt::ControlModifier;
    }
    if (modifiers & gcam::MOD_ALT) {
        flags |= Qt::AltModifier;
    }
    return flags;
}

std::string key_name(int key) {
    static const std::map<int, std::string> names = {
        {Qt::Key_Left, "Left"},   {Qt::Key_Right, "Right"},   {Qt::Key_Up, "Up"},
        {Qt::Key_Down, "Down"},   {Qt::Key_Plus, "Plus"},     {Qt::Key_Equal, "Plus"},
        {Qt::Key_Minus, "Minus"}, {Qt::Key_PageUp, "PageUp"}, {Qt::Key_PageDown, "PageDown"},
        {Qt::Key_N, "N"},         {Qt::Key_U, "U"},           {Qt::Key_R, "R"},
        {Qt::Key_L, "L"},         {Qt::Key_T, "T"},           {Qt::Key_Escape, "Escape"}};
    const auto it = names.find(key);
    return it == names.end() ? std::string() : it->second;
}

QString qs(const std::string& text) {
    return QString::fromStdString(text);
}

} // namespace

/// The GPU view: hands GlobeView its frames and events. Owner: GlobeWidget.
class GlobeRhiWidget : public QRhiWidget {
public:
    GlobeRhiWidget(GlobeView& view, QWidget* parent) : QRhiWidget(parent), view_(view) {
        setSampleCount(4);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

    void show_shape(const std::string& shape) {
        if (shape == "move") {
            setCursor(Qt::SizeAllCursor);
        } else if (shape == "point") {
            setCursor(Qt::PointingHandCursor);
        } else if (shape == "cross") {
            setCursor(Qt::CrossCursor);
        } else {
            unsetCursor();
        }
    }

protected:
    void initialize(QRhiCommandBuffer*) override {
        view_.set_device_pixel_ratio(devicePixelRatioF());
        view_.initialize(rhi(), renderTarget(), sampleCount(), width(), height());
    }
    void render(QRhiCommandBuffer* cb) override { view_.render(cb, renderTarget()); }
    void releaseResources() override { view_.release_resources(); }

    void mousePressEvent(QMouseEvent* event) override {
        const int button = globe_button(event->button());
        const int modifiers = globe_modifiers(event->modifiers());
        const QPointF p = event->position();
        const bool taken = view_.press(p.x(), p.y(), button, modifiers);
        if (!taken && button == gcam::BUTTON_LEFT && modifiers == 0) {
            setCursor(Qt::ClosedHandCursor);
        }
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        const QPointF p = event->position();
        view_.move(p.x(), p.y());
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        const QPointF p = event->position();
        view_.release(p.x(), p.y(), globe_button(event->button()),
                      globe_modifiers(event->modifiers()));
        show_shape(view_.pointer_shape());
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        const QPointF p = event->position();
        view_.double_click(p.x(), p.y(), globe_button(event->button()),
                           globe_modifiers(event->modifiers()));
    }
    void wheelEvent(QWheelEvent* event) override {
        int delta = event->angleDelta().y();
        if (delta == 0) {
            delta = event->angleDelta().x();
        }
        const QPointF p = event->position();
        view_.wheel(p.x(), p.y(), delta, globe_modifiers(event->modifiers()));
        event->accept();
    }
    void keyPressEvent(QKeyEvent* event) override {
        const std::string name = key_name(event->key());
        if (!name.empty() && view_.key(name, globe_modifiers(event->modifiers()))) {
            event->accept();
            return;
        }
        QRhiWidget::keyPressEvent(event);
    }
    void leaveEvent(QEvent* event) override {
        view_.leave();
        QRhiWidget::leaveEvent(event);
    }

private:
    GlobeView& view_;
};

/// GlobeView's callbacks as the widget's signals.
class GlobeWidget::Events : public GlobeViewListener {
public:
    explicit Events(GlobeWidget& widget) : w_(widget) {}

    void update_requested() override { w_.rhi_widget_->update(); }
    void status_changed(const std::string& text) override { Q_EMIT w_.statusChanged(qs(text)); }
    void view_changed() override { Q_EMIT w_.viewChanged(); }
    void context_menu_requested(const std::string& object_id, double lon, double lat, double x,
                                double y) override {
        const QPoint position =
            w_.rhi_widget_->mapToGlobal(QPoint(static_cast<int>(x), static_cast<int>(y)));
        Q_EMIT w_.contextMenuRequested(qs(object_id), lon, lat, position);
    }
    void double_clicked(const std::string& object_id, double lon, double lat,
                        int modifiers) override {
        Q_EMIT w_.doubleClicked(qs(object_id), lon, lat, qt_modifier_flags(modifiers));
    }
    void empty_clicked(double lon, double lat) override { Q_EMIT w_.emptyClicked(lon, lat); }
    void object_hovered(const std::string& object_id) override {
        Q_EMIT w_.objectHovered(qs(object_id));
    }
    void object_clicked(const std::string& object_id) override {
        Q_EMIT w_.objectClicked(qs(object_id));
    }
    void point_hovered(const std::string& object_id, long long index) override {
        Q_EMIT w_.pointHovered(qs(object_id), static_cast<int>(index));
    }
    void point_clicked(const std::string& object_id, long long index, double lon,
                       double lat) override {
        Q_EMIT w_.pointClicked(qs(object_id), static_cast<int>(index), lon, lat);
    }
    void handle_dragged(const std::string& handle_id, double lon, double lat) override {
        Q_EMIT w_.handleDragged(qs(handle_id), lon, lat);
    }
    void handle_released(const std::string& handle_id, double lon, double lat) override {
        Q_EMIT w_.handleReleased(qs(handle_id), lon, lat);
    }
    void handle_clicked(const std::string& handle_id) override {
        Q_EMIT w_.handleClicked(qs(handle_id));
    }
    void handle_drag_refused(const std::string& handle_id) override {
        Q_EMIT w_.handleDragRefused(qs(handle_id));
    }
    void ruler_changed() override { Q_EMIT w_.rulerChanged(); }
    void ruler_enabled_changed(bool on) override { Q_EMIT w_.rulerEnabledChanged(on); }
    void pointer_shape(const std::string& shape) override { w_.rhi_widget_->show_shape(shape); }

private:
    GlobeWidget& w_;
};

GlobeWidget::GlobeWidget(const QString& tiles_dir, const QString& tile_set_name, QWidget* parent,
                         QRhiWidget::Api api)
    : QWidget(parent), view_(std::make_unique<GlobeView>(tiles_dir, tile_set_name)),
      events_(std::make_unique<Events>(*this)) {
    rhi_widget_ = new GlobeRhiWidget(*view_, this);
    if (api != QRhiWidget::Api::Null) {
        rhi_widget_->setApi(api);
    }
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(rhi_widget_);
    view_->set_listener(events_.get());
    view_->set_device_pixel_ratio(devicePixelRatioF());
}

GlobeWidget::~GlobeWidget() {
    // GlobeView goes first, while the QRhi is still there for its resources; the GPU view,
    // a child, after it (QWidget deletes children before the window's QRhi).
    view_->set_listener(nullptr);
}

QRhiWidget* GlobeWidget::rhi_widget() {
    return rhi_widget_;
}

QImage GlobeWidget::render_image() {
    return rhi_widget_->grabFramebuffer();
}

bool GlobeWidget::save_image(const QString& path) {
    return render_image().save(path);
}

void GlobeWidget::closeEvent(QCloseEvent* event) {
    view_->shutdown();
    QWidget::closeEvent(event);
}

} // namespace mapglobe::qt
