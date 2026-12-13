#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <functional>

#include "syncplan.h"

class Index;
class Rclone;
class QFileSystemWatcher;
class QTimer;

// One rclone transfer: progress from its JSON stats lines, and its outcome.
class Transfer : public QObject {
    Q_OBJECT

public:
    Transfer(const QString &program, const QStringList &args, QObject *parent = nullptr);
    void start();

signals:
    void progress(qint64 bytes, qint64 totalBytes, int files, int totalFiles);
    void done(bool ok, const QString &error);

private:
    QString m_program;
    QStringList m_args;
    QString m_lastError;
    QByteArray m_pending;
};

// One file that went up or down, as the activity log keeps it.
struct Activity {
    qint64 time = 0; // milliseconds since the epoch
    QString account, path;
    bool up = false;
};

// Activity close together in time, shown as one line: a file, or "4 files".
struct ActivityGroup {
    qint64 time = 0; // the newest file's
    bool up = false;
    int count = 0;
    QString account, path; // the newest file's
};

// Keeps the synced files and folders under ~/omadrive/<account>/ in step with
// OneDrive while the app is running.
class SyncEngine : public QObject {
    Q_OBJECT

public:
    struct Conflict {
        QString account, path;
        qint64 localTime = 0, remoteTime = 0;
    };

    SyncEngine(Index *index, Rclone *rclone, const QString &localRoot, QObject *parent = nullptr);

    QString localRoot() const { return m_localRoot; }
    QString localPath(const QString &account, const QString &path) const;

    // The sync root a path is under (itself or an ancestor), or a null string.
    QString rootFor(const QString &account, const QString &path) const;
    bool containsRoots(const QString &account, const QString &path) const;
    QStringList roots(const QString &account) const { return m_roots.value(account); }
    void addRoot(const QString &account, const QString &path);
    // Stops syncing a root and moves its local copy to the trash.
    bool removeRoot(const QString &account, const QString &path, QString *error);
    int localFileCount(const QString &account, const QString &path) const;

    // "synced", "pending", "partial", "conflict" or "".
    QString stateFor(const QString &account, const QString &path, bool dir) const;

    const QVector<Conflict> &conflicts() const { return m_conflicts; }
    void resolve(int conflict, bool keepLocal);

    // Runs a pass now, or right after the one running.
    void run();
    bool running() const { return m_running; }
    // What the running pass is doing, for the status bar to put in words.
    enum Phase { Idle, Planning, Downloading, Uploading, Deleting, Resolving };
    struct Progress {
        Phase phase = Idle;
        int files = 0, totalFiles = 0;
        qint64 bytes = 0, totalBytes = 0;
    };
    Progress progress() const { return m_progress; }
    QString lastError() const { return m_lastError; }
    // Deletions the last pass held back because there were too many at
    // once: a folder gone missing looks just like one emptied on purpose.
    int heldDeletions() const { return m_held; }
    QDateTime lastSynced() const { return m_lastSynced; }
    // Accounts whose index is complete; others are left alone, so a half-read
    // index never looks like files deleted on OneDrive.
    void setReady(const QSet<QString> &accounts) { m_ready = accounts; }

    // The local files under the synced roots, for the planner. Public for tests.
    static QHash<QString, FileStamp> scanLocal(const QString &accountRoot, const QString &root);

    // The files that went up or down, newest first.
    QVector<Activity> recentActivity(int limit = 200) const;
    // Groups activity, newest first, into blocks of three minutes from each
    // block's newest file, and each block into its uploads and downloads.
    static QVector<ActivityGroup> groupActivity(const QVector<Activity> &activity, int maxGroups,
                                                qint64 blockMs = 3 * 60 * 1000);

signals:
    void changed();          // roots, states, activity
    void conflictsChanged();
    void activityChanged();
    void passFinished(bool touchedRemote);
    void localChanged();

private:
    struct Job {
        std::function<void(std::function<void()>)> work;
    };
    void load();
    void pinLocalRoot();
    void plan();
    void next();
    void setPhase(Phase phase, int totalFiles = 0, qint64 totalBytes = 0);
    void saveBase(const QString &account, const QString &path, const BaseEntry &b);
    void dropBase(const QString &account, const QString &path);
    void addConflict(const QString &account, const SyncAction &a);
    void recordActivity(const QString &account, const QStringList &paths, bool up);
    void rewatch();
    void runTransfer(const QStringList &args, std::function<void(bool)> done);
    QString writeList(const QStringList &paths);

    Index *m_index;
    Rclone *m_rclone;
    QString m_localRoot;
    QHash<QString, QStringList> m_roots;
    QHash<QString, QHash<QString, BaseEntry>> m_base;
    QVector<Conflict> m_conflicts;
    QSet<QString> m_ready;
    QVector<Job> m_jobs;
    bool m_running = false;
    bool m_again = false;
    bool m_touchedRemote = false;
    int m_held = 0;
    Progress m_progress;
    QString m_lastError;
    QDateTime m_lastSynced;
    QFileSystemWatcher *m_watcher;
    QTimer *m_settle;
};
