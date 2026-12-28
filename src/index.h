#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>
#include <QVector>

// One OneDrive item as the delta feed describes it.
struct ItemRecord {
    QString id;
    QString parentId; // empty for the drive's root
    QString name;
    bool dir = false;
    qint64 size = 0;
    qint64 mtime = 0; // milliseconds since the epoch, UTC
    // When a photo was taken, by its camera's clock; 0 when it doesn't say.
    qint64 taken = 0;
};

// A file's modification time and size: what the sync planner compares.
struct FileStamp {
    qint64 mtime = 0;
    qint64 size = 0;
};

// The index of every file and folder in every account. It lives in memory, so
// a search scans names directly and answers within a frame, and in SQLite, so
// the next launch has it before the network answers.
class Index : public QObject {
    Q_OBJECT

public:
    struct Node {
        QString id, parentId, name, lowerName, path, lowerPath;
        qint64 size = 0, mtime = 0, taken = 0;
        int account = 0;
        int parent = -1;
        bool dir = false;
        bool alive = true;
        bool reachable = false;
        QVector<int> children;
    };

    explicit Index(QObject *parent = nullptr);
    ~Index() override;

    // Opens (or creates) the database and loads it. ":memory:" keeps it in
    // memory only, which the tests use.
    bool open(const QString &databasePath);
    QSqlDatabase &db() { return m_db; }

    // Accounts are rclone remote names; an account's number is its position.
    int accountIndex(const QString &name);
    QString accountName(int account) const { return m_accounts.value(account); }

    QString deltaLink(const QString &account) const { return m_delta.value(account); }
    void setDeltaLink(const QString &account, const QString &link);
    // Where an unfinished first listing left off, so closing the app during
    // it doesn't start it over.
    QString resumeLink(const QString &account) const { return m_resume.value(account); }
    void setResumeLink(const QString &account, const QString &link);

    // Writes go to memory and, inside one transaction, the database. Call
    // rebuild() afterwards to relink the tree and recompute paths.
    void begin();
    void upsert(int account, const ItemRecord &item);
    void remove(int account, const QString &id);
    void clearAccount(int account);
    // Removes the account's items whose ids aren't in seen; returns how many.
    int sweep(int account, const QSet<QString> &seen);
    void commit();
    void rebuild();

    // Drops the item at a path from memory only, ahead of the delta feed that
    // will confirm its deletion, so the sync planner doesn't bring it back.
    void forgetPath(int account, const QString &path);

    const Node &node(int i) const { return m_nodes[i]; }
    int nodeCount() const { return int(m_nodes.size()); }
    int find(int account, const QString &path) const { return m_byPath.value(key(account, path), -1); }
    // The item with this id, or -1 when there is none to be shown.
    int findId(int account, const QString &id) const;
    int root(int account) const { return find(account, QString()); }
    const QVector<int> &children(int node) const { return m_nodes[node].children; }
    QVector<int> search(const QString &query, int limit = 300) const;
    int itemCount(int account = -1) const;
    // Every file at or under a node, by path.
    QHash<QString, FileStamp> filesUnder(int node) const;
    QStringList dirsUnder(int node) const;

signals:
    // The tree was relinked: listings and searches should be made again.
    void rebuilt();

private:
    static QString key(int account, const QString &s) { return QString::number(account) + QChar(0x1f) + s; }
    void link();

    QSqlDatabase m_db;
    QString m_connection;
    QStringList m_accounts;
    QVector<Node> m_nodes;
    QHash<QString, int> m_byId;
    QHash<QString, int> m_byPath;
    QHash<QString, QString> m_delta;
    QHash<QString, QString> m_resume;
    int m_dead = 0;
};
