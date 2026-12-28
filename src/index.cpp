#include "index.h"

#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>

Index::Index(QObject *parent)
    : QObject(parent), m_connection("omadrive-index-" + QUuid::createUuid().toString(QUuid::Id128)) {}

Index::~Index() {
    m_db.close();
    m_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(m_connection);
}

bool Index::open(const QString &databasePath) {
    if (databasePath != ":memory:")
        QDir().mkpath(QFileInfo(databasePath).absolutePath());
    m_db = QSqlDatabase::addDatabase("QSQLITE", m_connection);
    m_db.setDatabaseName(databasePath);
    if (!m_db.open())
        return false;
    QSqlQuery q(m_db);
    // WAL keeps a long first index from blocking the reads the window makes.
    q.exec("PRAGMA journal_mode=WAL");
    q.exec("PRAGMA synchronous=NORMAL");
    q.exec("CREATE TABLE IF NOT EXISTS accounts(name TEXT PRIMARY KEY, delta TEXT, resume TEXT)");
    // Added after the first release of the table; fails harmlessly once there.
    q.exec("ALTER TABLE accounts ADD COLUMN resume TEXT");
    q.exec("CREATE TABLE IF NOT EXISTS items(account TEXT, id TEXT, parent TEXT, name TEXT, dir INT, size INT, "
           "mtime INT, PRIMARY KEY(account, id)) WITHOUT ROWID");
    q.exec("CREATE TABLE IF NOT EXISTS roots(account TEXT, path TEXT, PRIMARY KEY(account, path))");
    q.exec("CREATE TABLE IF NOT EXISTS base(account TEXT, path TEXT, rmtime INT, rsize INT, lmtime INT, lsize INT, "
           "confirmed INT, PRIMARY KEY(account, path)) WITHOUT ROWID");
    q.exec("CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT)");
    q.exec("CREATE TABLE IF NOT EXISTS conflicts(account TEXT, path TEXT, lmtime INT, rmtime INT, "
           "PRIMARY KEY(account, path))");
    // Each file that went up or down, for the bar's list of recent files.
    q.exec("CREATE TABLE IF NOT EXISTS activity(time INT, account TEXT, path TEXT, up INT)");
    q.exec("CREATE INDEX IF NOT EXISTS activity_time ON activity(time)");

    q.exec("SELECT name, delta, resume FROM accounts");
    while (q.next()) {
        accountIndex(q.value(0).toString());
        m_delta.insert(q.value(0).toString(), q.value(1).toString());
        m_resume.insert(q.value(0).toString(), q.value(2).toString());
    }
    // Photos' times came later too, and the delta feed only sends what changes:
    // forget where it was, so each drive is listed once more, with them.
    // (Nothing syncs in an account until its listing is whole.)
    if (q.exec("ALTER TABLE items ADD COLUMN taken INT")) {
        q.exec("SELECT COUNT(*) FROM items");
        if (q.next() && q.value(0).toInt() > 0) {
            q.exec("UPDATE accounts SET delta = '', resume = ''");
            for (QString &link : m_delta)
                link.clear();
            for (QString &link : m_resume)
                link.clear();
        }
    }
    q.exec("SELECT account, id, parent, name, dir, size, mtime, taken FROM items");
    while (q.next()) {
        Node n;
        n.account = accountIndex(q.value(0).toString());
        n.id = q.value(1).toString();
        n.parentId = q.value(2).toString();
        n.name = q.value(3).toString();
        n.dir = q.value(4).toBool();
        n.size = q.value(5).toLongLong();
        n.mtime = q.value(6).toLongLong();
        n.taken = q.value(7).toLongLong();
        m_byId.insert(key(n.account, n.id), int(m_nodes.size()));
        m_nodes.append(std::move(n));
    }
    rebuild();
    return true;
}

int Index::accountIndex(const QString &name) {
    int i = int(m_accounts.indexOf(name));
    if (i < 0) {
        m_accounts.append(name);
        i = int(m_accounts.size()) - 1;
    }
    return i;
}

int Index::findId(int account, const QString &id) const {
    const int i = m_byId.value(key(account, id), -1);
    return i >= 0 && m_nodes[i].alive && m_nodes[i].reachable ? i : -1;
}

void Index::setDeltaLink(const QString &account, const QString &link) {
    m_delta.insert(account, link);
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO accounts(name, delta) VALUES(?, ?) ON CONFLICT(name) DO UPDATE SET delta = excluded.delta");
    q.addBindValue(account);
    q.addBindValue(link);
    q.exec();
}

void Index::setResumeLink(const QString &account, const QString &link) {
    m_resume.insert(account, link);
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO accounts(name, resume) VALUES(?, ?) ON CONFLICT(name) DO UPDATE SET resume = excluded.resume");
    q.addBindValue(account);
    q.addBindValue(link);
    q.exec();
}

void Index::begin() { m_db.transaction(); }
void Index::commit() { m_db.commit(); }

void Index::upsert(int account, const ItemRecord &item) {
    const QString k = key(account, item.id);
    int i = m_byId.value(k, -1);
    if (i < 0) {
        i = int(m_nodes.size());
        m_nodes.append(Node());
        m_byId.insert(k, i);
    } else if (!m_nodes[i].alive) {
        m_nodes[i].alive = true;
        --m_dead;
    }
    Node &n = m_nodes[i];
    n.account = account;
    n.id = item.id;
    n.parentId = item.parentId;
    n.name = item.name;
    n.dir = item.dir;
    n.size = item.size;
    n.mtime = item.mtime;
    n.taken = item.taken;

    QSqlQuery q(m_db);
    q.prepare("INSERT OR REPLACE INTO items(account, id, parent, name, dir, size, mtime, taken) VALUES(?,?,?,?,?,?,?,?)");
    q.addBindValue(accountName(account));
    q.addBindValue(item.id);
    q.addBindValue(item.parentId);
    q.addBindValue(item.name);
    q.addBindValue(item.dir ? 1 : 0);
    q.addBindValue(item.size);
    q.addBindValue(item.mtime);
    q.addBindValue(item.taken);
    q.exec();
}

void Index::remove(int account, const QString &id) {
    const int i = m_byId.value(key(account, id), -1);
    if (i >= 0 && m_nodes[i].alive) {
        m_nodes[i].alive = false;
        ++m_dead;
    }
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM items WHERE account = ? AND id = ?");
    q.addBindValue(accountName(account));
    q.addBindValue(id);
    q.exec();
}

void Index::clearAccount(int account) {
    for (Node &n : m_nodes)
        if (n.account == account && n.alive) {
            n.alive = false;
            ++m_dead;
        }
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM items WHERE account = ?");
    q.addBindValue(accountName(account));
    q.exec();
    setDeltaLink(accountName(account), QString());
}

int Index::sweep(int account, const QSet<QString> &seen) {
    QStringList gone;
    for (const Node &n : m_nodes)
        if (n.account == account && n.alive && !seen.contains(n.id))
            gone.append(n.id);
    for (const QString &id : gone)
        remove(account, id);
    return int(gone.size());
}

void Index::forgetPath(int account, const QString &path) {
    const int i = find(account, path);
    if (i < 0)
        return;
    m_nodes[i].alive = false;
    ++m_dead;
    rebuild();
}

void Index::rebuild() {
    // Compact the tombstones once they are a fair share of the index.
    if (m_dead > 1000 && m_dead > m_nodes.size() / 8) {
        QVector<Node> live;
        live.reserve(m_nodes.size() - m_dead);
        m_byId.clear();
        for (Node &n : m_nodes)
            if (n.alive) {
                m_byId.insert(key(n.account, n.id), int(live.size()));
                live.append(std::move(n));
            }
        m_nodes = std::move(live);
        m_dead = 0;
    }
    link();
    emit rebuilt();
}

void Index::link() {
    m_byPath.clear();
    for (Node &n : m_nodes) {
        n.children.clear();
        n.parent = -1;
        n.reachable = false;
    }
    QVector<int> roots;
    for (int i = 0; i < m_nodes.size(); ++i) {
        Node &n = m_nodes[i];
        if (!n.alive)
            continue;
        if (n.parentId.isEmpty()) {
            roots.append(i);
            continue;
        }
        const int p = m_byId.value(key(n.account, n.parentId), -1);
        if (p >= 0 && m_nodes[p].alive) {
            n.parent = p;
            m_nodes[p].children.append(i);
        }
    }

    // Paths come from walking down from each root, so an item whose parent
    // never arrived (the locked Personal Vault's contents) stays unreachable
    // and out of every listing and search.
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    QVector<int> stack = roots;
    for (int r : roots) {
        m_nodes[r].path.clear();
        m_nodes[r].lowerPath.clear();
        m_nodes[r].lowerName.clear();
    }
    while (!stack.isEmpty()) {
        const int i = stack.takeLast();
        Node &n = m_nodes[i];
        n.reachable = true;
        m_byPath.insert(key(n.account, n.path), i);
        std::sort(n.children.begin(), n.children.end(), [&](int a, int b) {
            const Node &x = m_nodes[a], &y = m_nodes[b];
            if (x.dir != y.dir)
                return x.dir;
            return collator.compare(x.name, y.name) < 0;
        });
        for (int c : n.children) {
            Node &child = m_nodes[c];
            child.path = n.path.isEmpty() ? child.name : n.path + '/' + child.name;
            child.lowerName = child.name.toLower();
            child.lowerPath = child.path.toLower();
            stack.append(c);
        }
    }
}

QVector<int> Index::search(const QString &query, int limit) const {
    const QStringList terms = query.toLower().split(' ', Qt::SkipEmptyParts);
    if (terms.isEmpty())
        return {};
    // Every term must appear in the path; the name matching ranks higher.
    struct Hit {
        int node;
        int rank;
    };
    QVector<Hit> hits;
    const QString &first = terms.first();
    for (int i = 0; i < m_nodes.size(); ++i) {
        const Node &n = m_nodes[i];
        if (!n.alive || !n.reachable || n.path.isEmpty())
            continue;
        bool all = true;
        bool inName = true;
        for (const QString &t : terms) {
            if (!n.lowerPath.contains(t)) {
                all = false;
                break;
            }
            if (inName && !n.lowerName.contains(t))
                inName = false;
        }
        if (!all)
            continue;
        int rank = n.lowerName == first && terms.size() == 1 ? 0
                   : n.lowerName.startsWith(first)          ? 1
                   : inName                                 ? 2
                                                            : 4;
        hits.append({i, rank});
    }
    auto less = [this](const Hit &a, const Hit &b) {
        if (a.rank != b.rank)
            return a.rank < b.rank;
        const Node &x = m_nodes[a.node], &y = m_nodes[b.node];
        if (x.dir != y.dir)
            return x.dir;
        if (x.path.size() != y.path.size())
            return x.path.size() < y.path.size();
        return x.lowerPath < y.lowerPath;
    };
    const int n = qMin(limit, int(hits.size()));
    std::partial_sort(hits.begin(), hits.begin() + n, hits.end(), less);
    QVector<int> out;
    out.reserve(n);
    for (int i = 0; i < n; ++i)
        out.append(hits[i].node);
    return out;
}

int Index::itemCount(int account) const {
    int count = 0;
    for (const Node &n : m_nodes)
        if (n.alive && n.reachable && !n.path.isEmpty() && (account < 0 || n.account == account))
            ++count;
    return count;
}

QHash<QString, FileStamp> Index::filesUnder(int node) const {
    QHash<QString, FileStamp> files;
    QVector<int> stack{node};
    while (!stack.isEmpty()) {
        const Node &n = m_nodes[stack.takeLast()];
        if (n.dir)
            stack += n.children;
        else
            files.insert(n.path, {n.mtime, n.size});
    }
    return files;
}

QStringList Index::dirsUnder(int node) const {
    QStringList dirs;
    QVector<int> stack{node};
    while (!stack.isEmpty()) {
        const Node &n = m_nodes[stack.takeLast()];
        if (n.dir) {
            dirs.append(n.path);
            stack += n.children;
        }
    }
    return dirs;
}
