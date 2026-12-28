#include "stackshare.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSqlQuery>
#include <QTimeZone>
#include <QTimer>

#include "index.h"
#include "rclone.h"

namespace {

constexpr int kVersion = 1;

QString timeText(qint64 ms) { return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC).toString(Qt::ISODateWithMs); }

// Why rclone failed: never empty, which would read as success.
QString reason(int code, const QByteArray &err) {
    const QString text = QString::fromUtf8(err).trimmed().section('\n', -1);
    return text.isEmpty() ? QStringLiteral("rclone %1").arg(code) : text;
}

qint64 parseTime(const QJsonValue &v) {
    const QDateTime t = QDateTime::fromString(v.toString(), Qt::ISODateWithMs);
    return t.isValid() ? t.toMSecsSinceEpoch() : 0;
}

} // namespace

StackShare::StackShare(Index *index, Stacks *stacks, Rclone *rclone, const QString &remotePath, const QString &scratchDir,
                       QObject *parent)
    : QObject(parent), m_index(index), m_stacks(stacks), m_rclone(rclone), m_remotePath(remotePath),
      m_scratchDir(scratchDir), m_soon(new QTimer(this)) {
    if (m_remotePath.isEmpty())
        return;
    QSqlQuery q(m_index->db());
    q.exec("SELECT key FROM meta WHERE key LIKE 'stacks.waiting.%'");
    while (q.next())
        m_waiting.insert(q.value(0).toString().section('.', 2));

    // A little after the last choice, so a run of votes goes up once.
    m_soon->setSingleShot(true);
    m_soon->setInterval(5000);
    connect(m_soon, &QTimer::timeout, this, [this] {
        const QSet<QString> accounts = m_waiting;
        for (const QString &a : accounts)
            share(a);
    });
    connect(m_stacks, &Stacks::changed, this, [this](const QString &account, bool byUser) {
        if (!byUser)
            return;
        ++m_made[account];
        setWaiting(account, true);
        m_soon->start();
    });
}

void StackShare::setDelay(int ms) { m_soon->setInterval(ms); }

QByteArray StackShare::write(const StackChoices &choices) {
    QJsonObject all;
    for (auto it = choices.cbegin(); it != choices.cend(); ++it) {
        QJsonObject c{{"path", it->path}};
        if (it->votesAt > 0) {
            c.insert("votes", it->votes);
            c.insert("votesAt", timeText(it->votesAt));
        }
        if (it->stackAt > 0) {
            c.insert("stack", it->stack);
            c.insert("stackAt", timeText(it->stackAt));
        }
        all.insert(it.key(), c);
    }
    return QJsonDocument(QJsonObject{{"version", kVersion}, {"choices", all}}).toJson();
}

StackShare::Reading StackShare::read(const QByteArray &json, StackChoices *choices) {
    const QJsonObject file = QJsonDocument::fromJson(json).object();
    if (!file.value("version").isDouble() || !file.value("choices").isObject())
        return Damaged;
    if (file.value("version").toInt() > kVersion)
        return Newer;
    const QJsonObject all = file.value("choices").toObject();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        StackChoice c;
        c.path = o.value("path").toString();
        c.votesAt = parseTime(o.value("votesAt"));
        if (c.votesAt > 0)
            c.votes = o.value("votes").toInt();
        c.stackAt = parseTime(o.value("stackAt"));
        if (c.stackAt > 0)
            c.stack = o.value("stack").toString();
        choices->insert(it.key(), c);
    }
    return Read;
}

// The file as the index last saw it; it differs once anyone has written it.
QString StackShare::stamp(const QString &account) const {
    const int node = m_index->find(m_index->accountIndex(account), m_remotePath);
    return node < 0 ? QString() : QStringLiteral("%1/%2").arg(m_index->node(node).mtime).arg(m_index->node(node).size);
}

void StackShare::check(const QString &account) {
    if (m_remotePath.isEmpty())
        return;
    const QString now = stamp(account);
    if (m_waiting.contains(account) || (!now.isEmpty() && now != meta("stacks.seen." + account)))
        share(account);
}

void StackShare::share(const QString &account) {
    if (m_running.contains(account)) {
        // Look again once the one under way is done.
        m_soon->start();
        return;
    }
    m_running.insert(account);
    const QString seen = stamp(account);
    m_rclone->run({"cat", account + ":" + m_remotePath}, [this, account, seen](int code, QByteArray out, QByteArray err) {
        // rclone's 3 and 4: no such folder, no such file. Any other failure
        // says nothing about the file, so nothing is written over it.
        const bool missing = code == 3 || code == 4;
        if (code != 0 && !missing) {
            finish(account, seen, reason(code, err));
            return;
        }
        StackChoices theirs;
        const Reading reading = missing ? Read : read(out, &theirs);
        if (reading == Newer) {
            m_running.remove(account);
            setMeta("stacks.seen." + account, seen);
            return;
        }
        // A damaged file is written afresh from what is known here. (OneDrive
        // keeps the damaged one in the file's version history.)
        m_stacks->merge(account, theirs);
        const StackChoices ours = m_stacks->choices(account);
        bool lacking = reading == Damaged;
        for (auto it = ours.cbegin(); it != ours.cend() && !lacking; ++it)
            lacking = !theirs.contains(it.key()) || !it->sameDecisions(theirs.value(it.key()));
        if (lacking)
            upload(account, seen);
        else
            finish(account, seen, QString());
    });
}

void StackShare::upload(const QString &account, const QString &seen) {
    const int made = m_made.value(account);
    const QString path = m_scratchDir + "/stacks-" + account + ".json";
    QDir().mkpath(m_scratchDir);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(write(m_stacks->choices(account))) < 0 || !file.commit()) {
        finish(account, seen, file.errorString());
        return;
    }
    m_rclone->run({"copyto", path, account + ":" + m_remotePath, "--ignore-times"},
                  [this, account, seen, made](int code, QByteArray, QByteArray err) {
                      const bool more = m_made.value(account) != made;
                      finish(account, seen, code == 0 ? QString() : reason(code, err));
                      if (code == 0 && more) {
                          // Voted on while it went up: once more.
                          setWaiting(account, true);
                          m_soon->start();
                      }
                  });
}

void StackShare::finish(const QString &account, const QString &seen, const QString &error) {
    m_running.remove(account);
    if (error.isEmpty()) {
        m_failing = false;
        setMeta("stacks.seen." + account, seen);
        // A choice made while the file was only being read is shared by the
        // timer it started.
        if (!m_soon->isActive())
            setWaiting(account, false);
        return;
    }
    // It is tried again at every check of OneDrive; say so once.
    if (!m_failing)
        emit failed(error);
    m_failing = true;
}

void StackShare::setWaiting(const QString &account, bool waiting) {
    if (waiting == m_waiting.contains(account))
        return;
    if (waiting)
        m_waiting.insert(account);
    else
        m_waiting.remove(account);
    setMeta("stacks.waiting." + account, waiting ? QStringLiteral("1") : QString());
}

QString StackShare::meta(const QString &key) const {
    QSqlQuery q(m_index->db());
    q.prepare("SELECT value FROM meta WHERE key = ?");
    q.addBindValue(key);
    return q.exec() && q.next() ? q.value(0).toString() : QString();
}

void StackShare::setMeta(const QString &key, const QString &value) {
    QSqlQuery q(m_index->db());
    q.prepare(value.isEmpty() ? "DELETE FROM meta WHERE key = ?" : "INSERT OR REPLACE INTO meta(key, value) VALUES(?, ?)");
    q.addBindValue(key);
    if (!value.isEmpty())
        q.addBindValue(value);
    q.exec();
}
