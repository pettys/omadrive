#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

class QLocalServer;

// Keeps Omadrive to one running copy per user. Two would share the index and
// the synced folders and undo each other's work, so a second launch hands its
// request (open the window, quit) to the copy already running and exits.
class Instance : public QObject {
    Q_OBJECT

public:
    // A socket in the user's runtime folder; the tests pass their own.
    explicit Instance(const QString &socketPath = {}, QObject *parent = nullptr);

    // Sends a request to the running copy; false when there is none.
    bool forward(const QStringList &request, int timeoutMs = 2000) const;
    // Becomes the running copy, taking over a socket a crashed one left.
    bool listen();
    QString socketPath() const { return m_path; }

signals:
    void requested(const QStringList &request);

private:
    QString m_path;
    QLocalServer *m_server = nullptr;
};
