#pragma once

#include <QObject>

class QQuickItem;

// Gears a mouse wheel to a view's rows. Qt's views turn each wheel notch into
// pixels, so a view of tall rows (the preview grid) crawls where a list of
// short ones flies. This scales each notch by the view's "wheelGear" property
// on its way in, and leaves the rest to the view's own scrolling: its
// momentum, its speeding up for a fast spin. Touchpads, which give pixels to
// follow the fingers, are left alone.
class WheelGear : public QObject {
    Q_OBJECT
public:
    static void install(QQuickItem *view);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    explicit WheelGear(QObject *parent) : QObject(parent) {}
    bool m_sending = false;
};
