#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

// What Omadrive knows about one OneDrive account, read from rclone's config: rclone
// owns the sign-in, keeps the token fresh, and moves the files.
struct Account {
    QString name;      // the rclone remote
    QString driveId;
    QString driveType; // personal, business, documentLibrary
    QString accessToken;
    QDateTime expiry;
};

class Rclone : public QObject {
    Q_OBJECT

public:
    explicit Rclone(QObject *parent = nullptr);

    QString program() const { return m_program; }
    void setProgram(const QString &program) { m_program = program; }
    bool available() const;

    // The OneDrive remotes in rclone's config, from `rclone config dump`.
    // Runs asynchronously; the callback gets the accounts or an error.
    void loadAccounts(std::function<void(QList<Account>, QString)> done);
    // A token good for a few minutes more. When rclone's has expired (or is
    // about to), `rclone about` makes rclone refresh and save it first.
    void freshToken(const QString &remote, bool force, std::function<void(Account, QString)> done);
    // Where rclone keeps its config, so the app can watch it for new accounts.
    QString configPath() const;

    // Runs rclone; the callback gets its exit code, output and errors.
    void run(const QStringList &args, std::function<void(int, QByteArray, QByteArray)> done);

    static QList<Account> parseConfigDump(const QByteArray &json);

private:
    QString m_program = "rclone";
};
