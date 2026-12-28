#include "delta.h"

#include <QDateTime>
#include <QEventLoopLocker>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

#include "index.h"

namespace {

const char *kSelect = "id,name,size,parentReference,folder,file,package,deleted,root,fileSystemInfo,"
                      "lastModifiedDateTime,specialFolder,photo";

qint64 parseTime(const QString &s) {
    const QDateTime t = QDateTime::fromString(s, Qt::ISODateWithMs);
    return t.isValid() ? t.toMSecsSinceEpoch() : 0;
}

} // namespace

Delta::Delta(Index *index, Rclone *rclone, QObject *parent)
    : QObject(parent), m_index(index), m_rclone(rclone), m_net(new QNetworkAccessManager(this)) {}

int Delta::applyPage(Index &index, int account, const QJsonObject &page, QSet<QString> *seen) {
    int changes = 0;
    for (const QJsonValue &v : page.value("value").toArray()) {
        const QJsonObject item = v.toObject();
        const QString id = item.value("id").toString();
        if (id.isEmpty())
            continue;
        if (item.contains("deleted")) {
            index.remove(account, id);
            ++changes;
            continue;
        }
        // The Personal Vault can't be listed and isn't wanted: leave it out,
        // and with it anything that names it as a parent.
        if (item.value("specialFolder").toObject().value("name").toString() == "vault")
            continue;
        ItemRecord r;
        r.id = id;
        r.name = item.value("name").toString();
        if (!item.contains("root"))
            r.parentId = item.value("parentReference").toObject().value("id").toString();
        r.dir = item.contains("folder") || item.contains("root");
        r.size = qint64(item.value("size").toDouble());
        const QString modified = item.value("fileSystemInfo").toObject().value("lastModifiedDateTime").toString();
        r.mtime = parseTime(modified.isEmpty() ? item.value("lastModifiedDateTime").toString() : modified);
        r.taken = parseTime(item.value("photo").toObject().value("takenDateTime").toString());
        index.upsert(account, r);
        if (seen)
            seen->insert(id);
        ++changes;
    }
    return changes;
}

void Delta::refresh(const QString &account) {
    if (m_runs.contains(account))
        return;
    auto *run = new Run;
    run->account = account;
    m_runs.insert(account, run);
    start(run);
}

void Delta::start(Run *run) {
    m_rclone->freshToken(run->account, run->refreshedToken, [this, run](Account a, QString error) {
        if (!error.isEmpty()) {
            finish(run, error);
            return;
        }
        run->token = a.accessToken;
        if (run->url.isEmpty()) {
            run->url = m_index->deltaLink(run->account);
            if (run->url.isEmpty()) {
                run->full = true;
                run->sinceRebuild.start();
                emit progress(run->account, 0, true);
                run->url = m_index->resumeLink(run->account);
                run->resumed = !run->url.isEmpty();
            }
            if (run->url.isEmpty()) {
                const QString drive = a.driveId.isEmpty() ? QStringLiteral("me/drive")
                                                          : QStringLiteral("drives/") + a.driveId;
                run->url = QStringLiteral("https://graph.microsoft.com/v1.0/%1/root/delta?$top=1000&$select=%2")
                               .arg(drive, kSelect);
            }
        }
        fetch(run);
    });
}

void Delta::fetch(Run *run) {
    QNetworkRequest request{QUrl(run->url)};
    request.setRawHeader("Authorization", "Bearer " + run->token.toUtf8());
    request.setTransferTimeout(60000);
    QNetworkReply *reply = m_net->get(request);
    auto *locker = new QEventLoopLocker;
    connect(reply, &QNetworkReply::finished, this, [this, run, reply, locker] {
        delete locker;
        handle(run, reply);
        reply->deleteLater();
    });
}

void Delta::handle(Run *run, QNetworkReply *reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();

    if (status == 401 && !run->refreshedToken) {
        run->refreshedToken = true;
        start(run);
        return;
    }
    if (status == 410) {
        // The saved link is too old for Graph to answer from: list it all again.
        m_index->setDeltaLink(run->account, QString());
        run->url.clear();
        start(run);
        return;
    }
    if ((status == 429 || status >= 500 || status == 0) && run->retries < 6) {
        ++run->retries;
        const int wait = reply->hasRawHeader("Retry-After") ? reply->rawHeader("Retry-After").toInt()
                                                            : 5 << run->retries;
        QTimer::singleShot(qBound(1, wait, 300) * 1000, this, [this, run] { fetch(run); });
        return;
    }
    if (status != 200 && run->resumed) {
        // The unfinished listing's link has expired: start that listing over.
        m_index->setResumeLink(run->account, QString());
        run->resumed = false;
        run->url.clear();
        start(run);
        return;
    }
    if (status != 200) {
        const QString message = QJsonDocument::fromJson(body).object().value("error").toObject().value("message").toString();
        finish(run, message.isEmpty() ? reply->errorString() : message);
        return;
    }
    run->retries = 0;

    const QJsonObject page = QJsonDocument::fromJson(body).object();
    const int account = m_index->accountIndex(run->account);
    m_index->begin();
    run->changes += applyPage(*m_index, account, page, run->full ? &run->seen : nullptr);
    m_index->commit();
    ++run->pages;

    const QString next = page.value("@odata.nextLink").toString();
    if (!next.isEmpty()) {
        // Show the first listing filling in, without relinking 70,000 items
        // on every page.
        if (run->full) {
            m_index->setResumeLink(run->account, next);
            emit progress(run->account, int(run->seen.size()), true);
            if (run->pages == 1 || run->sinceRebuild.elapsed() > 3000) {
                m_index->rebuild();
                run->sinceRebuild.restart();
            }
        }
        run->url = next;
        fetch(run);
        return;
    }

    if (run->full && !run->resumed) {
        // Whatever a full listing didn't mention is gone. (A resumed listing
        // didn't see the pages before it stopped, so it can't tell.)
        m_index->begin();
        const int count = m_index->sweep(account, run->seen);
        m_index->commit();
        run->changes += count;
    }
    m_index->setDeltaLink(run->account, page.value("@odata.deltaLink").toString());
    m_index->setResumeLink(run->account, QString());
    if (run->changes > 0)
        m_index->rebuild();
    finish(run, QString());
}

void Delta::finish(Run *run, const QString &error) {
    m_runs.remove(run->account);
    emit finished(run->account, run->changes, error);
    delete run;
}
