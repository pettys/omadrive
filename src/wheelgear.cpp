#include "wheelgear.h"

#include <QCoreApplication>
#include <QQuickItem>
#include <QWheelEvent>

void WheelGear::install(QQuickItem *view) {
    if (view && !view->findChild<WheelGear *>(QString(), Qt::FindDirectChildrenOnly))
        view->installEventFilter(new WheelGear(view));
}

bool WheelGear::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() != QEvent::Wheel || m_sending)
        return false;
    auto *wheel = static_cast<QWheelEvent *>(event);
    const double gear = watched->property("wheelGear").toDouble();
    // A touchpad's pixels, or no gearing to do: as it came.
    if (!wheel->pixelDelta().isNull() || gear <= 0 || qFuzzyCompare(gear, 1.0))
        return false;
    QWheelEvent geared(wheel->position(), wheel->globalPosition(), wheel->pixelDelta(),
                       (QPointF(wheel->angleDelta()) * gear).toPoint(), wheel->buttons(),
                       wheel->modifiers(), wheel->phase(), wheel->inverted(), wheel->source(),
                       wheel->pointingDevice());
    geared.setTimestamp(wheel->timestamp());
    m_sending = true;
    QCoreApplication::sendEvent(watched, &geared);
    m_sending = false;
    wheel->setAccepted(geared.isAccepted());
    return true;
}
