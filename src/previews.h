#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>
#include <functional>

class Index;
class QNetworkAccessManager;
class QTimer;

// Thumbnails for the preview grid, from OneDrive's own thumbnail service, so
// nothing is downloaded whole. Each picture comes in two steps: a coarse one
// (OneDrive's "small", a few kilobytes) to show at once, then a sharper one
// sized to the tiles. They are kept on disk, so a folder seen before shows at
// once.
//
// What to fetch follows the view: the tiles on screen first, then the two
// rows either side of it, top to bottom, coarse before sharp. A tile scrolled
// into view waits a moment before anything is asked for it, so flicking past
// a thousand photos asks for none of them; one scrolled away gets no new work.
class Previews : public QObject {
    Q_OBJECT

public:
    // One thumbnail request: its outcome is an HTTP status, the image, and
    // for 429 or 503, how long to wait (seconds).
    using Reply = std::function<void(int status, const QByteArray &image, int retryAfter)>;
    using Fetch = std::function<void(const QString &account, const QString &itemId, const QString &size, Reply reply)>;
    // An account's OneDrive id and a token good for a few minutes; force asks
    // rclone for a new one.
    using Token = std::function<void(const QString &account, bool force,
                                     std::function<void(QString driveId, QString token, QString error)>)>;

    struct Options {
        QString cacheDir;      // the thumbnails kept on disk
        int delayMs = 1200;    // how long a tile scrolled into view waits
        // Requests at once. Graph answers sixteen together about as fast as
        // one (they share one HTTP/2 connection), and says when to slow down.
        int concurrency = 16;
    };

    Previews(Index *index, const Options &options, QObject *parent = nullptr);

    // How thumbnails are fetched: Microsoft Graph by default; the tests
    // answer from memory.
    void setFetch(Fetch fetch) { m_fetch = std::move(fetch); }
    void setToken(Token token) { m_token = std::move(token); }

    // Pictures and videos: what OneDrive makes thumbnails of that a preview
    // is for.
    static bool previewable(const QString &name);

    // What the grid is showing: the nodes on screen and those in the rows
    // either side, each in order. scrolled says the view moved under the
    // user's hand, so newly shown tiles wait before loading; a view just
    // filled (a folder opened) loads at once.
    void setView(const QVector<int> &visible, const QVector<int> &nearby, bool scrolled);
    // The tile's size in device pixels, which picks the sharp thumbnail.
    void setTileSize(int pixels);
    QString sharpSize() const { return m_tileSize <= 176 ? QStringLiteral("medium") : QStringLiteral("large"); }

    // Stack View's photos, the most wanted first: closeUps get a picture to
    // fill the window with, strip a small one. They come before the grid's.
    void setCloseUps(const QVector<int> &closeUps, const QVector<int> &strip);
    QString closeUpUrl(int node) const;

    // For the grid: file URLs of the coarse and sharp thumbnails it has, and
    // what is under way: "loading" (the coarse one), "enhancing" (the sharp
    // one), "none" (OneDrive has no thumbnail), or "".
    QString coarseUrl(int node) const;
    QString sharpUrl(int node) const;
    QString state(int node) const;

    int inFlight() const { return m_inFlight; }
    // The index changed: an edited file's thumbnails are other files now.
    void recheck();

signals:
    void changed(int node);

private:
    struct Entry {
        qint64 eligibleAt = std::numeric_limits<qint64>::max();
        bool checked = false;   // the disk looked at for what is cached
        bool coarse = false, closeUp = false, none = false;
        QString sharp;          // the size of the sharp one on disk, if any
        QString loading;        // the size being fetched, if any
        QString failed;         // a size that failed this session
    };
    struct Job {
        int node;
        QString size;
    };

    QString file(int node, const QString &size) const;
    Entry &entry(int node);
    bool nextCloseUp(Job *job);
    bool next(Job *job, qint64 *wakeAt);
    void schedule();
    void start(const Job &job);
    void finish(int node, const QString &size, int status, const QByteArray &image, int retryAfter);
    void graphFetch(const QString &account, const QString &itemId, const QString &size, Reply reply, bool retried);

    Index *m_index;
    Options m_options;
    Fetch m_fetch;
    Token m_token;
    QNetworkAccessManager *m_net = nullptr;
    QTimer *m_wake;
    QHash<int, Entry> m_entries;
    QVector<int> m_visible, m_nearby, m_closeUps, m_strip;
    QSet<int> m_wanted;
    int m_tileSize = 256;
    int m_inFlight = 0;
    qint64 m_pausedUntil = 0;
    struct Credentials {
        QString driveId, token;
        qint64 fetched = 0;
    };
    QHash<QString, Credentials> m_credentials;
};
