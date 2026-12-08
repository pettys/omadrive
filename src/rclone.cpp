#include "rclone.h"

#include <QDir>
#include <QEventLoopLocker>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

Rclone::Rclone(QObject *parent) : QObject(parent) {}

bool Rclone::available() const { return !QStandardPaths::findExecutable(m_program).isEmpty() || QFile::exists(m_program); }

void Rclone::run(const QStringList &args, std::function<void(int, QByteArray, QByteArray)> done) {
    auto *process = new QProcess(this);
    auto *locker = new QEventLoopLocker;
    connect(process, &QProcess::finished, this, [process, locker, done](int code, QProcess::ExitStatus status) {
        done(status == QProcess::NormalExit ? code : -1, process->readAllStandardOutput(),
             process->readAllStandardError());
        process->deleteLater();
        delete locker;
    });
    connect(process, &QProcess::errorOccurred, this, [process, locker, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        done(-1, {}, process->errorString().toUtf8());
        process->deleteLater();
        delete locker;
    });
    process->start(m_program, args);
}

QList<Account> Rclone::parseConfigDump(const QByteArray &json) {
    QList<Account> accounts;
    const QJsonObject remotes = QJsonDocument::fromJson(json).object();
    for (auto it = remotes.begin(); it != remotes.end(); ++it) {
        const QJsonObject r = it.value().toObject();
        if (r.value("type").toString() != "onedrive")
            continue;
        Account a;
        a.name = it.key();
        a.driveId = r.value("drive_id").toString();
        a.driveType = r.value("drive_type").toString();
        const QJsonObject token = QJsonDocument::fromJson(r.value("token").toString().toUtf8()).object();
        a.accessToken = token.value("access_token").toString();
        a.expiry = QDateTime::fromString(token.value("expiry").toString(), Qt::ISODateWithMs);
        accounts.append(a);
    }
    std::sort(accounts.begin(), accounts.end(), [](const Account &a, const Account &b) { return a.name < b.name; });
    return accounts;
}

void Rclone::loadAccounts(std::function<void(QList<Account>, QString)> done) {
    run({"config", "dump"}, [done](int code, QByteArray out, QByteArray err) {
        if (code != 0)
            done({}, QString::fromUtf8(err).trimmed());
        else
            done(parseConfigDump(out), QString());
    });
}

void Rclone::freshToken(const QString &remote, bool force, std::function<void(Account, QString)> done) {
    loadAccounts([this, remote, force, done](QList<Account> accounts, QString error) {
        Account found;
        for (const Account &a : accounts)
            if (a.name == remote)
                found = a;
        if (!error.isEmpty() || found.name.isEmpty()) {
            done({}, error.isEmpty() ? QStringLiteral("no rclone remote named %1").arg(remote) : error);
            return;
        }
        const bool stale = !found.expiry.isValid() || found.expiry < QDateTime::currentDateTimeUtc().addSecs(300);
        if (!force && !stale && !found.accessToken.isEmpty()) {
            done(found, QString());
            return;
        }
        // Any authenticated call makes rclone refresh the token and write it
        // back to its config; `about` is one of the cheapest.
        run({"about", remote + ":", "--json"}, [this, remote, done](int code, QByteArray, QByteArray err) {
            if (code != 0) {
                done({}, QString::fromUtf8(err).trimmed().section('\n', -1));
                return;
            }
            loadAccounts([remote, done](QList<Account> accounts, QString error) {
                for (const Account &a : accounts)
                    if (a.name == remote) {
                        done(a, QString());
                        return;
                    }
                done({}, error);
            });
        });
    });
}

QString Rclone::configPath() const {
    if (qEnvironmentVariableIsSet("RCLONE_CONFIG"))
        return qEnvironmentVariable("RCLONE_CONFIG");
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/rclone/rclone.conf";
}
