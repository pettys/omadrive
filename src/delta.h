#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>

#include "rclone.h"

class Index;
class QNetworkAccessManager;
class QNetworkReply;

// Keeps the index in step with OneDrive through Microsoft Graph's delta feed:
// the first run lists every item once, and each run after it asks only for
// what changed since the link the last one ended with.
class Delta : public QObject {
    Q_OBJECT

public:
    Delta(Index *index, Rclone *rclone, QObject *parent = nullptr);

    void refresh(const QString &account);
    bool busy(const QString &account) const { return m_runs.contains(account); }
    bool anyBusy() const { return !m_runs.isEmpty(); }

    // Applies one page of the feed to the index, collecting the ids it saw;
    // returns how many items it changed. Public so the tests can feed it.
    static int applyPage(Index &index, int account, const QJsonObject &page, QSet<QString> *seen);

signals:
    void progress(const QString &account, int items, bool full);
    void finished(const QString &account, int changes, const QString &error);

private:
    struct Run {
        QString account;
        QString token;
        QString url;
        bool full = false;
        bool resumed = false; // picked up an unfinished first listing
        QElapsedTimer sinceRebuild;
        bool refreshedToken = false;
        int retries = 0;
        int changes = 0;
        int pages = 0;
        QSet<QString> seen;
    };
    void start(Run *run);
    void fetch(Run *run);
    void handle(Run *run, QNetworkReply *reply);
    void finish(Run *run, const QString &error);

    Index *m_index;
    Rclone *m_rclone;
    QNetworkAccessManager *m_net;
    QHash<QString, Run *> m_runs;
};
