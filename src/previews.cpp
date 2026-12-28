#include "previews.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <limits>

#include "index.h"

namespace {

constexpr qint64 kNever = std::numeric_limits<qint64>::max();

// OneDrive scales a picture to fit any box it is asked for this way.
const QString kCloseUp = QStringLiteral("c1920x1920");

qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }

} // namespace

Previews::Previews(Index *index, const Options &options, QObject *parent)
    : QObject(parent), m_index(index), m_options(options), m_wake(new QTimer(this)) {
    m_wake->setSingleShot(true);
    connect(m_wake, &QTimer::timeout, this, &Previews::schedule);
    m_fetch = [this](const QString &account, const QString &itemId, const QString &size, Reply reply) {
        graphFetch(account, itemId, size, std::move(reply), false);
    };
}

bool Previews::previewable(const QString &name) {
    static const QSet<QString> kinds{
        // Pictures, camera raw included: OneDrive renders those too.
        "jpg", "jpeg", "png", "gif", "bmp", "webp", "heic", "heif", "avif", "tif", "tiff",
        "nef", "cr2", "cr3", "arw", "dng", "orf", "rw2", "raf",
        // Videos, which get a frame.
        "mp4", "mov", "m4v", "avi", "mkv", "wmv", "3gp", "webm"};
    return kinds.contains(QFileInfo(name).suffix().toLower());
}

// A thumbnail on disk is named for the item and its modification time, so an
// edited photo gets new ones and the old ones are simply never asked for again.
QString Previews::file(int node, const QString &size) const {
    const Index::Node &n = m_index->node(node);
    QString id = n.id;
    id.replace('/', '_');
    return QStringLiteral("%1/%2/%3-%4-%5.jpg")
        .arg(m_options.cacheDir, m_index->accountName(n.account), id, QString::number(n.mtime), size);
}

Previews::Entry &Previews::entry(int node) {
    Entry &e = m_entries[node];
    if (!e.checked) {
        e.checked = true;
        e.none = QFileInfo::exists(file(node, "none"));
        e.coarse = QFileInfo::exists(file(node, "small"));
        e.closeUp = QFileInfo::exists(file(node, kCloseUp));
        // A large one serves small tiles as well as a medium one would.
        e.sharp = QFileInfo::exists(file(node, "large"))    ? QStringLiteral("large")
                : QFileInfo::exists(file(node, "medium"))   ? QStringLiteral("medium")
                                                            : QString();
    }
    return e;
}

void Previews::recheck() {
    const QList<int> nodes = m_entries.keys();
    for (int n : nodes) {
        if (n >= m_index->nodeCount()) {
            m_entries.remove(n);
            continue;
        }
        m_entries[n].checked = false;
        entry(n);
        emit changed(n);
    }
}

QString Previews::coarseUrl(int node) const {
    const auto it = m_entries.constFind(node);
    return it != m_entries.cend() && it->coarse ? QUrl::fromLocalFile(file(node, "small")).toString() : QString();
}

QString Previews::sharpUrl(int node) const {
    const auto it = m_entries.constFind(node);
    return it != m_entries.cend() && !it->sharp.isEmpty() ? QUrl::fromLocalFile(file(node, it->sharp)).toString()
                                                          : QString();
}

QString Previews::closeUpUrl(int node) const {
    const auto it = m_entries.constFind(node);
    return it != m_entries.cend() && it->closeUp ? QUrl::fromLocalFile(file(node, kCloseUp)).toString() : QString();
}

QString Previews::state(int node) const {
    const auto it = m_entries.constFind(node);
    if (it == m_entries.cend())
        return QString();
    if (it->none)
        return QStringLiteral("none");
    if (it->loading == "small")
        return QStringLiteral("loading");
    if (!it->loading.isEmpty())
        return QStringLiteral("enhancing");
    return QString();
}

void Previews::setView(const QVector<int> &visible, const QVector<int> &nearby, bool scrolled) {
    QSet<int> wanted;
    for (int n : visible)
        if (n >= 0 && previewable(m_index->node(n).name))
            wanted.insert(n);
    for (int n : nearby)
        if (n >= 0 && previewable(m_index->node(n).name))
            wanted.insert(n);
    const qint64 t = now();
    for (int n : wanted)
        if (!m_wanted.contains(n)) {
            Entry &e = entry(n);
            e.eligibleAt = scrolled ? t + m_options.delayMs : t;
            // A thumbnail that failed gets another try each time it's shown.
            e.failed.clear();
            emit changed(n);
        }
    for (int n : std::as_const(m_wanted))
        if (!wanted.contains(n))
            m_entries[n].eligibleAt = kNever;
    m_wanted = wanted;
    m_visible = visible;
    m_nearby = nearby;
    schedule();
}

void Previews::setCloseUps(const QVector<int> &closeUps, const QVector<int> &strip) {
    // One that failed gets another try when it is wanted anew.
    const QSet<int> before(m_strip.cbegin(), m_strip.cend());
    for (int n : strip)
        if (!before.contains(n)) {
            entry(n).failed.clear();
            emit changed(n);
        }
    m_closeUps = closeUps;
    m_strip = strip;
    schedule();
}

// Every small one, so the band fills; then the photos themselves.
bool Previews::nextCloseUp(Job *job) {
    for (int n : m_strip) {
        const Entry &e = entry(n);
        if (e.loading.isEmpty() && !e.none && !e.coarse && e.failed != "small") {
            *job = {n, QStringLiteral("small")};
            return true;
        }
    }
    for (int n : m_closeUps) {
        const Entry &e = entry(n);
        if (e.loading.isEmpty() && !e.none && !e.closeUp && e.failed != kCloseUp) {
            *job = {n, kCloseUp};
            return true;
        }
    }
    return false;
}

void Previews::setTileSize(int pixels) {
    if (pixels == m_tileSize)
        return;
    m_tileSize = pixels;
    schedule();
}

// The next thumbnail to ask for, by the order of the view: on screen before
// nearby, and within each, every coarse one before any sharp one. A tile
// still waiting out its delay sets when to look again.
bool Previews::next(Job *job, qint64 *wakeAt) {
    const qint64 t = now();
    const QString sharp = sharpSize();
    for (const QVector<int> *list : {&m_visible, &m_nearby}) {
        for (const bool coarseStage : {true, false}) {
            for (int n : *list) {
                if (!m_wanted.contains(n))
                    continue;
                Entry &e = entry(n);
                if (!e.loading.isEmpty() || e.none)
                    continue;
                const QString size = coarseStage ? QStringLiteral("small") : sharp;
                const bool needed = coarseStage ? !e.coarse
                                                : e.coarse && (e.sharp.isEmpty() || (e.sharp == "medium" && sharp == "large"));
                if (!needed || e.failed == size)
                    continue;
                if (e.eligibleAt > t) {
                    *wakeAt = qMin(*wakeAt, e.eligibleAt);
                    continue;
                }
                *job = {n, size};
                return true;
            }
        }
    }
    return false;
}

void Previews::schedule() {
    const qint64 t = now();
    if (t < m_pausedUntil) {
        m_wake->start(int(m_pausedUntil - t));
        return;
    }
    qint64 wakeAt = kNever;
    Job job;
    while (m_inFlight < m_options.concurrency && (nextCloseUp(&job) || next(&job, &wakeAt)))
        start(job);
    if (wakeAt != kNever)
        m_wake->start(int(qMax<qint64>(0, wakeAt - t)));
}

void Previews::start(const Job &job) {
    Entry &e = entry(job.node);
    e.loading = job.size;
    ++m_inFlight;
    emit changed(job.node);
    const Index::Node &n = m_index->node(job.node);
    const int node = job.node;
    const QString size = job.size;
    m_fetch(m_index->accountName(n.account), n.id, size,
            [this, node, size](int status, const QByteArray &image, int retryAfter) {
                finish(node, size, status, image, retryAfter);
            });
}

void Previews::finish(int node, const QString &size, int status, const QByteArray &image, int retryAfter) {
    --m_inFlight;
    Entry &e = entry(node);
    e.loading.clear();
    if (status == 200 && !image.isEmpty()) {
        const QString path = file(node, size);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile out(path);
        if (out.open(QIODevice::WriteOnly) && out.write(image) == image.size() && out.commit()) {
            if (size == "small")
                e.coarse = true;
            else if (size == kCloseUp)
                e.closeUp = true;
            else
                e.sharp = size;
        } else {
            e.failed = size;
        }
    } else if (status == 404 && size == "small") {
        // OneDrive makes none for this file: remember that, here and on disk.
        e.none = true;
        const QString path = file(node, "none");
        QDir().mkpath(QFileInfo(path).absolutePath());
        // Unwritten, it is only asked for again next time.
        QFile marker(path);
        [[maybe_unused]] const bool written = marker.open(QIODevice::WriteOnly);
    } else if (status == 429 || status == 503 || status == 0 || status >= 500) {
        // Throttled or unreachable: everything waits, and this one is asked
        // for again once it may be.
        m_pausedUntil = now() + qBound(1, retryAfter > 0 ? retryAfter : 5, 120) * 1000;
    } else {
        e.failed = size;
    }
    emit changed(node);
    schedule();
}

// ---- Microsoft Graph --------------------------------------------------------

void Previews::graphFetch(const QString &account, const QString &itemId, const QString &size, Reply reply, bool retried) {
    auto request = [this, account, itemId, size, reply, retried](const Credentials &c) {
        if (!m_net)
            m_net = new QNetworkAccessManager(this);
        const QString drive = c.driveId.isEmpty() ? QStringLiteral("me/drive") : QStringLiteral("drives/") + c.driveId;
        // .../content answers with a redirect to the image itself, so one
        // request does it.
        QNetworkRequest r(QUrl(QStringLiteral("https://graph.microsoft.com/v1.0/%1/items/%2/thumbnails/0/%3/content")
                                   .arg(drive, QString::fromUtf8(QUrl::toPercentEncoding(itemId)), size)));
        r.setRawHeader("Authorization", "Bearer " + c.token.toUtf8());
        r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        r.setTransferTimeout(30000);
        QNetworkReply *net = m_net->get(r);
        connect(net, &QNetworkReply::finished, this, [this, net, account, itemId, size, reply, retried] {
            net->deleteLater();
            const int status = net->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 401 && !retried) {
                m_credentials.remove(account);
                graphFetch(account, itemId, size, reply, true);
                return;
            }
            reply(status, status == 200 ? net->readAll() : QByteArray(), net->rawHeader("Retry-After").toInt());
        });
    };

    // rclone's token is good for at least five minutes once fresh; asking it
    // starts a process, so one answer serves four minutes of thumbnails.
    const auto it = m_credentials.constFind(account);
    if (!retried && it != m_credentials.cend() && now() - it->fetched < 4 * 60 * 1000) {
        request(*it);
        return;
    }
    if (!m_token) {
        reply(0, {}, 0);
        return;
    }
    m_token(account, retried, [this, account, request, reply](QString driveId, QString token, QString error) {
        if (!error.isEmpty() || token.isEmpty()) {
            reply(401, {}, 0);
            return;
        }
        Credentials c{driveId, token, now()};
        m_credentials.insert(account, c);
        request(c);
    });
}
