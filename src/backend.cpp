#include "backend.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

// ---- EntryModel -------------------------------------------------------------

EntryModel::EntryModel(Index *index, SyncEngine *engine, Previews *previews, Stacks *stacks,
                       QObject *parent)
    : QAbstractListModel(parent), m_index(index), m_engine(engine), m_previews(previews), m_stacks(stacks) {}

int EntryModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(m_rows.size()); }

QHash<int, QByteArray> EntryModel::roleNames() const {
    return {{NameRole, "name"}, {FolderRole, "folder"}, {DirRole, "dir"}, {SizeRole, "size"},
            {MTimeRole, "mtime"}, {StateRole, "syncState"}, {AccountRole, "account"},
            {PreviewableRole, "previewable"}, {CoarseRole, "coarse"}, {SharpRole, "sharp"},
            {PreviewStateRole, "previewState"}, {StackCountRole, "stackCount"}, {StackCulledRole, "stackCulled"}};
}

QVariant EntryModel::data(const QModelIndex &index, int role) const {
    const int i = node(index.row());
    if (i < 0)
        return {};
    const Index::Node &n = m_index->node(i);
    const QString account = m_index->accountName(n.account);
    switch (role) {
    case NameRole:
        return n.path.isEmpty() ? account : n.name;
    case FolderRole: {
        // Where a search result lives, shown under its name.
        const qsizetype slash = n.path.lastIndexOf('/');
        const QString parent = slash < 0 ? QString() : n.path.left(slash);
        return m_accountsAsNames ? account + (parent.isEmpty() ? QString() : " › " + QString(parent).replace('/', " › "))
                                 : QString(parent).replace('/', " › ");
    }
    case DirRole:
        return n.dir;
    case SizeRole:
        return double(n.size);
    case MTimeRole:
        return double(n.mtime);
    case StateRole:
        return m_engine->stateFor(account, n.path, n.dir);
    case AccountRole:
        return account;
    case PreviewableRole:
        return !n.dir && Previews::previewable(n.name);
    case CoarseRole:
        return m_previews->coarseUrl(i);
    case SharpRole:
        return m_previews->sharpUrl(i);
    case PreviewStateRole:
        return m_previews->state(i);
    case StackCountRole: {
        const auto photos = m_stacked && !n.dir ? m_stacks->of(i).photos.size() : 0;
        return photos > 1 ? int(photos) : 0;
    }
    case StackCulledRole:
        return m_stacked && !n.dir && m_stacks->of(i).culled;
    }
    return {};
}

void EntryModel::setRows(const QVector<int> &rows, bool accountsAsNames, bool stacked) {
    if (rows == m_rows && accountsAsNames == m_accountsAsNames) {
        m_stacked = stacked;
        refreshStates();
        return;
    }
    beginResetModel();
    m_rows = rows;
    m_accountsAsNames = accountsAsNames;
    m_stacked = stacked;
    m_rowOfNode.clear();
    for (int r = 0; r < m_rows.size(); ++r)
        m_rowOfNode.insert(m_rows[r], r);
    endResetModel();
}

void EntryModel::refreshPreview(int node) {
    const int row = m_rowOfNode.value(node, -1);
    if (row >= 0)
        emit dataChanged(index(row), index(row), {CoarseRole, SharpRole, PreviewStateRole});
}

void EntryModel::refreshStates() {
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(int(m_rows.size()) - 1));
}

// ---- Backend ----------------------------------------------------------------

Backend::Options Backend::defaults() {
    Options o;
    o.dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    o.localRoot = qEnvironmentVariableIsSet("OMADRIVE_LOCAL_ROOT") ? qEnvironmentVariable("OMADRIVE_LOCAL_ROOT")
                                                              : QDir::homePath() + "/omadrive";
    o.downloadsDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (o.downloadsDir.isEmpty())
        o.downloadsDir = QDir::homePath() + "/Downloads";
    o.statusPath = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/omadrive/status.json";
    o.thumbnailDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/thumbnails";
    o.stacksRemote = QStringLiteral("Apps/omadrive/stacks.json");
    return o;
}

Backend::Backend(const Options &options, QObject *parent)
    : QObject(parent), m_options(options), m_configWatcher(new QFileSystemWatcher(this)), m_poll(new QTimer(this)),
      m_reportSoon(new QTimer(this)), m_heartbeat(new QTimer(this)) {
    m_rclone.setProgram(options.rclone);
    m_index.open(options.dataDir.isEmpty() ? QStringLiteral(":memory:") : options.dataDir + "/index.db");
    m_delta = new Delta(&m_index, &m_rclone, this);
    m_engine = new SyncEngine(&m_index, &m_rclone, options.localRoot, this);
    Previews::Options previewOptions;
    previewOptions.cacheDir = options.thumbnailDir.isEmpty() ? QDir::tempPath() + "/omadrive-thumbnails" : options.thumbnailDir;
    m_previews = new Previews(&m_index, previewOptions, this);
    m_previews->setToken([this](const QString &account, bool force,
                                std::function<void(QString, QString, QString)> done) {
        m_rclone.freshToken(account, force, [done](Account a, QString error) { done(a.driveId, a.accessToken, error); });
    });
    m_stacks = new Stacks(&m_index, this);
    m_stackShare = new StackShare(&m_index, m_stacks, &m_rclone, options.stacksRemote,
                                  options.dataDir.isEmpty() ? QDir::tempPath() : options.dataDir, this);
    connect(m_stackShare, &StackShare::failed, this, [this](const QString &error) {
        emit notice(tr("Couldn't share your stack picks on OneDrive: %1. They are safe here, and Omadrive will try again.").arg(error));
    });
    m_session = new StackSession(&m_index, m_stacks, m_previews, this);
    // A vote can put another photo on top of its stack.
    connect(m_stacks, &Stacks::changed, this, [this] {
        if (m_showStacks)
            relist();
    });
    m_model = new EntryModel(&m_index, m_engine, m_previews, m_stacks, this);
    connect(m_previews, &Previews::changed, m_model, &EntryModel::refreshPreview);

    connect(m_delta, &Delta::progress, this, [this](const QString &account, int items, bool) {
        m_fullProgress[account] = items;
        emit statusChanged();
    });
    connect(m_delta, &Delta::finished, this, [this](const QString &account, int, const QString &error) {
        m_fullProgress.remove(account);
        if (error.isEmpty())
            m_deltaErrors.remove(account);
        else
            m_deltaErrors.insert(account, error);
        emit statusChanged();
        if (!m_delta->anyBusy()) {
            QSet<QString> ready;
            for (const QString &a : m_accounts)
                if (!m_index.deltaLink(a).isEmpty())
                    ready.insert(a);
            m_engine->setReady(ready);
            m_engine->run();
            for (const QString &a : std::as_const(ready))
                m_stackShare->check(a);
        }
    });
    connect(&m_index, &Index::rebuilt, this, [this] {
        m_previews->recheck();
        m_itemCount = m_index.itemCount();
        emit indexChanged();
        relist();
    });
    connect(m_engine, &SyncEngine::changed, this, [this] {
        m_model->refreshStates();
        emit statusChanged();
    });
    connect(m_engine, &SyncEngine::conflictsChanged, this, [this] {
        m_model->refreshStates();
        emit conflictsChanged();
    });
    connect(m_engine, &SyncEngine::localChanged, this, &Backend::cycle);
    connect(m_engine, &SyncEngine::passFinished, this, [this](bool touchedRemote) {
        m_model->refreshStates();
        emit statusChanged();
        // Read back what an upload or deletion did, so it shows in the index
        // and the planner sees it confirmed.
        if (touchedRemote)
            QTimer::singleShot(4000, this, &Backend::cycle);
    });

    // OneDrive has no push channel for a desktop app, so changes there are
    // asked for on a timer: every minute while the window is in front, every
    // five while it isn't. Changes here arrive as file system events.
    m_poll->setInterval(60 * 1000);
    connect(m_poll, &QTimer::timeout, this, &Backend::cycle);

    // The bar widget follows a small file: rewritten soon after anything it
    // shows changes, and every minute anyway, so a stale one means Omadrive
    // isn't running.
    if (!options.statusPath.isEmpty()) {
        m_reportSoon->setSingleShot(true);
        m_reportSoon->setInterval(300);
        connect(m_reportSoon, &QTimer::timeout, this, [this] { writeReport(); });
        for (auto signal : {&Backend::statusChanged, &Backend::conflictsChanged, &Backend::accountsChanged})
            connect(this, signal, m_reportSoon, qOverload<>(&QTimer::start));
        connect(m_engine, &SyncEngine::activityChanged, m_reportSoon, qOverload<>(&QTimer::start));
        m_heartbeat->setInterval(60 * 1000);
        connect(m_heartbeat, &QTimer::timeout, this, [this] { writeReport(); });
        m_heartbeat->start();
        m_reportSoon->start();
    }

    m_itemCount = m_index.itemCount();
    if (options.start) {
        const QString config = m_rclone.configPath();
        QDir().mkpath(QFileInfo(config).absolutePath());
        m_configWatcher->addPath(QFileInfo(config).absolutePath());
        if (QFileInfo::exists(config))
            m_configWatcher->addPath(config);
        // Signing in rewrites rclone.conf: pick up a new account when it does.
        connect(m_configWatcher, &QFileSystemWatcher::directoryChanged, this, &Backend::loadAccounts);
        connect(m_configWatcher, &QFileSystemWatcher::fileChanged, this, &Backend::loadAccounts);
        loadAccounts();
        m_poll->start();
    }
}

Backend::~Backend() {
    if (!m_options.statusPath.isEmpty())
        writeReport(false);
}

void Backend::setAccounts(const QStringList &accounts) {
    m_accounts = accounts;
    for (const QString &a : accounts)
        m_index.accountIndex(a);
    m_loaded = true;
    m_account = accounts.size() == 1 ? m_index.accountIndex(accounts.first()) : -1;
    m_path.clear();
    emit accountsChanged();
    emit locationChanged();
    relist();
}

void Backend::loadAccounts() {
    if (!m_rclone.available()) {
        m_problem = tr("rclone isn't installed. Install it with: omarchy-pkg-add rclone");
        m_loaded = true;
        emit statusChanged();
        emit accountsChanged();
        return;
    }
    m_rclone.loadAccounts([this](QList<Account> list, QString error) {
        m_problem = error.isEmpty() ? QString() : tr("rclone: %1").arg(error);
        QStringList names;
        for (const Account &a : list)
            names << a.name;
        const QString config = m_rclone.configPath();
        if (QFileInfo::exists(config) && !m_configWatcher->files().contains(config))
            m_configWatcher->addPath(config);
        const bool changed = names != m_accounts || !m_loaded;
        if (changed) {
            const QStringList before = m_accounts;
            setAccounts(names);
            if (names != before)
                cycle();
        }
        emit statusChanged();
    });
}

void Backend::cycle() {
    if (m_accounts.isEmpty())
        return;
    if (m_delta->anyBusy() || m_engine->running()) {
        // The pass under way picks up local changes when it finishes.
        if (m_engine->running())
            m_engine->run();
        return;
    }
    for (const QString &a : m_accounts)
        m_delta->refresh(a);
    emit statusChanged();
}

void Backend::syncNow() { cycle(); }

void Backend::previewView(int first, int last, int nearFirst, int nearLast, bool scrolled) {
    QVector<int> visible, nearby;
    const int count = int(m_model->rows().size());
    first = qMax(0, first);
    last = qMin(last, count - 1);
    for (int r = first; r <= last; ++r)
        visible << m_model->node(r);
    // Nearby, nearest first: below the view, where scrolling usually goes,
    // and then above it.
    for (int r = last + 1; r <= qMin(nearLast, count - 1); ++r)
        nearby << m_model->node(r);
    for (int r = first - 1; r >= qMax(0, nearFirst); --r)
        nearby << m_model->node(r);
    m_previews->setView(visible, nearby, scrolled);
}

void Backend::setActive(bool active) {
    m_poll->setInterval((active ? 60 : 300) * 1000);
    // Coming back to the window is a good moment to look for changes.
    if (active && m_loaded && !m_delta->anyBusy() && !m_engine->running())
        cycle();
}

// ---- Browsing and search ----------------------------------------------------

void Backend::setQuery(const QString &query) {
    if (query == m_query)
        return;
    m_query = query;
    emit queryChanged();
    relist();
}

void Backend::relist(int selectNode) {
    if (selectNode < 0)
        selectNode = m_model->node(m_currentRow);
    const QVector<int> before = m_model->rows();
    if (!m_query.trimmed().isEmpty()) {
        m_model->setRows(m_index.search(m_query), m_accounts.size() > 1);
        return;
    }
    QVector<int> rows;
    if (m_account < 0) {
        for (const QString &a : m_accounts) {
            const int r = m_index.root(m_index.accountIndex(a));
            if (r >= 0)
                rows << r;
        }
    } else {
        const int at = m_index.find(m_account, m_path);
        if (at >= 0)
            rows = m_index.children(at);
        else if (!m_path.isEmpty()) {
            // The folder went away on OneDrive: show the nearest one left.
            m_path = m_path.section('/', 0, -2);
            emit locationChanged();
            relist();
            return;
        }
    }
    if (m_showStacks) {
        // Each stack once, by its best, where its first photo by name was.
        QSet<int> placed;
        QVector<int> tiles;
        for (int r : std::as_const(rows)) {
            const Index::Node &n = m_index.node(r);
            const QVector<int> photos = n.dir ? QVector<int>() : m_stacks->of(r).photos;
            const int top = photos.isEmpty() ? r : photos.first();
            if (!placed.contains(top)) {
                placed.insert(top);
                tiles << top;
            }
        }
        rows = tiles;
    }
    m_model->setRows(rows, false, m_showStacks);
    if (rows != before && selectNode >= 0 && rowOfNode(selectNode) >= 0)
        emit reselect(rowOfNode(selectNode));
}

int Backend::rowOfNode(int node) {
    const int row = int(m_model->rows().indexOf(node));
    if (row >= 0 || !m_showStacks || node < 0)
        return row;
    // Under another photo in its stack.
    const QVector<int> photos = m_stacks->of(node).photos;
    return photos.isEmpty() ? -1 : int(m_model->rows().indexOf(photos.first()));
}

int Backend::showStacks(bool on) {
    const int node = m_model->node(m_currentRow);
    if (on != m_showStacks) {
        m_showStacks = on;
        relist(node);
    }
    return rowOfNode(node);
}

bool Backend::openStack(int row) { return m_session->open(m_model->node(row)); }

int Backend::stackRow() { return rowOfNode(m_session->node()); }

QStringList Backend::crumbs() const {
    QStringList parts;
    if (m_account >= 0) {
        parts << m_index.accountName(m_account);
        if (!m_path.isEmpty())
            parts += m_path.split('/');
    }
    return parts;
}

bool Backend::canGoUp() const { return m_account >= 0 && (!m_path.isEmpty() || m_accounts.size() > 1); }

int Backend::open(int row) {
    const int node = m_model->node(row);
    if (node < 0)
        return -1;
    const Index::Node n = m_index.node(node);
    const bool searching = !m_query.trimmed().isEmpty();
    if (n.dir && !searching) {
        m_account = n.account;
        m_path = n.path;
        emit locationChanged();
        relist();
        return m_model->rows().isEmpty() ? -1 : 0;
    }
    if (searching) {
        // A result opens where it lives: a folder shows its contents, a file
        // its folder with it selected.
        m_account = n.account;
        m_path = n.dir ? n.path : n.path.section('/', 0, -2);
        m_query.clear();
        emit queryChanged();
        emit locationChanged();
        relist();
        return n.dir ? (m_model->rows().isEmpty() ? -1 : 0) : rowOfNode(node);
    }
    // A file: open its local copy when it has one.
    const QString local = m_engine->localPath(m_index.accountName(n.account), n.path);
    if (QFileInfo::exists(local))
        QDesktopServices::openUrl(QUrl::fromLocalFile(local));
    else
        emit notice(tr("%1 isn't on this computer. Press S to sync it or D to download it.").arg(n.name));
    return row;
}

int Backend::up() {
    if (!canGoUp())
        return -1;
    const int from = m_index.find(m_account, m_path);
    if (m_path.isEmpty())
        m_account = -1;
    else
        m_path = m_path.contains('/') ? m_path.section('/', 0, -2) : QString();
    emit locationChanged();
    relist();
    return qMax(0, rowOfNode(from));
}

int Backend::goTo(int depth) {
    if (m_account < 0)
        return -1;
    const QStringList parts = m_path.isEmpty() ? QStringList() : m_path.split('/');
    if (depth >= parts.size() || (depth < 0 && m_accounts.size() <= 1))
        return -1;
    int from;
    if (depth < 0) {
        from = m_index.root(m_account);
        m_account = -1;
        m_path.clear();
    } else {
        from = m_index.find(m_account, parts.mid(0, depth + 1).join('/'));
        m_path = parts.mid(0, depth).join('/');
    }
    emit locationChanged();
    relist();
    return qMax(0, rowOfNode(from));
}

// ---- Sync and download ------------------------------------------------------

QVariantMap Backend::describe(int row) const {
    const int node = m_model->node(row);
    if (node < 0)
        return {};
    const Index::Node &n = m_index.node(node);
    const QString account = m_index.accountName(n.account);
    const QHash<QString, FileStamp> files = m_index.filesUnder(node);
    qint64 bytes = 0;
    for (const FileStamp &f : files)
        bytes += f.size;
    const QString root = m_engine->rootFor(account, n.path);
    return {{"name", n.path.isEmpty() ? account : n.name},
            {"dir", n.dir},
            {"files", int(files.size())},
            {"bytes", double(bytes)},
            {"sizeText", QLocale().formattedDataSize(bytes)},
            {"synced", !root.isNull() && root == n.path},
            {"via", root.isNull() || root == n.path ? QString() : root},
            {"localPath", m_engine->localPath(account, n.path)},
            {"localDisplay", QString(m_engine->localPath(account, n.path)).replace(QDir::homePath(), "~")},
            {"localFiles", m_engine->localFileCount(account, n.path)}};
}

bool Backend::setSynced(int row, bool synced) {
    const int node = m_model->node(row);
    if (node < 0)
        return false;
    const Index::Node n = m_index.node(node);
    const QString account = m_index.accountName(n.account);
    if (synced) {
        m_engine->addRoot(account, n.path);
        cycle();
    } else {
        QString error;
        if (!m_engine->removeRoot(account, n.path, &error)) {
            emit notice(tr("Couldn't move %1 to the trash").arg(error));
            return false;
        }
    }
    m_model->refreshStates();
    return true;
}

QString Backend::uniqueDownloadPath(const QString &name) const {
    const QString dir = m_options.downloadsDir;
    QString candidate = dir + '/' + name;
    const QFileInfo info(name);
    const QString stem = info.completeBaseName().isEmpty() ? name : info.completeBaseName();
    const QString suffix = info.suffix().isEmpty() || info.completeBaseName().isEmpty() ? QString() : '.' + info.suffix();
    for (int i = 2; QFileInfo::exists(candidate); ++i)
        candidate = dir + '/' + QStringLiteral("%1 (%2)%3").arg(stem).arg(i).arg(suffix);
    return candidate;
}

void Backend::download(int row) {
    const int node = m_model->node(row);
    if (node < 0)
        return;
    const Index::Node n = m_index.node(node);
    const QString account = m_index.accountName(n.account);
    const QString name = n.path.isEmpty() ? account : n.name;
    QDir().mkpath(m_options.downloadsDir);
    const QString dest = uniqueDownloadPath(name);
    // Never into a file already there: the destination is always new.
    const QStringList args = n.dir ? QStringList{"copy", account + ":" + n.path, dest}
                                   : QStringList{"copyto", account + ":" + n.path, dest};
    auto *d = new Download{QFileInfo(dest).fileName(), 0, 0, 0, 0};
    m_downloads.append(d);
    auto *t = new Transfer(m_rclone.program(), args, this);
    connect(t, &Transfer::progress, this, [this, d](qint64 bytes, qint64 total, int files, int totalFiles) {
        d->bytes = bytes;
        d->totalBytes = total;
        d->files = files;
        d->totalFiles = totalFiles;
        emit statusChanged();
    });
    connect(t, &Transfer::done, this, [this, d, t](bool ok, const QString &error) {
        m_downloads.removeAll(d);
        m_lastDownload = d->name;
        m_lastDownloadError = ok ? QString() : error;
        if (ok)
            emit notice(tr("Downloaded %1 to Downloads").arg(d->name));
        else
            emit notice(tr("Couldn't download %1: %2").arg(d->name, error));
        delete d;
        t->deleteLater();
        emit statusChanged();
    });
    t->start();
    emit statusChanged();
}

void Backend::resolveConflict(int conflict, bool keepLocal) { m_engine->resolve(conflict, keepLocal); }

QVariantList Backend::conflicts() const {
    QVariantList list;
    for (const SyncEngine::Conflict &c : m_engine->conflicts())
        list << QVariantMap{{"account", c.account},
                            {"path", c.path},
                            {"name", c.path.section('/', -1)},
                            {"localTime", double(c.localTime)},
                            {"remoteTime", double(c.remoteTime)}};
    return list;
}

bool Backend::addAccount(const QString &name) {
    static const QRegularExpression valid("^[A-Za-z0-9_-]+$");
    if (!valid.match(name).hasMatch() || m_accounts.contains(name))
        return false;
    // rclone signs in through the browser and then asks which drive to use,
    // so it runs in a terminal; its config changing brings the account in.
    return QProcess::startDetached("xdg-terminal-exec", {m_rclone.program(), "config", "create", name, "onedrive"});
}

// ---- Status -----------------------------------------------------------------

bool Backend::indexing() const { return !m_fullProgress.isEmpty(); }

bool Backend::busy() const { return m_delta->anyBusy() || m_engine->running() || !m_downloads.isEmpty(); }

QString Backend::status() const {
    const QLocale locale;
    if (!m_problem.isEmpty())
        return m_problem;
    if (m_loaded && m_accounts.isEmpty())
        return tr("No OneDrive accounts yet");
    if (!m_fullProgress.isEmpty()) {
        int items = 0;
        for (int n : m_fullProgress)
            items += n;
        return tr("Indexing OneDrive… %1 items").arg(locale.toString(qMax(items, m_itemCount)));
    }
    const SyncEngine::Progress p = m_engine->progress();
    auto counts = [&] {
        return tr("%1 of %2 files, %3 of %4")
            .arg(locale.toString(p.files), locale.toString(p.totalFiles), locale.formattedDataSize(p.bytes),
                 locale.formattedDataSize(p.totalBytes));
    };
    switch (p.phase) {
    case SyncEngine::Planning:
        return tr("Comparing…");
    case SyncEngine::Downloading:
        return tr("Syncing down: %1").arg(counts());
    case SyncEngine::Uploading:
        return tr("Syncing up: %1").arg(counts());
    case SyncEngine::Deleting:
        return tr("Deleting on OneDrive…");
    case SyncEngine::Resolving:
        return tr("Resolving a conflict…");
    case SyncEngine::Idle:
        break;
    }
    if (m_delta->anyBusy())
        return tr("Checking OneDrive for changes…");
    if (!m_deltaErrors.isEmpty())
        return tr("Couldn't reach OneDrive: %1").arg(m_deltaErrors.cbegin().value());
    if (!m_engine->lastError().isEmpty())
        return tr("Sync problem: %1").arg(m_engine->lastError());
    if (m_engine->heldDeletions() > 0)
        return tr("Held back %Ln deletions: too many at once to be sure. Unsync the folder to let go of it.", "",
                  m_engine->heldDeletions());
    if (m_engine->lastSynced().isValid())
        return tr("Up to date · %1").arg(locale.toString(m_engine->lastSynced().time(), QLocale::ShortFormat));
    return tr("Ready");
}

QJsonObject Backend::report() const {
    const SyncEngine::Progress p = m_engine->progress();
    // What it is doing, which the icon animates...
    const QString activity = p.phase != SyncEngine::Idle ? QStringLiteral("syncing")
                           : !m_fullProgress.isEmpty()   ? QStringLiteral("indexing")
                           : m_delta->anyBusy()          ? QStringLiteral("checking")
                                                         : QStringLiteral("idle");
    // ...and what needs attention, which it marks.
    const bool failing = !m_problem.isEmpty() || !m_deltaErrors.isEmpty() || !m_engine->lastError().isEmpty()
                         || (m_loaded && m_accounts.isEmpty());
    const QString alert = !m_engine->conflicts().isEmpty() ? QStringLiteral("conflict")
                        : m_engine->heldDeletions() > 0    ? QStringLiteral("held")
                        : failing                          ? QStringLiteral("error")
                                                           : QString();
    QJsonArray recent;
    for (const ActivityGroup &g : SyncEngine::groupActivity(m_engine->recentActivity(), 8)) {
        const QString local = m_engine->localPath(g.account, g.path);
        recent.append(QJsonObject{{"time", double(g.time)},
                                  {"up", g.up},
                                  {"count", g.count},
                                  {"name", g.path.section('/', -1)},
                                  {"account", g.account},
                                  {"path", g.path},
                                  {"local", local},
                                  {"folder", QFileInfo(local).absolutePath()}});
    }
    const QDateTime synced = m_engine->lastSynced();
    return {{"version", 1},
            {"pid", double(QCoreApplication::applicationPid())},
            {"updated", double(QDateTime::currentMSecsSinceEpoch())},
            {"running", true},
            {"activity", activity},
            {"alert", alert},
            {"status", status()},
            {"lastSynced", synced.isValid() ? double(synced.toMSecsSinceEpoch()) : 0.0},
            {"conflicts", int(m_engine->conflicts().size())},
            {"held", m_engine->heldDeletions()},
            {"accounts", int(m_accounts.size())},
            {"progress", QJsonObject{{"files", p.files},
                                     {"totalFiles", p.totalFiles},
                                     {"bytes", double(p.bytes)},
                                     {"totalBytes", double(p.totalBytes)}}},
            {"recent", recent}};
}

void Backend::writeReport(bool running) {
    if (m_options.statusPath.isEmpty())
        return;
    QJsonObject r = report();
    if (!running) {
        r.insert("running", false);
        r.insert("activity", "idle");
    }
    QDir().mkpath(QFileInfo(m_options.statusPath).absolutePath());
    // Written whole and renamed into place, so the widget never reads half.
    QSaveFile file(m_options.statusPath);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(r).toJson(QJsonDocument::Compact));
        file.commit();
    }
}

QString Backend::downloadStatus() const {
    if (m_downloads.isEmpty())
        return QString();
    const Download *d = m_downloads.last();
    const QLocale locale;
    if (d->totalFiles > 1)
        return tr("Downloading %1: %2 of %3 files").arg(d->name, locale.toString(d->files), locale.toString(d->totalFiles));
    return tr("Downloading %1: %2 of %3")
        .arg(d->name, locale.formattedDataSize(d->bytes), locale.formattedDataSize(d->totalBytes));
}
