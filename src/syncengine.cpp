#include "syncengine.h"

#include <QDir>
#include <QDirIterator>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include "index.h"
#include "rclone.h"

// ---- Transfer ---------------------------------------------------------------

Transfer::Transfer(const QString &program, const QStringList &args, QObject *parent)
    : QObject(parent), m_program(program), m_args(args) {}

void Transfer::start() {
    auto *process = new QProcess(this);
    auto *locker = new QEventLoopLocker;
    connect(process, &QProcess::readyReadStandardError, this, [this, process] {
        m_pending += process->readAllStandardError();
        qsizetype newline;
        while ((newline = m_pending.indexOf('\n')) >= 0) {
            const QByteArray line = m_pending.left(newline);
            m_pending.remove(0, newline + 1);
            const QJsonObject entry = QJsonDocument::fromJson(line).object();
            if (entry.isEmpty()) {
                if (!line.trimmed().isEmpty())
                    m_lastError = QString::fromUtf8(line).trimmed();
                continue;
            }
            if (entry.contains("stats")) {
                const QJsonObject s = entry.value("stats").toObject();
                emit progress(qint64(s.value("bytes").toDouble()), qint64(s.value("totalBytes").toDouble()),
                              s.value("transfers").toInt(), s.value("totalTransfers").toInt());
            } else if (entry.value("level").toString() == "error") {
                m_lastError = entry.value("msg").toString().trimmed();
            }
        }
    });
    connect(process, &QProcess::finished, this, [this, process, locker](int code, QProcess::ExitStatus status) {
        const bool ok = status == QProcess::NormalExit && code == 0;
        emit done(ok, ok ? QString() : (m_lastError.isEmpty() ? QStringLiteral("rclone exited with %1").arg(code) : m_lastError));
        process->deleteLater();
        delete locker;
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, locker](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        emit done(false, process->errorString());
        process->deleteLater();
        delete locker;
    });
    process->start(m_program, m_args + QStringList{"--use-json-log", "--stats", "1s", "--stats-log-level", "NOTICE"});
}

// ---- SyncEngine -------------------------------------------------------------

namespace {

FileStamp stamp(const QFileInfo &info) {
    return {info.lastModified(QTimeZone::UTC).toMSecsSinceEpoch(), info.size()};
}

bool under(const QString &path, const QString &root) {
    return root.isEmpty() || path == root || path.startsWith(root + '/');
}

} // namespace

SyncEngine::SyncEngine(Index *index, Rclone *rclone, const QString &localRoot, QObject *parent)
    : QObject(parent), m_index(index), m_rclone(rclone), m_localRoot(localRoot),
      m_watcher(new QFileSystemWatcher(this)), m_settle(new QTimer(this)) {
    // Saving a file is often several writes and a rename: wait for it to
    // settle before syncing it.
    m_settle->setSingleShot(true);
    m_settle->setInterval(2500);
    connect(m_settle, &QTimer::timeout, this, &SyncEngine::localChanged);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, m_settle, qOverload<>(&QTimer::start));
    connect(m_watcher, &QFileSystemWatcher::fileChanged, m_settle, qOverload<>(&QTimer::start));
    load();
    rewatch();
}

QString SyncEngine::localPath(const QString &account, const QString &path) const {
    return m_localRoot + '/' + account + (path.isEmpty() ? QString() : '/' + path);
}

void SyncEngine::load() {
    QSqlQuery q(m_index->db());
    q.exec("SELECT account, path FROM roots");
    while (q.next())
        m_roots[q.value(0).toString()].append(q.value(1).toString());
    q.exec("SELECT account, path, rmtime, rsize, lmtime, lsize, confirmed FROM base");
    while (q.next()) {
        BaseEntry b;
        b.remote = {q.value(2).toLongLong(), q.value(3).toLongLong()};
        b.local = {q.value(4).toLongLong(), q.value(5).toLongLong()};
        b.confirmed = q.value(6).toBool();
        m_base[q.value(0).toString()].insert(q.value(1).toString(), b);
    }
    q.exec("SELECT account, path, lmtime, rmtime FROM conflicts ORDER BY account, path");
    while (q.next())
        m_conflicts.append({q.value(0).toString(), q.value(1).toString(), q.value(2).toLongLong(), q.value(3).toLongLong()});

    // The synced copies stay where the first sync put them, whatever HOME or
    // the defaults say now: a different HOME would otherwise show an empty
    // folder, and an empty folder looks like every file deleted.
    q.exec("SELECT value FROM meta WHERE key = 'local_root'");
    if (q.next() && !q.value(0).toString().isEmpty())
        m_localRoot = q.value(0).toString();
    else if (!m_roots.isEmpty() && QFileInfo(m_localRoot).isDir())
        pinLocalRoot();
}

void SyncEngine::pinLocalRoot() {
    QSqlQuery q(m_index->db());
    q.prepare("INSERT OR REPLACE INTO meta(key, value) VALUES('local_root', ?)");
    q.addBindValue(QFileInfo(m_localRoot).absoluteFilePath());
    q.exec();
}

QString SyncEngine::rootFor(const QString &account, const QString &path) const {
    for (const QString &root : m_roots.value(account))
        if (under(path, root))
            return root;
    return QString();
}

bool SyncEngine::containsRoots(const QString &account, const QString &path) const {
    for (const QString &root : m_roots.value(account))
        if (path.isEmpty() || root.startsWith(path + '/'))
            return true;
    return false;
}

void SyncEngine::addRoot(const QString &account, const QString &path) {
    if (!rootFor(account, path).isNull())
        return;
    QStringList &roots = m_roots[account];
    QSqlQuery q(m_index->db());
    // A folder that takes in roots already synced inside it replaces them.
    for (qsizetype i = roots.size() - 1; i >= 0; --i)
        if (under(roots[i], path)) {
            q.prepare("DELETE FROM roots WHERE account = ? AND path = ?");
            q.addBindValue(account);
            q.addBindValue(roots[i]);
            q.exec();
            roots.removeAt(i);
        }
    roots.append(path);
    QSqlQuery pinned(m_index->db());
    pinned.exec("SELECT value FROM meta WHERE key = 'local_root'");
    if (!pinned.next())
        pinLocalRoot();
    q.prepare("INSERT OR REPLACE INTO roots(account, path) VALUES(?, ?)");
    q.addBindValue(account);
    q.addBindValue(path);
    q.exec();

    const int node = m_index->find(m_index->accountIndex(account), path);
    const bool dir = node >= 0 && m_index->node(node).dir;
    QDir().mkpath(dir ? localPath(account, path) : QFileInfo(localPath(account, path)).absolutePath());
    rewatch();
    emit changed();
    run();
}

bool SyncEngine::removeRoot(const QString &account, const QString &path, QString *error) {
    const QString local = localPath(account, path);
    if (QFileInfo::exists(local) && !QFile::moveToTrash(local)) {
        if (error)
            *error = local;
        return false;
    }
    m_roots[account].removeAll(path);
    QSqlQuery q(m_index->db());
    q.prepare("DELETE FROM roots WHERE account = ? AND path = ?");
    q.addBindValue(account);
    q.addBindValue(path);
    q.exec();
    const QStringList paths = m_base.value(account).keys();
    for (const QString &p : paths)
        if (under(p, path))
            dropBase(account, p);
    bool conflictsGone = false;
    for (qsizetype i = m_conflicts.size() - 1; i >= 0; --i)
        if (m_conflicts[i].account == account && under(m_conflicts[i].path, path)) {
            q.prepare("DELETE FROM conflicts WHERE account = ? AND path = ?");
            q.addBindValue(account);
            q.addBindValue(m_conflicts[i].path);
            q.exec();
            m_conflicts.removeAt(i);
            conflictsGone = true;
        }
    rewatch();
    emit changed();
    if (conflictsGone)
        emit conflictsChanged();
    return true;
}

int SyncEngine::localFileCount(const QString &account, const QString &path) const {
    const QString local = localPath(account, path);
    const QFileInfo info(local);
    if (!info.exists())
        return 0;
    if (!info.isDir())
        return 1;
    int count = 0;
    for (QDirIterator it(local, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
         it.hasNext(); it.next())
        ++count;
    return count;
}

QString SyncEngine::stateFor(const QString &account, const QString &path, bool dir) const {
    for (const Conflict &c : m_conflicts)
        if (c.account == account && (c.path == path || (dir && under(c.path, path))))
            return "conflict";
    if (!rootFor(account, path).isNull()) {
        if (dir)
            return "synced";
        return m_base.value(account).contains(path) ? "synced" : "pending";
    }
    if (dir && containsRoots(account, path))
        return "partial";
    return QString();
}

QHash<QString, FileStamp> SyncEngine::scanLocal(const QString &accountRoot, const QString &root) {
    QHash<QString, FileStamp> files;
    const QString base = root.isEmpty() ? accountRoot : accountRoot + '/' + root;
    const QFileInfo info(base);
    if (!info.exists())
        return files;
    if (!info.isDir()) {
        files.insert(root, stamp(info));
        return files;
    }
    const QDir dir(base);
    for (QDirIterator it(base, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
         it.hasNext();) {
        it.next();
        const QFileInfo file = it.fileInfo();
        // rclone downloads into a .partial file and renames it when done.
        if (file.fileName().endsWith(".partial") || file.isSymLink())
            continue;
        const QString relative = dir.relativeFilePath(file.filePath());
        files.insert(root.isEmpty() ? relative : root + '/' + relative, stamp(file));
    }
    return files;
}

void SyncEngine::saveBase(const QString &account, const QString &path, const BaseEntry &b) {
    m_base[account].insert(path, b);
    QSqlQuery q(m_index->db());
    q.prepare("INSERT OR REPLACE INTO base(account, path, rmtime, rsize, lmtime, lsize, confirmed) VALUES(?,?,?,?,?,?,?)");
    q.addBindValue(account);
    q.addBindValue(path);
    q.addBindValue(b.remote.mtime);
    q.addBindValue(b.remote.size);
    q.addBindValue(b.local.mtime);
    q.addBindValue(b.local.size);
    q.addBindValue(b.confirmed ? 1 : 0);
    q.exec();
}

void SyncEngine::dropBase(const QString &account, const QString &path) {
    m_base[account].remove(path);
    QSqlQuery q(m_index->db());
    q.prepare("DELETE FROM base WHERE account = ? AND path = ?");
    q.addBindValue(account);
    q.addBindValue(path);
    q.exec();
}

void SyncEngine::addConflict(const QString &account, const SyncAction &a) {
    for (const Conflict &c : m_conflicts)
        if (c.account == account && c.path == a.path)
            return;
    m_conflicts.append({account, a.path, a.local.mtime, a.remote.mtime});
    QSqlQuery q(m_index->db());
    q.prepare("INSERT OR REPLACE INTO conflicts(account, path, lmtime, rmtime) VALUES(?,?,?,?)");
    q.addBindValue(account);
    q.addBindValue(a.path);
    q.addBindValue(a.local.mtime);
    q.addBindValue(a.remote.mtime);
    q.exec();
}

void SyncEngine::recordActivity(const QString &account, const QStringList &paths, bool up) {
    if (paths.isEmpty())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlDatabase &db = m_index->db();
    db.transaction();
    QSqlQuery q(db);
    q.prepare("INSERT INTO activity(time, account, path, up) VALUES(?,?,?,?)");
    for (const QString &p : paths) {
        q.addBindValue(now);
        q.addBindValue(account);
        q.addBindValue(p);
        q.addBindValue(up ? 1 : 0);
        q.exec();
    }
    // A month of it is plenty for a list of recent files.
    q.prepare("DELETE FROM activity WHERE time < ?");
    q.addBindValue(now - qint64(30) * 24 * 3600 * 1000);
    q.exec();
    db.commit();
    emit activityChanged();
}

QVector<Activity> SyncEngine::recentActivity(int limit) const {
    QVector<Activity> list;
    QSqlQuery q(m_index->db());
    q.prepare("SELECT time, account, path, up FROM activity ORDER BY time DESC, rowid DESC LIMIT ?");
    q.addBindValue(limit);
    q.exec();
    while (q.next())
        list.append({q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString(), q.value(3).toBool()});
    return list;
}

QVector<ActivityGroup> SyncEngine::groupActivity(const QVector<Activity> &activity, int maxGroups, qint64 blockMs) {
    QVector<ActivityGroup> groups;
    qsizetype i = 0;
    while (i < activity.size() && groups.size() < maxGroups) {
        // A block runs from its newest file back three minutes; within it,
        // uploads and downloads are a line each, the newer one first.
        const qint64 start = activity[i].time;
        ActivityGroup up, down;
        up.up = true;
        for (; i < activity.size() && start - activity[i].time <= blockMs; ++i) {
            ActivityGroup &g = activity[i].up ? up : down;
            if (g.count++ == 0) {
                g.time = activity[i].time;
                g.account = activity[i].account;
                g.path = activity[i].path;
            }
        }
        const bool upFirst = up.count > 0 && (down.count == 0 || up.time >= down.time);
        for (const ActivityGroup &g : upFirst ? QVector<ActivityGroup>{up, down} : QVector<ActivityGroup>{down, up})
            if (g.count > 0 && groups.size() < maxGroups)
                groups.append(g);
    }
    return groups;
}

void SyncEngine::setPhase(Phase phase, int totalFiles, qint64 totalBytes) {
    m_progress = {phase, 0, totalFiles, 0, totalBytes};
    emit changed();
}

QString SyncEngine::writeList(const QStringList &paths) {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(dir);
    const QString path = dir + "/list-" + QUuid::createUuid().toString(QUuid::Id128) + ".txt";
    QFile file(path);
    if (file.open(QIODevice::WriteOnly))
        file.write(paths.join('\n').toUtf8() + '\n');
    return path;
}

void SyncEngine::runTransfer(const QStringList &args, std::function<void(bool)> done) {
    auto *t = new Transfer(m_rclone->program(), args, this);
    connect(t, &Transfer::progress, this, [this](qint64 bytes, qint64 totalBytes, int files, int totalFiles) {
        m_progress.bytes = bytes;
        m_progress.totalBytes = qMax(totalBytes, m_progress.totalBytes);
        m_progress.files = files;
        m_progress.totalFiles = qMax(totalFiles, m_progress.totalFiles);
        emit changed();
    });
    connect(t, &Transfer::done, this, [this, t, done](bool ok, const QString &error) {
        if (!ok)
            m_lastError = error;
        t->deleteLater();
        done(ok);
    });
    t->start();
}

void SyncEngine::run() {
    if (m_running) {
        m_again = true;
        return;
    }
    m_running = true;
    m_touchedRemote = false;
    m_lastError.clear();
    m_held = 0;
    plan();
    next();
}

void SyncEngine::plan() {
    setPhase(Planning);
    bool conflictsAdded = false;
    for (auto rit = m_roots.cbegin(); rit != m_roots.cend(); ++rit) {
        const QString account = rit.key();
        const QStringList roots = rit.value();
        if (roots.isEmpty() || !m_ready.contains(account))
            continue;
        const int acc = m_index->accountIndex(account);
        const QString accountRoot = localPath(account, QString());

        QHash<QString, FileStamp> remote, local;
        QHash<QString, BaseEntry> base;
        QStringList missing;
        for (const QString &root : roots) {
            // Checked before the folders below are made: a synced folder or
            // file that isn't here at all was never a deletion (a renamed or
            // unmounted ~/omadrive, another HOME), so it comes back down instead.
            if (!QFileInfo::exists(localPath(account, root)))
                missing << root;
            const int node = m_index->find(acc, root);
            if (node >= 0) {
                remote.insert(m_index->filesUnder(node));
                for (const QString &dir : m_index->dirsUnder(node))
                    QDir().mkpath(localPath(account, dir));
            }
            local.insert(scanLocal(accountRoot, root));
        }
        const QHash<QString, BaseEntry> all = m_base.value(account);
        for (auto it = all.begin(); it != all.end(); ++it) {
            const QString root = rootFor(account, it.key());
            if (root.isNull())
                continue;
            if (missing.contains(root))
                dropBase(account, it.key());
            else
                base.insert(it.key(), it.value());
        }
        QSet<QString> conflicted;
        for (const Conflict &c : m_conflicts)
            if (c.account == account)
                conflicted.insert(c.path);

        QStringList downloads, uploads, deletes;
        QHash<QString, FileStamp> expected;
        qint64 downloadBytes = 0, uploadBytes = 0;
        const QVector<SyncAction> actions = planSync(remote, local, base, conflicted);
        // Many deletions at once, a fair share of what is synced, are held
        // back rather than carried out: on either side they can't be undone
        // from here, and they are what a mistake looks like.
        int deletions = 0;
        for (const SyncAction &a : actions)
            if (a.kind == SyncAction::DeleteRemote || a.kind == SyncAction::TrashLocal)
                ++deletions;
        const bool hold = deletions > 10 && deletions * 4 > base.size();
        if (hold)
            m_held += deletions;
        for (const SyncAction &a : actions) {
            if (hold && (a.kind == SyncAction::DeleteRemote || a.kind == SyncAction::TrashLocal))
                continue;
            switch (a.kind) {
            case SyncAction::Record:
                saveBase(account, a.path, {a.remote, a.local, true});
                break;
            case SyncAction::Forget:
                dropBase(account, a.path);
                break;
            case SyncAction::Conflict:
                addConflict(account, a);
                conflictsAdded = true;
                break;
            case SyncAction::TrashLocal:
                QFile::moveToTrash(localPath(account, a.path));
                dropBase(account, a.path);
                break;
            case SyncAction::Download:
                downloads << a.path;
                expected.insert(a.path, a.remote);
                downloadBytes += a.remote.size;
                break;
            case SyncAction::Upload:
                uploads << a.path;
                uploadBytes += a.local.size;
                break;
            case SyncAction::DeleteRemote:
                deletes << a.path;
                break;
            }
        }

        if (!downloads.isEmpty()) {
            m_jobs.append({[=, this](std::function<void()> finished) {
                setPhase(Downloading, int(downloads.size()), downloadBytes);
                const QString list = writeList(downloads);
                runTransfer({"copy", account + ":", accountRoot, "--files-from-raw", list, "--no-traverse"},
                            [=, this](bool) {
                                QFile::remove(list);
                                // Record each file that arrived whole, whether
                                // or not rclone finished them all.
                                QStringList arrived;
                                for (const QString &p : downloads) {
                                    const QFileInfo info(localPath(account, p));
                                    const FileStamp r = expected.value(p);
                                    if (info.exists() && sameStamp(stamp(info), r)) {
                                        saveBase(account, p, {r, stamp(info), true});
                                        arrived << p;
                                    }
                                }
                                recordActivity(account, arrived, false);
                                finished();
                            });
            }});
        }
        if (!uploads.isEmpty()) {
            m_jobs.append({[=, this](std::function<void()> finished) {
                setPhase(Uploading, int(uploads.size()), uploadBytes);
                const QString list = writeList(uploads);
                runTransfer({"copy", accountRoot, account + ":", "--files-from-raw", list, "--no-traverse"},
                            [=, this](bool ok) {
                                QFile::remove(list);
                                m_touchedRemote = true;
                                if (ok) {
                                    QStringList sent;
                                    for (const QString &p : uploads) {
                                        const QFileInfo info(localPath(account, p));
                                        if (!info.exists())
                                            continue;
                                        const bool known = m_index->find(acc, p) >= 0;
                                        saveBase(account, p, {stamp(info), stamp(info), known});
                                        sent << p;
                                    }
                                    recordActivity(account, sent, true);
                                }
                                finished();
                            });
            }});
        }
        for (const QString &p : deletes) {
            m_jobs.append({[=, this](std::function<void()> finished) {
                setPhase(Deleting, 1);
                // Goes to OneDrive's recycle bin, from which it can be restored.
                runTransfer({"deletefile", account + ":" + p}, [=, this](bool ok) {
                    m_touchedRemote = true;
                    if (ok) {
                        dropBase(account, p);
                        m_index->forgetPath(acc, p);
                    }
                    finished();
                });
            }});
        }
    }
    if (conflictsAdded)
        emit conflictsChanged();
}

void SyncEngine::next() {
    if (m_jobs.isEmpty()) {
        m_running = false;
        if (m_lastError.isEmpty())
            m_lastSynced = QDateTime::currentDateTime();
        setPhase(Idle);
        rewatch();
        emit passFinished(m_touchedRemote);
        if (m_again) {
            m_again = false;
            QTimer::singleShot(0, this, &SyncEngine::run);
        }
        return;
    }
    Job job = m_jobs.takeFirst();
    job.work([this] { next(); });
}

void SyncEngine::resolve(int index, bool keepLocal) {
    if (index < 0 || index >= m_conflicts.size())
        return;
    const Conflict c = m_conflicts[index];
    auto finishConflict = [this, c](std::function<void()> finished) {
        for (qsizetype i = 0; i < m_conflicts.size(); ++i)
            if (m_conflicts[i].account == c.account && m_conflicts[i].path == c.path) {
                m_conflicts.removeAt(i);
                break;
            }
        QSqlQuery q(m_index->db());
        q.prepare("DELETE FROM conflicts WHERE account = ? AND path = ?");
        q.addBindValue(c.account);
        q.addBindValue(c.path);
        q.exec();
        emit conflictsChanged();
        emit changed();
        finished();
    };
    m_jobs.append({[=, this](std::function<void()> finished) {
        setPhase(Resolving, 1);
        const QString local = localPath(c.account, c.path);
        const QString remote = c.account + ":" + c.path;
        if (keepLocal) {
            // OneDrive keeps the copy this replaces in the file's version history.
            runTransfer({"copyto", local, remote}, [=, this](bool ok) {
                m_touchedRemote = true;
                if (!ok) {
                    finished();
                    return;
                }
                const FileStamp s = stamp(QFileInfo(local));
                saveBase(c.account, c.path, {s, s, true});
                recordActivity(c.account, {c.path}, true);
                finishConflict(finished);
            });
        } else {
            // This computer's copy goes to the trash, not away for good.
            QFile::moveToTrash(local);
            runTransfer({"copyto", remote, local}, [=, this](bool ok) {
                if (!ok) {
                    finished();
                    return;
                }
                const int node = m_index->find(m_index->accountIndex(c.account), c.path);
                const FileStamp s = stamp(QFileInfo(local));
                const FileStamp r = node >= 0 ? FileStamp{m_index->node(node).mtime, m_index->node(node).size} : s;
                saveBase(c.account, c.path, {r, s, true});
                recordActivity(c.account, {c.path}, false);
                finishConflict(finished);
            });
        }
    }});
    if (!m_running) {
        m_running = true;
        m_touchedRemote = false;
        m_lastError.clear();
        next();
    }
}

void SyncEngine::rewatch() {
    QStringList dirs, files;
    for (auto it = m_roots.cbegin(); it != m_roots.cend(); ++it)
        for (const QString &root : it.value()) {
            const QString local = localPath(it.key(), root);
            const QFileInfo info(local);
            if (!info.exists())
                continue;
            if (!info.isDir()) {
                // A synced file alone: watch it, and its folder for renames.
                files << local;
                dirs << info.absolutePath();
                continue;
            }
            dirs << local;
            for (QDirIterator d(local, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
                 d.hasNext() && dirs.size() < 50000;)
                dirs << d.next();
        }
    // Change only what differs, since this runs after every pass.
    auto update = [this](const QStringList &current, const QStringList &wanted) {
        const QSet<QString> have(current.begin(), current.end()), want(wanted.begin(), wanted.end());
        const QSet<QString> gone = have - want, added = want - have;
        if (!gone.isEmpty())
            m_watcher->removePaths(QStringList(gone.begin(), gone.end()));
        if (!added.isEmpty())
            m_watcher->addPaths(QStringList(added.begin(), added.end()));
    };
    update(m_watcher->directories(), dirs);
    update(m_watcher->files(), files);
}
