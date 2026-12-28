#pragma once

#include <QAbstractListModel>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include "delta.h"
#include "index.h"
#include "previews.h"
#include "stacks.h"
#include "stackshare.h"
#include "stacksession.h"
#include "wheelgear.h"

#include <QQuickItem>
#include "rclone.h"
#include "syncengine.h"

class QFileSystemWatcher;
class QTimer;

// The rows the window lists: a folder's contents, the accounts, or search
// results. Each row is an index node.
class EntryModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        NameRole = Qt::UserRole + 1, FolderRole, DirRole, SizeRole, MTimeRole, StateRole, AccountRole,
        PreviewableRole, CoarseRole, SharpRole, PreviewStateRole,
        // On a tile that stands for a stack: how many photos, and whether its
        // best has been picked. 0 on everything else.
        StackCountRole, StackCulledRole
    };

    EntryModel(Index *index, SyncEngine *engine, Previews *previews, Stacks *stacks, QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // stacked: each photo stands for its stack.
    void setRows(const QVector<int> &rows, bool accountsAsNames, bool stacked = false);
    const QVector<int> &rows() const { return m_rows; }
    int node(int row) const { return row >= 0 && row < m_rows.size() ? m_rows[row] : -1; }
    void refreshStates();
    // A node's thumbnails changed: redraw its row, if it has one.
    void refreshPreview(int node);

private:
    Index *m_index;
    SyncEngine *m_engine;
    Previews *m_previews;
    Stacks *m_stacks;
    QVector<int> m_rows;
    QHash<int, int> m_rowOfNode;
    bool m_accountsAsNames = false;
    bool m_stacked = false;
};

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(QObject *entries READ entries CONSTANT)
    Q_PROPERTY(QObject *stack READ stack CONSTANT)
    Q_PROPERTY(QStringList crumbs READ crumbs NOTIFY locationChanged)
    Q_PROPERTY(bool canGoUp READ canGoUp NOTIFY locationChanged)
    Q_PROPERTY(QStringList accounts READ accounts NOTIFY accountsChanged)
    Q_PROPERTY(int itemCount READ itemCount NOTIFY indexChanged)
    Q_PROPERTY(bool indexing READ indexing NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY statusChanged)
    Q_PROPERTY(QString downloadStatus READ downloadStatus NOTIFY statusChanged)
    Q_PROPERTY(QVariantList conflicts READ conflicts NOTIFY conflictsChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY accountsChanged)
    // Started in the background: closing the window leaves it syncing.
    Q_PROPERTY(bool keepsRunning READ keepsRunning CONSTANT)
    // The list's selection, so a refresh that changes the rows keeps it.
    Q_PROPERTY(int currentRow MEMBER m_currentRow)

public:
    struct Options {
        QString dataDir;      // the index database lives here
        QString localRoot;    // synced copies go under here
        QString downloadsDir;
        QString thumbnailDir; // the preview grid's thumbnails
        QString rclone = "rclone";
        // Where the bar widget reads what Omadrive is doing; empty for none.
        QString statusPath;
        // The file in each account that shares choices about stacks with other
        // computers; empty keeps them here.
        QString stacksRemote;
        bool start = true;        // read accounts and reach OneDrive at once
        bool keepsRunning = false;
    };
    static Options defaults();

    explicit Backend(QObject *parent = nullptr) : Backend(defaults(), parent) {}
    Backend(const Options &options, QObject *parent = nullptr);
    ~Backend() override;

    QString query() const { return m_query; }
    void setQuery(const QString &query);
    QObject *entries() { return m_model; }
    QObject *stack() { return m_session; }
    QStringList crumbs() const;
    bool canGoUp() const;
    QStringList accounts() const { return m_accounts; }
    int itemCount() const { return m_itemCount; }
    bool indexing() const;
    bool busy() const;
    QString status() const;
    QString problem() const { return m_problem; }
    QString downloadStatus() const;
    QVariantList conflicts() const;
    bool ready() const { return m_loaded; }
    bool keepsRunning() const { return m_options.keepsRunning; }

    // What the bar widget shows: what Omadrive is doing, what needs attention,
    // and the files that went up or down lately, grouped.
    QJsonObject report() const;
    void writeReport(bool running = true);

    Index *index() { return &m_index; }
    SyncEngine *engine() { return m_engine; }
    // Shows an account as signed in without asking rclone, for the tests.
    void setAccounts(const QStringList &accounts);

    // Opens a folder row; for a search result, shows it in its folder. Returns
    // the row to select afterwards, or -1 when nothing changed.
    Q_INVOKABLE int open(int row);
    // Goes up a folder; returns the row of the folder it came from.
    Q_INVOKABLE int up();
    // Goes to a breadcrumb: 0 is the account's top, each step one folder
    // deeper, -1 the list of accounts. Returns the row of the folder it came
    // from, or -1 when nothing changed.
    Q_INVOKABLE int goTo(int depth);
    // What S and D ask about: name, dir, files, bytes, synced (as itself),
    // via (the synced folder it is part of), local path, local files.
    Q_INVOKABLE QVariantMap describe(int row) const;
    Q_INVOKABLE bool setSynced(int row, bool synced);
    Q_INVOKABLE void download(int row);
    Q_INVOKABLE void resolveConflict(int conflict, bool keepLocal);
    Q_INVOKABLE bool addAccount(const QString &name);
    Q_INVOKABLE void syncNow();
    Q_INVOKABLE void setActive(bool active);
    Q_INVOKABLE void retranslate() { emit statusChanged(); }
    // The preview grid's view, by row: rows first to last on screen, and the
    // rows of tiles either side out to nearFirst and nearLast. scrolled says
    // it moved under the user's hand rather than being filled anew.
    Q_INVOKABLE void previewView(int first, int last, int nearFirst, int nearLast, bool scrolled);
    Q_INVOKABLE void previewTileSize(int pixels) { m_previews->setTileSize(pixels); }
    Q_INVOKABLE void stopPreviews() { m_previews->setView({}, {}, false); }
    // Scales the mouse wheel by the view's wheelGear property (see WheelGear).
    Q_INVOKABLE void gearWheel(QQuickItem *view) { WheelGear::install(view); }
    // Whether a folder shows each stack as one row, which Preview does and
    // Files doesn't. Returns the row that shows what was selected.
    Q_INVOKABLE int showStacks(bool on);
    // Opens Stack View on a row's photo; false when it isn't one.
    Q_INVOKABLE bool openStack(int row);
    // The row for the photo Stack View is on, to select when it closes.
    Q_INVOKABLE int stackRow();
    Stacks *stacks() { return m_stacks; }
    StackShare *stackShare() { return m_stackShare; }
    Previews *previews() { return m_previews; }

signals:
    void queryChanged();
    void locationChanged();
    void accountsChanged();
    void indexChanged();
    void statusChanged();
    void conflictsChanged();
    void notice(const QString &text);
    // The rows changed under the selection: select this row instead.
    void reselect(int row);

private:
    void loadAccounts();
    void cycle();
    void relist(int selectNode = -1);
    int rowOfNode(int node);
    QString uniqueDownloadPath(const QString &name) const;

    Options m_options;
    Index m_index;
    Rclone m_rclone;
    Delta *m_delta;
    SyncEngine *m_engine;
    Previews *m_previews;
    Stacks *m_stacks;
    StackShare *m_stackShare;
    StackSession *m_session;
    EntryModel *m_model;
    bool m_showStacks = false;
    QFileSystemWatcher *m_configWatcher;
    QTimer *m_poll;
    QTimer *m_reportSoon;
    QTimer *m_heartbeat;
    QStringList m_accounts;
    QHash<QString, QString> m_driveIds;
    bool m_loaded = false;
    QString m_query;
    int m_account = -1; // the account being browsed, or -1 for the list of accounts
    QString m_path;
    int m_itemCount = 0;
    int m_currentRow = -1;
    QString m_problem;
    QHash<QString, int> m_fullProgress; // accounts on their first listing: items so far
    QHash<QString, QString> m_deltaErrors;
    bool m_cyclePending = false;
    // The D downloads under way.
    struct Download {
        QString name;
        qint64 bytes = 0, totalBytes = 0;
        int files = 0, totalFiles = 0;
    };
    QList<Download *> m_downloads;
    QString m_lastDownload;
    QString m_lastDownloadError;
};
