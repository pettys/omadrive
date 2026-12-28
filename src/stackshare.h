#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include "stacks.h"

class Index;
class Rclone;
class QTimer;

// Keeps the choices about stacks in a small JSON file on each OneDrive
// account, so other computers have them too. The database here is what
// Omadrive works from; the file is only how computers tell each other.
//
// Saving reads the file, merges it with the choices here and, when the file
// lacks any of them, writes the merged whole back. Two computers saving at the
// same moment can overwrite one another's file, but the one that lost out sees
// the file change, finds its choices missing, and writes them again.
class StackShare : public QObject {
    Q_OBJECT

public:
    // remotePath: where the file goes in each account; empty shares nothing.
    // scratchDir: where it is written before it goes up.
    StackShare(Index *index, Stacks *stacks, Rclone *rclone, const QString &remotePath, const QString &scratchDir,
               QObject *parent = nullptr);

    // After OneDrive was checked: shares what is waiting, and takes in the
    // file when it changed there.
    void check(const QString &account);
    void setDelay(int ms);
    bool busy() const { return !m_running.isEmpty(); }
    bool waiting(const QString &account) const { return m_waiting.contains(account); }

    static QByteArray write(const StackChoices &choices);
    // Damaged: not a file of ours at all. Newer: from a later Omadrive, whose
    // file must be left as it is.
    enum Reading { Read, Damaged, Newer };
    static Reading read(const QByteArray &json, StackChoices *choices);

signals:
    void failed(const QString &error);

private:
    void share(const QString &account);
    void upload(const QString &account, const QString &stamp);
    void finish(const QString &account, const QString &stamp, const QString &error);
    void setWaiting(const QString &account, bool waiting);
    QString stamp(const QString &account) const;
    QString meta(const QString &key) const;
    void setMeta(const QString &key, const QString &value);

    Index *m_index;
    Stacks *m_stacks;
    Rclone *m_rclone;
    QString m_remotePath, m_scratchDir;
    QTimer *m_soon;
    QSet<QString> m_waiting; // accounts with choices made here to share
    QSet<QString> m_running;
    QHash<QString, int> m_made; // choices made here, counted, per account
    bool m_failing = false;
};
