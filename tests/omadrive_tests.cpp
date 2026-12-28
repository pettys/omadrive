#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

#include <QDirIterator>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTimeZone>
#include <thread>

#include "backend.h"
#include "delta.h"
#include "index.h"
#include "instance.h"
#include "previews.h"
#include "rclone.h"
#include "syncengine.h"
#include "syncplan.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Moves a file's modification time this many seconds into the future.
void touch(const QString &path, int seconds) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(seconds), QFileDevice::FileModificationTime));
}

// One item as Graph's delta feed sends it.
QJsonObject driveItem(const QString &id, const QString &parent, const QString &name, bool dir, qint64 size,
                      const QString &modified = "2025-01-02T03:04:05Z") {
    QJsonObject o{{"id", id},
                  {"name", name},
                  {"size", double(size)},
                  {"parentReference", QJsonObject{{"id", parent}}},
                  {"fileSystemInfo", QJsonObject{{"lastModifiedDateTime", modified}}}};
    o.insert(dir ? "folder" : "file", QJsonObject{});
    return o;
}

// A small drive: Docs (two reports and Taxes/2025.xlsx), notes.txt, and a
// Personal Vault that must stay out of the index.
QJsonObject samplePage() {
    QJsonObject root{{"id", "root"}, {"name", "root"}, {"root", QJsonObject{}}, {"folder", QJsonObject{}}};
    QJsonObject vault = driveItem("v1", "root", "Personal Vault", true, 0);
    vault.insert("specialFolder", QJsonObject{{"name", "vault"}});
    const QJsonArray items{root,
                           driveItem("d1", "root", "Docs", true, 600),
                           driveItem("d2", "d1", "Taxes", true, 300),
                           driveItem("f1", "d1", "report 2.pdf", false, 100),
                           driveItem("f2", "d1", "report 10.pdf", false, 200),
                           driveItem("f3", "d2", "2025.xlsx", false, 300),
                           driveItem("f4", "root", "notes.txt", false, 5),
                           vault,
                           driveItem("v2", "v1", "secret.txt", false, 9)};
    return QJsonObject{{"value", items}};
}

// Each action as "path:Kind", for comparing plans at a glance.
QStringList kinds(const QVector<SyncAction> &actions) {
    static const char *names[] = {"Download", "Upload", "DeleteRemote", "TrashLocal", "Conflict", "Record", "Forget"};
    QStringList out;
    for (const SyncAction &a : actions)
        out << a.path + ':' + names[a.kind];
    return out;
}

// An rclone that knows copy, copyto and deletefile, where "<account>:" is a
// folder of that name under the fake OneDrive.
QString fakeRclone(const QString &remoteDir) {
    const QString command = remoteDir + "/rclone";
    write(command, "#!/bin/bash\n"
                   "R='" + remoteDir.toUtf8() + "'\n"
                   "map() { case \"$1\" in *:*) echo \"$R/${1%%:*}/${1#*:}\";; *) echo \"$1\";; esac; }\n"
                   "cmd=$1; shift\n"
                   "case $cmd in\n"
                   "copy) src=$(map \"$1\"); dst=$(map \"$2\"); shift 2; list=\n"
                   "  while [ $# -gt 0 ]; do [ \"$1\" = --files-from-raw ] && list=$2; shift; done\n"
                   "  while IFS= read -r f; do [ -z \"$f\" ] && continue; mkdir -p \"$(dirname \"$dst/$f\")\"; "
                   "cp -p \"$src/$f\" \"$dst/$f\" || exit 1; done < \"$list\";;\n"
                   "copyto) mkdir -p \"$(dirname \"$(map \"$2\")\")\"; cp -p \"$(map \"$1\")\" \"$(map \"$2\")\";;\n"
                   "deletefile) rm \"$(map \"$1\")\";;\n"
                   "cat) f=$(map \"$1\"); [ -e \"$R/offline\" ] && exit 1; [ -e \"$f\" ] || exit 3; cat \"$f\";;\n"
                   "*) exit 1;;\n"
                   "esac\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

// Makes the index match a fake OneDrive folder, as a full delta listing would.
void mirror(Index &index, const QString &accountDir) {
    QJsonArray items{QJsonObject{{"id", "root"}, {"name", "root"}, {"root", QJsonObject{}}, {"folder", QJsonObject{}}}};
    const QDir base(accountDir);
    for (QDirIterator it(accountDir, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();) {
        it.next();
        const QString rel = base.relativeFilePath(it.filePath());
        const QString parent = rel.contains('/') ? rel.section('/', 0, -2) : QString("root");
        const QFileInfo info = it.fileInfo();
        items.append(driveItem(rel, parent, info.fileName(), info.isDir(), info.isDir() ? 0 : info.size(),
                               info.lastModified(QTimeZone::UTC).toString(Qt::ISODateWithMs)));
    }
    const int acc = index.accountIndex(QFileInfo(accountDir).fileName());
    QSet<QString> seen;
    index.begin();
    Delta::applyPage(index, acc, QJsonObject{{"value", items}}, &seen);
    index.sweep(acc, seen);
    index.commit();
    index.rebuild();
}

Backend::Options testOptions(const QString &dir) {
    Backend::Options o;
    o.localRoot = dir + "/local";
    o.downloadsDir = dir + "/downloads";
    // Never the user's own rclone, or their OneDrive.
    o.rclone = dir + "/no-rclone";
    o.start = false;
    return o;
}

void fill(Backend &backend) {
    backend.setAccounts({"one"});
    Delta::applyPage(*backend.index(), backend.index()->accountIndex("one"), samplePage(), nullptr);
    backend.index()->rebuild();
}


// A folder of pictures, a video and a text file, for the preview tests.
int fillPictures(Index &index) {
    QJsonArray items{QJsonObject{{"id", "root"}, {"name", "root"}, {"root", QJsonObject{}}, {"folder", QJsonObject{}}}};
    for (const char *name : {"a.jpg", "b.jpg", "c.jpg", "d.jpg", "e.jpg", "clip.mp4", "notes.txt"})
        items.append(driveItem(QString("id-") + name, "root", name, false, 1000));
    const int acc = index.accountIndex("one");
    index.begin();
    Delta::applyPage(index, acc, QJsonObject{{"value", items}}, nullptr);
    index.commit();
    index.rebuild();
    return acc;
}

// A folder of photos: a burst of four (one saved out of name order), a pair,
// one alone, a scan with no time, and a video taken during the burst.
int fillTakes(Index &index) {
    QJsonArray items{QJsonObject{{"id", "root"}, {"name", "root"}, {"root", QJsonObject{}}, {"folder", QJsonObject{}}}};
    const QList<QPair<const char *, const char *>> photos{
        {"a.jpg", "10:00:00"}, {"b.jpg", "10:00:08"}, {"c.jpg", "10:00:16"}, {"d.jpg", "10:00:04"},
        {"e.jpg", "11:00:00"}, {"f.jpg", "11:00:10"}, {"g.jpg", "11:00:21"}, {"scan.jpg", ""}, {"clip.mp4", "10:00:05"}};
    for (const auto &[name, time] : photos) {
        QJsonObject o = driveItem(QString("id-") + name, "root", name, false, 1000);
        if (*time)
            o.insert("photo", QJsonObject{{"takenDateTime", QString("2008-05-31T%1Z").arg(time)}});
        items.append(o);
    }
    const int acc = index.accountIndex("one");
    index.begin();
    Delta::applyPage(index, acc, QJsonObject{{"value", items}}, nullptr);
    index.commit();
    index.rebuild();
    return acc;
}

QStringList names(const Index &index, const QVector<int> &nodes) {
    QStringList out;
    for (int n : nodes)
        out << index.node(n).name.section('.', 0, 0);
    return out;
}

// A thumbnail service that writes down what it was asked for, and answers
// on the next turn of the event loop unless told to hold its answers.
struct FakeThumbnails {
    QStringList asked;
    QHash<QString, int> status; // name/size -> status; 200 when not listed
    bool hold = false;
    QList<std::function<void()>> held;

    Previews::Fetch fetch(Index &index, int account) {
        return [this, &index, account](const QString &, const QString &itemId, const QString &size, Previews::Reply reply) {
            const QString name = index.node(index.find(account, itemId.mid(3))).name;
            const QString key = name + "/" + size;
            asked << key;
            const int code = status.value(key, 200);
            auto answer = [reply, code, key] {
                // Throttled, it says to wait a second, as Graph's Retry-After does.
                reply(code, code == 200 ? ("image " + key).toUtf8() : QByteArray(), code == 429 ? 1 : 0);
            };
            if (hold)
                held << answer;
            else
                QTimer::singleShot(0, answer);
        };
    }
};
} // namespace

class OmadriveTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_data;

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        // Unsyncing moves files to the trash: a temp one, never the user's.
        QVERIFY(m_data.isValid());
        qputenv("XDG_DATA_HOME", m_data.path().toUtf8());
        // And the window's remembered view: never the user's own.
        qputenv("XDG_CONFIG_HOME", (m_data.path() + "/config").toUtf8());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // ---- The index ---------------------------------------------------------

    void indexBuildsTheTreeFromDeltaPages() {
        Index index;
        QVERIFY(index.open(":memory:"));
        const int acc = index.accountIndex("one");
        QSet<QString> seen;
        Delta::applyPage(index, acc, samplePage(), &seen);
        index.rebuild();

        QCOMPARE(index.itemCount(), 6);
        const int docs = index.find(acc, "Docs");
        QVERIFY(docs >= 0);
        QVERIFY(index.node(docs).dir);
        QCOMPARE(index.children(docs).size(), 3);
        // Folders first, then names in natural order.
        QCOMPARE(index.node(index.children(docs)[0]).name, QString("Taxes"));
        QCOMPARE(index.node(index.children(docs)[1]).name, QString("report 2.pdf"));
        QCOMPARE(index.node(index.children(docs)[2]).name, QString("report 10.pdf"));
        QVERIFY(index.find(acc, "Docs/Taxes/2025.xlsx") >= 0);
        // The vault and what is in it stay out.
        QCOMPARE(index.find(acc, "Personal Vault"), -1);
        QVERIFY(index.search("secret").isEmpty());

        // A later page deletes one item and renames a folder.
        QJsonArray changes{
            QJsonObject{{"id", "f2"}, {"deleted", QJsonObject{}}},
            driveItem("d2", "d1", "Tax", true, 0),
        };
        Delta::applyPage(index, acc, QJsonObject{{"value", changes}}, nullptr);
        index.rebuild();
        QCOMPARE(index.find(acc, "Docs/report 10.pdf"), -1);
        QVERIFY(index.find(acc, "Docs/Tax/2025.xlsx") >= 0);
    }

    void indexSearchRanksNamesFirst() {
        Index index;
        QVERIFY(index.open(":memory:"));
        Delta::applyPage(index, 0, samplePage(), nullptr);
        index.rebuild();
        const QVector<int> hits = index.search("REPORT");
        QCOMPARE(hits.size(), 2);
        // Every word must match, anywhere in the path.
        QCOMPARE(index.search("tax 2025").size(), 1);
        QCOMPARE(index.node(index.search("tax 2025")[0]).path, QString("Docs/Taxes/2025.xlsx"));
        // An exact name beats one that only contains the word.
        const QVector<int> docs = index.search("docs");
        QCOMPARE(index.node(docs[0]).path, QString("Docs"));
    }

    void indexPersists() {
        QTemporaryDir dir;
        {
            Index index;
            QVERIFY(index.open(dir.filePath("index.db")));
            const int acc = index.accountIndex("one");
            index.begin();
            Delta::applyPage(index, acc, samplePage(), nullptr);
            index.commit();
            index.setDeltaLink("one", "https://example.invalid/delta?token=1");
        }
        Index index;
        QVERIFY(index.open(dir.filePath("index.db")));
        QCOMPARE(index.itemCount(), 6);
        QCOMPARE(index.deltaLink("one"), QString("https://example.invalid/delta?token=1"));
    }

    void fullListingSweepsWhatItDidNotSee() {
        Index index;
        QVERIFY(index.open(":memory:"));
        Delta::applyPage(index, 0, samplePage(), nullptr);
        QSet<QString> seen{"root", "d1"};
        // The vault's contents arrive with no parent; a sweep takes them too.
        QCOMPARE(index.sweep(0, seen), 6);
        index.rebuild();
        QCOMPARE(index.itemCount(), 1);
    }

    // ---- The planner -------------------------------------------------------

    void plannerCopiesNewFilesBothWays() {
        const auto actions = planSync({{"a", {1000, 1}}}, {{"b", {1000, 2}}}, {}, {});
        QCOMPARE(kinds(actions), QStringList({"a:Download", "b:Upload"}));
    }

    void plannerFollowsTheSideThatChanged() {
        const QHash<QString, BaseEntry> base{{"a", {{10000, 1}, {10000, 1}, true}}, {"b", {{10000, 1}, {10000, 1}, true}}};
        const auto actions = planSync({{"a", {20000, 5}}, {"b", {10000, 1}}}, {{"a", {10000, 1}}, {"b", {30000, 9}}}, base, {});
        QCOMPARE(kinds(actions), QStringList({"a:Download", "b:Upload"}));
    }

    void plannerTreatsTwoSecondsAsTheSameTime() {
        const QHash<QString, BaseEntry> base{{"a", {{10000, 1}, {10400, 1}, true}}};
        QVERIFY(planSync({{"a", {10999, 1}}}, {{"a", {10400, 1}}}, base, {}).isEmpty());
    }

    void plannerCarriesDeletionsAcross() {
        const QHash<QString, BaseEntry> base{{"gone-here", {{1000, 1}, {1000, 1}, true}},
                                             {"gone-there", {{1000, 1}, {1000, 1}, true}},
                                             {"gone-both", {{1000, 1}, {1000, 1}, true}}};
        const auto actions = planSync({{"gone-here", {1000, 1}}}, {{"gone-there", {1000, 1}}}, base, {});
        QCOMPARE(kinds(actions), QStringList({"gone-both:Forget", "gone-here:DeleteRemote", "gone-there:TrashLocal"}));
    }

    void plannerKeepsAnEditOverADeletion() {
        const QHash<QString, BaseEntry> base{{"a", {{1000, 1}, {1000, 1}, true}}, {"b", {{1000, 1}, {1000, 1}, true}}};
        // a was edited on OneDrive and deleted here; b edited here, deleted there.
        const auto actions = planSync({{"a", {90000, 2}}}, {{"b", {90000, 2}}}, base, {});
        QCOMPARE(kinds(actions), QStringList({"a:Download", "b:Upload"}));
    }

    void plannerFlagsEditsOnBothSides() {
        const QHash<QString, BaseEntry> base{{"a", {{1000, 1}, {1000, 1}, true}}};
        const auto actions = planSync({{"a", {50000, 2}}}, {{"a", {60000, 3}}}, base, {});
        QCOMPARE(kinds(actions), QStringList({"a:Conflict"}));
        // Two different files meeting for the first time are a conflict too,
        // and identical ones are simply recorded.
        QCOMPARE(kinds(planSync({{"x", {1000, 1}}}, {{"x", {9000, 2}}}, {}, {})), QStringList({"x:Conflict"}));
        QCOMPARE(kinds(planSync({{"x", {1000, 1}}}, {{"x", {1500, 1}}}, {}, {})), QStringList({"x:Record"}));
        // A conflict waiting for the user is left alone.
        QVERIFY(planSync({{"a", {50000, 2}}}, {{"a", {60000, 3}}}, base, {"a"}).isEmpty());
    }

    void plannerWaitsForTheIndexToCatchUpWithUploads() {
        // Uploaded, not listed yet: not a deletion on OneDrive.
        const QHash<QString, BaseEntry> fresh{{"new", {{5000, 1}, {5000, 1}, false}}};
        QVERIFY(planSync({}, {{"new", {5000, 1}}}, fresh, {}).isEmpty());
        // Overwritten, the index still has the older copy: not a remote edit.
        const QHash<QString, BaseEntry> over{{"a", {{90000, 3}, {90000, 3}, true}}};
        QVERIFY(planSync({{"a", {1000, 1}}}, {{"a", {90000, 3}}}, over, {}).isEmpty());
        // Once listed, it is confirmed.
        QCOMPARE(kinds(planSync({{"new", {5000, 1}}}, {{"new", {5000, 1}}}, fresh, {})), QStringList({"new:Record"}));
    }

    // ---- The sync engine, against a fake rclone and a fake OneDrive --------

    void engineSyncsBothWays() {
        QTemporaryDir remoteDir, localDir;
        qputenv("FAKE_REMOTE", remoteDir.path().toUtf8());
        const QString remote = remoteDir.path() + "/one";
        QVERIFY(QDir().mkpath(remote + "/Docs/Sub"));
        QVERIFY(write(remote + "/Docs/a.txt", "alpha"));
        QVERIFY(write(remote + "/Docs/Sub/b.txt", "bravo"));
        QVERIFY(write(remote + "/other.txt", "not synced"));

        Index index;
        QVERIFY(index.open(":memory:"));
        Rclone rclone;
        rclone.setProgram(fakeRclone(remoteDir.path()));
        mirror(index, remote);
        SyncEngine engine(&index, &rclone, localDir.path());
        engine.setReady({"one"});

        // Syncing a folder brings everything in it down, and nothing else.
        engine.addRoot("one", "Docs");
        QTRY_VERIFY(!engine.running());
        QCOMPARE(read(localDir.filePath("one/Docs/a.txt")), QByteArray("alpha"));
        QCOMPARE(read(localDir.filePath("one/Docs/Sub/b.txt")), QByteArray("bravo"));
        QVERIFY(!QFile::exists(localDir.filePath("one/other.txt")));
        QCOMPARE(engine.stateFor("one", "Docs/a.txt", false), QString("synced"));
        QCOMPARE(engine.stateFor("one", "", true), QString("partial"));
        QCOMPARE(engine.stateFor("one", "other.txt", false), QString());
        // Each file that came down is in the activity log.
        QVector<Activity> log = engine.recentActivity();
        QCOMPARE(log.size(), 2);
        QVERIFY(!log[0].up && !log[1].up);
        QStringList paths{log[0].path, log[1].path};
        paths.sort();
        QCOMPARE(paths, QStringList({"Docs/Sub/b.txt", "Docs/a.txt"}));

        // An edit here goes up, and the stale index doesn't bring it back down.
        QVERIFY(write(localDir.filePath("one/Docs/a.txt"), "alpha 2"));
        touch(localDir.filePath("one/Docs/a.txt"), 60);
        QSignalSpy activity(&engine, &SyncEngine::activityChanged);
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(read(remote + "/Docs/a.txt"), QByteArray("alpha 2"));
        QCOMPARE(activity.count(), 1);
        log = engine.recentActivity();
        QCOMPARE(log.size(), 3);
        QVERIFY(log[0].up);
        QCOMPARE(log[0].path, QString("Docs/a.txt"));
        QCOMPARE(log[0].account, QString("one"));
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(read(localDir.filePath("one/Docs/a.txt")), QByteArray("alpha 2"));

        // An edit on OneDrive comes down.
        QVERIFY(write(remote + "/Docs/Sub/b.txt", "bravo 2"));
        touch(remote + "/Docs/Sub/b.txt", 120);
        mirror(index, remote);
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(read(localDir.filePath("one/Docs/Sub/b.txt")), QByteArray("bravo 2"));

        // A new file here goes up.
        QVERIFY(write(localDir.filePath("one/Docs/c.txt"), "charlie"));
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(read(remote + "/Docs/c.txt"), QByteArray("charlie"));

        // Deleting here deletes on OneDrive.
        QVERIFY(QFile::remove(localDir.filePath("one/Docs/Sub/b.txt")));
        mirror(index, remote);
        engine.run();
        QTRY_VERIFY(!engine.running());
        QVERIFY(!QFile::exists(remote + "/Docs/Sub/b.txt"));

        // Both sides edited: a conflict, and neither copy is touched until
        // the user picks one.
        mirror(index, remote);
        engine.run();
        QTRY_VERIFY(!engine.running());
        QVERIFY(write(localDir.filePath("one/Docs/a.txt"), "mine"));
        touch(localDir.filePath("one/Docs/a.txt"), 300);
        QVERIFY(write(remote + "/Docs/a.txt", "theirs!"));
        touch(remote + "/Docs/a.txt", 400);
        mirror(index, remote);
        QSignalSpy conflicts(&engine, &SyncEngine::conflictsChanged);
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(engine.conflicts().size(), 1);
        QVERIFY(conflicts.count() >= 1);
        QCOMPARE(engine.stateFor("one", "Docs", true), QString("conflict"));
        QCOMPARE(read(localDir.filePath("one/Docs/a.txt")), QByteArray("mine"));
        QCOMPARE(read(remote + "/Docs/a.txt"), QByteArray("theirs!"));

        engine.resolve(0, true);
        QTRY_VERIFY(!engine.running());
        QVERIFY(engine.conflicts().isEmpty());
        QCOMPARE(read(remote + "/Docs/a.txt"), QByteArray("mine"));

        // Unsyncing moves the local copy to the trash.
        QString error;
        QVERIFY(engine.removeRoot("one", "Docs", &error));
        QVERIFY(!QFile::exists(localDir.filePath("one/Docs")));
        QCOMPARE(engine.stateFor("one", "Docs/a.txt", false), QString());
        QVERIFY(QFile::exists(remote + "/Docs/a.txt"));
    }

    void engineNeverTakesAMissingFolderForDeletions() {
        QTemporaryDir remoteDir, localDir;
        const QString remote = remoteDir.path() + "/one";
        QVERIFY(QDir().mkpath(remote + "/Docs"));
        QVERIFY(write(remote + "/Docs/a.txt", "alpha"));
        QVERIFY(write(remote + "/Docs/b.txt", "bravo"));
        QVERIFY(write(remote + "/keys.kdbx", "secret"));
        Index index;
        QVERIFY(index.open(":memory:"));
        Rclone rclone;
        rclone.setProgram(fakeRclone(remoteDir.path()));
        mirror(index, remote);
        SyncEngine engine(&index, &rclone, localDir.path());
        engine.setReady({"one"});
        engine.addRoot("one", "Docs");
        engine.addRoot("one", "keys.kdbx");
        QTRY_VERIFY(!engine.running());
        QVERIFY(QFile::exists(localDir.filePath("one/Docs/a.txt")));
        QVERIFY(QFile::exists(localDir.filePath("one/keys.kdbx")));

        // The synced folder and file vanish here: a renamed ~/omadrive, another
        // HOME. OneDrive keeps everything, and they come back down.
        QVERIFY(QDir(localDir.filePath("one/Docs")).removeRecursively());
        QVERIFY(QFile::remove(localDir.filePath("one/keys.kdbx")));
        engine.run();
        QTRY_VERIFY(!engine.running());
        QVERIFY(QFile::exists(remote + "/Docs/a.txt"));
        QVERIFY(QFile::exists(remote + "/Docs/b.txt"));
        QVERIFY(QFile::exists(remote + "/keys.kdbx"));
        QCOMPARE(read(localDir.filePath("one/Docs/b.txt")), QByteArray("bravo"));
        QCOMPARE(read(localDir.filePath("one/keys.kdbx")), QByteArray("secret"));
    }

    void engineHoldsBackManyDeletions() {
        QTemporaryDir remoteDir, localDir;
        const QString remote = remoteDir.path() + "/one";
        QVERIFY(QDir().mkpath(remote + "/Docs"));
        for (int i = 0; i < 12; ++i)
            QVERIFY(write(remote + QString("/Docs/%1.txt").arg(i), "x"));
        Index index;
        QVERIFY(index.open(":memory:"));
        Rclone rclone;
        rclone.setProgram(fakeRclone(remoteDir.path()));
        mirror(index, remote);
        SyncEngine engine(&index, &rclone, localDir.path());
        engine.setReady({"one"});
        engine.addRoot("one", "Docs");
        QTRY_VERIFY(!engine.running());

        // Eleven of twelve gone at once: held back, OneDrive untouched.
        for (int i = 0; i < 11; ++i)
            QVERIFY(QFile::remove(localDir.filePath(QString("one/Docs/%1.txt").arg(i))));
        engine.run();
        QTRY_VERIFY(!engine.running());
        QCOMPARE(engine.heldDeletions(), 11);
        for (int i = 0; i < 12; ++i)
            QVERIFY(QFile::exists(remote + QString("/Docs/%1.txt").arg(i)));

        // One deletion is an ordinary one, and goes through.
        QTemporaryDir remoteDir2, localDir2;
        const QString remote2 = remoteDir2.path() + "/one";
        QVERIFY(QDir().mkpath(remote2 + "/Docs"));
        for (int i = 0; i < 12; ++i)
            QVERIFY(write(remote2 + QString("/Docs/%1.txt").arg(i), "x"));
        Index index2;
        QVERIFY(index2.open(":memory:"));
        Rclone rclone2;
        rclone2.setProgram(fakeRclone(remoteDir2.path()));
        mirror(index2, remote2);
        SyncEngine engine2(&index2, &rclone2, localDir2.path());
        engine2.setReady({"one"});
        engine2.addRoot("one", "Docs");
        QTRY_VERIFY(!engine2.running());
        QVERIFY(QFile::remove(localDir2.filePath("one/Docs/3.txt")));
        engine2.run();
        QTRY_VERIFY(!engine2.running());
        QCOMPARE(engine2.heldDeletions(), 0);
        QVERIFY(!QFile::exists(remote2 + "/Docs/3.txt"));
    }

    void engineKeepsTheLocalFolderItFirstSyncedTo() {
        QTemporaryDir dir, first, second;
        Rclone rclone;
        rclone.setProgram(dir.filePath("no-rclone"));
        {
            Index index;
            QVERIFY(index.open(dir.filePath("index.db")));
            SyncEngine engine(&index, &rclone, first.path());
            engine.addRoot("one", "Docs");
            QTRY_VERIFY(!engine.running());
        }
        // Started again with another default (another HOME): still the first.
        Index index;
        QVERIFY(index.open(dir.filePath("index.db")));
        SyncEngine engine(&index, &rclone, second.path());
        QCOMPARE(engine.localRoot(), QFileInfo(first.path()).absoluteFilePath());
    }

    void engineLeavesAnUnreadAccountAlone() {
        QTemporaryDir remoteDir, localDir;
        Index index;
        QVERIFY(index.open(":memory:"));
        Rclone rclone;
        rclone.setProgram(fakeRclone(remoteDir.path()));
        SyncEngine engine(&index, &rclone, localDir.path());
        QVERIFY(QDir().mkpath(localDir.filePath("one/Docs")));
        QVERIFY(write(localDir.filePath("one/Docs/keep.txt"), "keep"));
        // Not ready: the index isn't complete, so nothing may be judged deleted.
        engine.addRoot("one", "Docs");
        QTRY_VERIFY(!engine.running());
        QVERIFY(QFile::exists(localDir.filePath("one/Docs/keep.txt")));
    }

    // ---- The backend -------------------------------------------------------

    void activityGroupsIntoThreeMinuteBlocks() {
        const qint64 m = 60 * 1000, now = 1000 * m;
        auto a = [](qint64 time, const QString &path, bool up) { return Activity{time, "one", path, up}; };
        // Newest first, as the log gives it.
        const QVector<Activity> log{
            a(now, "x.abc", true),
            a(now - 1 * m, "a.txt", false),          // same block, the other way: a line of its own
            a(now - 2 * m, "b.txt", false),
            a(now - 10 * m, "y.def", false),         // a block of one
            a(now - 90 * m, "p1.jpg", true),         // four uploads within three minutes...
            a(now - 91 * m, "p2.jpg", true),
            a(now - 92 * m, "p3.jpg", true),
            a(now - 93 * m, "p4.jpg", true),
            a(now - 94 * m, "p5.jpg", true),         // ...and this one starts the next block
        };
        const QVector<ActivityGroup> groups = SyncEngine::groupActivity(log, 10);
        QCOMPARE(groups.size(), 5);
        QVERIFY(groups[0].up);
        QCOMPARE(groups[0].count, 1);
        QCOMPARE(groups[0].path, QString("x.abc"));
        QVERIFY(!groups[1].up);
        QCOMPARE(groups[1].count, 2);
        QCOMPARE(groups[1].path, QString("a.txt")); // the newest of the two
        QCOMPARE(groups[1].time, now - 1 * m);
        QCOMPARE(groups[2].path, QString("y.def"));
        QCOMPARE(groups[2].count, 1);
        QVERIFY(groups[3].up);
        QCOMPARE(groups[3].count, 4);
        QCOMPARE(groups[3].time, now - 90 * m);
        QCOMPARE(groups[4].count, 1);
        QCOMPARE(groups[4].path, QString("p5.jpg"));

        // A block's newer direction comes first, and the limit holds.
        const QVector<Activity> mixed{a(now, "down.txt", false), a(now - m, "up.txt", true)};
        const QVector<ActivityGroup> two = SyncEngine::groupActivity(mixed, 10);
        QCOMPARE(two.size(), 2);
        QVERIFY(!two[0].up && two[1].up);
        QCOMPARE(SyncEngine::groupActivity(log, 2).size(), 2);
        QVERIFY(SyncEngine::groupActivity({}, 10).isEmpty());
    }

    void backendReportsToTheBar() {
        QTemporaryDir dir;
        Backend::Options options = testOptions(dir.path());
        options.statusPath = dir.filePath("state/status.json");
        {
            Backend backend(options);
            fill(backend);
            backend.writeReport();
            QJsonObject r = QJsonDocument::fromJson(read(options.statusPath)).object();
            QCOMPARE(r.value("version").toInt(), 1);
            QVERIFY(r.value("running").toBool());
            QCOMPARE(r.value("activity").toString(), QString("idle"));
            QCOMPARE(r.value("alert").toString(), QString());
            QCOMPARE(r.value("accounts").toInt(), 1);
            QCOMPARE(r.value("status").toString(), backend.status());
            QVERIFY(r.value("recent").toArray().isEmpty());
            QVERIFY(qAbs(r.value("updated").toDouble() - QDateTime::currentMSecsSinceEpoch()) < 60000);

            // With no account there is nothing it can do: that needs you.
            backend.setAccounts({});
            QCOMPARE(backend.report().value("alert").toString(), QString("error"));
            // Something changing rewrites the file soon after, on its own.
            QTRY_COMPARE(QJsonDocument::fromJson(read(options.statusPath)).object().value("accounts").toInt(), 0);
        }
        // Quitting says so, so the widget doesn't wait for the file to go stale.
        QVERIFY(!QJsonDocument::fromJson(read(options.statusPath)).object().value("running").toBool());
    }

    void instanceHandsRequestsToTheRunningCopy() {
        QTemporaryDir dir;
        const QString path = dir.filePath("omadrive.sock");
        // Nothing running: the request isn't delivered, so the caller runs.
        QVERIFY(!Instance(path).forward({"show"}, 500));

        // A socket a crashed copy left behind is taken over.
        QVERIFY(write(path, "stale"));
        Instance running(path);
        QVERIFY(running.listen());
        QSignalSpy requests(&running, &Instance::requested);

        // The second copy waits for the answer, so it runs on its own thread
        // while this one's event loop answers.
        bool delivered = false;
        std::thread second([&] { delivered = Instance(path).forward({"show", "tax forms", ""}); });
        QTRY_COMPARE(requests.count(), 1);
        second.join();
        QVERIFY(delivered);
        QCOMPARE(requests.first().first().toStringList(), QStringList({"show", "tax forms", ""}));
    }

    void backendBrowsesAndSearches() {
        QTemporaryDir dir;
        Backend backend(testOptions(dir.path()));
        fill(backend);
        auto *model = qobject_cast<QAbstractItemModel *>(backend.entries());
        QCOMPARE(model->rowCount(), 2); // Docs, notes.txt
        QCOMPARE(backend.crumbs(), QStringList({"one"}));
        QVERIFY(!backend.canGoUp());

        QCOMPARE(backend.open(0), 0);
        QCOMPARE(backend.crumbs(), QStringList({"one", "Docs"}));
        QCOMPARE(model->rowCount(), 3);
        QCOMPARE(backend.up(), 0);
        QCOMPARE(backend.crumbs(), QStringList({"one"}));

        backend.setQuery("2025");
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->data(model->index(0, 0), EntryModel::FolderRole).toString(), QString("Docs › Taxes"));
        // Opening a file result shows it in its folder, selected.
        QCOMPARE(backend.open(0), 0);
        QCOMPARE(backend.query(), QString());
        QCOMPARE(backend.crumbs(), QStringList({"one", "Docs", "Taxes"}));

        // A breadcrumb goes straight to its folder, with the one left selected.
        QCOMPARE(backend.goTo(0), 0);
        QCOMPARE(backend.crumbs(), QStringList({"one"}));
        QCOMPARE(backend.goTo(0), -1);  // already there
        QCOMPARE(backend.goTo(-1), -1); // one account: there is no list of accounts
    }

    void backendDescribesAndDownloads() {
        QTemporaryDir dir, remoteDir;
        qputenv("FAKE_REMOTE", remoteDir.path().toUtf8());
        QVERIFY(QDir().mkpath(remoteDir.filePath("one")));
        QVERIFY(write(remoteDir.filePath("one/notes.txt"), "hello"));
        Backend::Options options = testOptions(dir.path());
        options.rclone = fakeRclone(remoteDir.path());
        Backend backend(options);
        fill(backend);

        const QVariantMap docs = backend.describe(0);
        QCOMPARE(docs.value("name").toString(), QString("Docs"));
        QCOMPARE(docs.value("files").toInt(), 3);
        QCOMPARE(docs.value("bytes").toDouble(), 600.0);
        QVERIFY(!docs.value("synced").toBool());

        backend.download(1);
        QTRY_VERIFY(QFile::exists(dir.filePath("downloads/notes.txt")));
        // A second copy never replaces the first.
        backend.download(1);
        QTRY_VERIFY(QFile::exists(dir.filePath("downloads/notes (2).txt")));
        QCOMPARE(read(dir.filePath("downloads/notes.txt")), QByteArray("hello"));
    }

    // ---- Previews -----------------------------------------------------------

    void previewsLoadWhatIsOnScreenFirstCoarseBeforeSharp() {
        QTemporaryDir cache;
        Index index;
        index.open(":memory:");
        const int acc = fillPictures(index);
        auto node = [&](const char *name) { return index.find(acc, name); };
        Previews previews(&index, {cache.path(), 1200, 1});
        FakeThumbnails fake;
        previews.setFetch(fake.fetch(index, acc));

        // Not pictures: nothing is asked for them.
        QVERIFY(Previews::previewable("IMG_0001.HEIC"));
        QVERIFY(Previews::previewable("clip.mp4"));
        QVERIFY(!Previews::previewable("notes.txt"));

        // A folder just opened loads at once: the two tiles on screen, coarse
        // then sharp, and only then the row below.
        previews.setView({node("a.jpg"), node("b.jpg"), node("notes.txt")}, {node("c.jpg")}, false);
        QTRY_COMPARE(fake.asked.size(), 6);
        QCOMPARE(fake.asked, QStringList({"a.jpg/small", "b.jpg/small", "a.jpg/large", "b.jpg/large",
                                          "c.jpg/small", "c.jpg/large"}));
        QTRY_COMPARE(previews.inFlight(), 0);
        QVERIFY(previews.coarseUrl(node("a.jpg")).endsWith("-small.jpg"));
        QVERIFY(previews.sharpUrl(node("a.jpg")).endsWith("-large.jpg"));
        QCOMPARE(read(QUrl(previews.sharpUrl(node("c.jpg"))).toLocalFile()), QByteArray("image c.jpg/large"));
        QCOMPARE(previews.state(node("a.jpg")), QString());

        // Small tiles take OneDrive's medium thumbnails instead.
        fake.asked.clear();
        previews.setTileSize(150);
        previews.setView({node("d.jpg")}, {}, false);
        QTRY_COMPARE(fake.asked, QStringList({"d.jpg/small", "d.jpg/medium"}));
    }

    void previewsSayWhatIsUnderWay() {
        QTemporaryDir cache;
        Index index;
        index.open(":memory:");
        const int acc = fillPictures(index);
        const int a = index.find(acc, "a.jpg");
        Previews previews(&index, {cache.path(), 1200, 6});
        FakeThumbnails fake;
        fake.hold = true;
        previews.setFetch(fake.fetch(index, acc));
        QSignalSpy changed(&previews, &Previews::changed);

        previews.setView({a}, {}, false);
        QCOMPARE(previews.state(a), QString("loading"));       // getting it
        fake.held.takeFirst()();
        QCOMPARE(previews.state(a), QString("enhancing"));     // coarse in, sharpening
        QVERIFY(!previews.coarseUrl(a).isEmpty());
        QVERIFY(previews.sharpUrl(a).isEmpty());
        fake.held.takeFirst()();
        QCOMPARE(previews.state(a), QString());
        QVERIFY(!previews.sharpUrl(a).isEmpty());
        QVERIFY(changed.count() >= 3);
    }

    void previewsWaitForAScrolledViewToSettle() {
        QTemporaryDir cache;
        Index index;
        index.open(":memory:");
        const int acc = fillPictures(index);
        auto node = [&](const char *name) { return index.find(acc, name); };
        Previews previews(&index, {cache.path(), 300, 6});
        FakeThumbnails fake;
        previews.setFetch(fake.fetch(index, acc));

        // Scrolled into view: nothing yet...
        QElapsedTimer clock;
        clock.start();
        previews.setView({node("a.jpg")}, {}, true);
        QTest::qWait(100);
        QVERIFY(fake.asked.isEmpty());
        // ...and scrolled past before the wait was up: never asked for.
        previews.setView({node("b.jpg")}, {}, true);
        QTRY_COMPARE(fake.asked, QStringList({"b.jpg/small", "b.jpg/large"}));
        QVERIFY(clock.elapsed() >= 300);

        // Staying in view across a scroll keeps the time already waited.
        fake.asked.clear();
        previews.setView({node("c.jpg")}, {}, true);
        QTest::qWait(200);
        previews.setView({node("c.jpg"), node("d.jpg")}, {}, true);
        QTRY_VERIFY(fake.asked.contains("c.jpg/small"));
        QVERIFY(!fake.asked.contains("d.jpg/small"));
        QTRY_VERIFY(fake.asked.contains("d.jpg/small"));
    }

    void previewsStartNothingNewOnceScrolledAway() {
        QTemporaryDir cache;
        Index index;
        index.open(":memory:");
        const int acc = fillPictures(index);
        auto node = [&](const char *name) { return index.find(acc, name); };
        Previews previews(&index, {cache.path(), 1200, 6});
        FakeThumbnails fake;
        fake.hold = true;
        previews.setFetch(fake.fetch(index, acc));

        previews.setView({node("a.jpg")}, {}, false);
        QCOMPARE(fake.asked, QStringList({"a.jpg/small"}));
        // Gone from view while its coarse thumbnail is coming: that one lands
        // (it was paid for), but no sharp one is asked for.
        previews.setView({}, {}, false);
        fake.held.takeFirst()();
        QTest::qWait(50);
        QCOMPARE(fake.asked, QStringList({"a.jpg/small"}));
        QVERIFY(!previews.coarseUrl(node("a.jpg")).isEmpty());
        QCOMPARE(previews.state(node("a.jpg")), QString());

        // Back in view, it goes on from where it was.
        previews.setView({node("a.jpg")}, {}, false);
        QCOMPARE(fake.asked, QStringList({"a.jpg/small", "a.jpg/large"}));
    }

    void previewsKeepWhatTheyLoaded() {
        QTemporaryDir cache;
        Index index;
        index.open(":memory:");
        const int acc = fillPictures(index);
        auto node = [&](const char *name) { return index.find(acc, name); };
        {
            Previews previews(&index, {cache.path(), 1200, 6});
            FakeThumbnails fake;
            fake.status.insert("clip.mp4/small", 404); // OneDrive has none
            previews.setFetch(fake.fetch(index, acc));
            previews.setView({node("a.jpg"), node("clip.mp4")}, {}, false);
            QTRY_COMPARE(previews.inFlight(), 0);
            QTRY_COMPARE(fake.asked.size(), 3);
            QCOMPARE(previews.state(node("clip.mp4")), QString("none"));
        }
        // Another run finds them on disk, and asks for nothing, not even
        // the thumbnail OneDrive said it doesn't have.
        Previews previews(&index, {cache.path(), 1200, 6});
        FakeThumbnails fake;
        previews.setFetch(fake.fetch(index, acc));
        previews.setView({node("a.jpg"), node("clip.mp4")}, {}, false);
        QTest::qWait(50);
        QVERIFY(fake.asked.isEmpty());
        QVERIFY(!previews.sharpUrl(node("a.jpg")).isEmpty());
        QCOMPARE(previews.state(node("clip.mp4")), QString("none"));

        // Throttled: it waits as told, and then asks again.
        Previews throttled(&index, {cache.path() + "/other", 1200, 6});
        FakeThumbnails busy;
        busy.status.insert("b.jpg/small", 429);
        throttled.setFetch(busy.fetch(index, acc));
        throttled.setView({node("b.jpg")}, {}, false);
        QTRY_COMPARE(busy.asked, QStringList({"b.jpg/small"}));
        busy.status.clear();
        QTRY_COMPARE_WITH_TIMEOUT(busy.asked.size(), 3, 3000);
        QCOMPARE(busy.asked, QStringList({"b.jpg/small", "b.jpg/small", "b.jpg/large"}));
    }

    void backendPassesThePreviewGridsView() {
        QTemporaryDir dir;
        Backend::Options options = testOptions(dir.path());
        options.thumbnailDir = dir.filePath("thumbs");
        Backend backend(options);
        backend.setAccounts({"one"});
        const int acc = fillPictures(*backend.index());
        FakeThumbnails fake;
        fake.hold = true;
        backend.previews()->setFetch(fake.fetch(*backend.index(), acc));
        auto *model = qobject_cast<QAbstractItemModel *>(backend.entries());
        QCOMPARE(model->rowCount(), 7);
        auto name = [&](int row) { return model->data(model->index(row, 0), EntryModel::NameRole).toString(); };

        // Rows 2 and 3 on screen, 1 and 4 nearby: on screen first, then the
        // row below, then the one above.
        backend.previewView(2, 3, 1, 4, false);
        QCOMPARE(fake.asked, QStringList({name(2) + "/small", name(3) + "/small", name(4) + "/small", name(1) + "/small"}));
        const int row = 2;
        QCOMPARE(model->data(model->index(row, 0), EntryModel::PreviewStateRole).toString(), QString("loading"));
        QSignalSpy rowChanged(model, &QAbstractItemModel::dataChanged);
        fake.held.takeFirst()();
        QVERIFY(rowChanged.count() >= 1);
        QVERIFY(!model->data(model->index(row, 0), EntryModel::CoarseRole).toString().isEmpty());
        QCOMPARE(model->data(model->index(row, 0), EntryModel::PreviewStateRole).toString(), QString("enhancing"));
        QVERIFY(model->data(model->index(row, 0), EntryModel::PreviewableRole).toBool());
    }

    void previewWheelMovesByRowsNotPixels() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend::Options options = testOptions(dir.path());
        options.thumbnailDir = dir.filePath("thumbs");
        Backend backend(options);
        backend.setAccounts({"one"});
        Index &index = *backend.index();
        QJsonArray items{QJsonObject{{"id", "root"}, {"name", "root"}, {"root", QJsonObject{}}, {"folder", QJsonObject{}}}};
        for (int i = 0; i < 600; ++i)
            items.append(driveItem(QString("id-%1").arg(i), "root", QString("DSC_%1.JPG").arg(i, 4, 10, QChar('0')), false, 1000));
        const int acc = index.accountIndex("one");
        index.begin();
        Delta::applyPage(index, acc, QJsonObject{{"value", items}}, nullptr);
        index.commit();
        index.rebuild();
        backend.previews()->setFetch([](const QString &, const QString &, const QString &, Previews::Reply) {});

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 760);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        // The same spin of a mouse wheel over each view, in rows moved.
        auto spin = [&](const char *name) -> double {
            window->setProperty("previewMode", QString(name) == "grid");
            QQuickItem *view = item(window->contentItem(), name);
            if (!QTest::qWaitFor([&] { return view->property("count").toInt() == 600; }))
                return -1;
            const QPointF at = view->mapToScene(QPointF(view->width() / 2, view->height() / 2));
            const double rowHeight = QString(name) == "grid" ? view->property("cellHeight").toDouble() : 44;
            const double start = view->property("contentY").toDouble();
            QElapsedTimer clock;
            clock.start();
            for (int i = 0; i < 12; ++i) {
                QWheelEvent wheel(at, window->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton,
                                  Qt::NoModifier, Qt::NoScrollPhase, false);
                wheel.setTimestamp(quint64(1000000 + clock.elapsed()));
                QCoreApplication::sendEvent(window, &wheel);
                QTest::qWait(15);
            }
            QTest::qWait(1500);
            return (view->property("contentY").toDouble() - start) / rowHeight;
        };
        const double listRows = spin("list");
        const double gridRows = spin("grid");
        // The view is remembered; the next window starts in the list again.
        window->setProperty("previewMode", false);
        QVERIFY2(listRows > 1, qPrintable(QString::number(listRows)));
        QVERIFY2(gridRows > listRows * 0.6 && gridRows < listRows * 1.6,
                 qPrintable(QString("list %1 rows, grid %2 rows").arg(listRows).arg(gridRows)));
    }

    // ---- Stacks ------------------------------------------------------------

    void stacksGroupByTimeAndRankByVotes() {
        Index index;
        QVERIFY(index.open(":memory:"));
        const int acc = fillTakes(index);
        Stacks stacks(&index);
        auto node = [&](const QString &name) { return index.find(acc, name + ".jpg"); };
        auto stack = [&](const QString &name) { return names(index, stacks.of(node(name)).photos).join(' '); };

        // Ten seconds from one to the next, in the order taken; eleven is too long.
        QCOMPARE(stack("a"), QString("a b c d"));
        QCOMPARE(stack("e"), QString("e f"));
        QCOMPARE(stack("g"), QString("g"));
        QCOMPARE(stack("scan"), QString("scan"));
        QVERIFY(stacks.of(index.find(acc, "clip.mp4")).photos.isEmpty());
        QVERIFY(!stacks.of(node("a")).culled);

        // By votes, then by name, those voted out last; culled once one leads.
        stacks.setVotes(node("a"), -1);
        QCOMPARE(stack("a"), QString("b c d a"));
        QVERIFY(!stacks.of(node("a")).culled);
        stacks.setVotes(node("d"), 1);
        QCOMPARE(stack("a"), QString("d b c a"));
        QVERIFY(stacks.of(node("a")).culled);
        stacks.setVotes(node("c"), 1);
        QCOMPARE(stack("a"), QString("c d b a"));
        QVERIFY(!stacks.of(node("a")).culled); // two level at the top
        stacks.setVotes(node("c"), 2);
        QVERIFY(stacks.of(node("a")).culled);

        // Taking out the photo between two others leaves them together.
        stacks.separate(node("d"));
        QCOMPARE(stack("a"), QString("c b a"));
        QCOMPARE(stack("d"), QString("d"));

        // Adding: from another stack, one with no time, and one taken out.
        stacks.join(node("a"), {node("e"), node("scan")});
        QCOMPARE(stack("a"), QString("c b e scan a"));
        QCOMPARE(stack("f"), QString("f"));
        stacks.join(node("a"), {node("d")});
        QCOMPARE(stack("a"), QString("c d b e scan a"));
        // The stack holds without the photo it was made around.
        stacks.separate(node("a"));
        QCOMPARE(stack("b"), QString("c d b e scan"));

        // Another run knows all of it.
        Stacks again(&index);
        QCOMPARE(names(index, again.of(node("b")).photos).join(' '), QString("c d b e scan"));
    }

    void olderIndexIsListedAgainForPhotoTimes() {
        QTemporaryDir dir;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "old");
            db.setDatabaseName(dir.filePath("index.db"));
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TABLE accounts(name TEXT PRIMARY KEY, delta TEXT, resume TEXT)"));
            QVERIFY(q.exec("CREATE TABLE items(account TEXT, id TEXT, parent TEXT, name TEXT, dir INT, size INT, "
                           "mtime INT, PRIMARY KEY(account, id)) WITHOUT ROWID"));
            QVERIFY(q.exec("INSERT INTO accounts VALUES('one', 'https://example.invalid/old', '')"));
            QVERIFY(q.exec("INSERT INTO items VALUES('one', 'root', '', 'root', 1, 0, 0), ('one', 'x', 'root', 'x.jpg', 0, 5, 7)"));
        }
        QSqlDatabase::removeDatabase("old");
        {
            Index index;
            QVERIFY(index.open(dir.filePath("index.db")));
            QCOMPARE(index.itemCount(), 1); // still there to browse meanwhile
            QCOMPARE(index.deltaLink("one"), QString());
            index.setDeltaLink("one", "https://example.invalid/new");
        }
        // Only the once.
        Index index;
        QVERIFY(index.open(dir.filePath("index.db")));
        QCOMPARE(index.deltaLink("one"), QString("https://example.invalid/new"));
    }

    void stackChoicesMergeNewestFirst() {
        Index index;
        QVERIFY(index.open(":memory:"));
        fillTakes(index);
        Stacks stacks(&index);
        QVERIFY(stacks.merge("one", {{"x", {2, 100, "s", 100, "x.jpg"}}}));
        // Each decision on its own: their newer votes, our newer stack.
        QVERIFY(stacks.merge("one", {{"x", {-1, 200, "old", 50, "x.jpg"}}}));
        const StackChoice c = stacks.choices("one").value("x");
        QCOMPARE(c.votes, -1);
        QCOMPARE(c.stack, QString("s"));
        QVERIFY(!stacks.merge("one", {{"x", {5, 150, "s", 100, "x.jpg"}}}));

        // Through the file and back; what isn't one of ours is never read as empty.
        StackChoices back;
        QCOMPARE(StackShare::read(StackShare::write(stacks.choices("one")), &back), StackShare::Read);
        QCOMPARE(back.size(), 1);
        QVERIFY(back.value("x").sameDecisions(c));
        QCOMPARE(StackShare::read("", &back), StackShare::Damaged);
        QCOMPARE(StackShare::read("{\"version\":1,\"cho", &back), StackShare::Damaged);
        QCOMPARE(StackShare::read("{\"version\":2,\"choices\":{}}", &back), StackShare::Newer);
    }

    void stackChoicesReachOtherComputers() {
        QTemporaryDir remote;
        QVERIFY(QDir(remote.path()).mkpath("one"));
        const QString path = "Apps/omadrive/stacks.json";
        const QString file = remote.path() + "/one/" + path;
        // Two computers, on one OneDrive.
        struct Computer {
            QTemporaryDir dir;
            Index index;
            Rclone rclone;
            Stacks *stacks = nullptr;
            StackShare *share = nullptr;
            int acc = 0;
            int node(const char *name) { return index.find(acc, name); }
        } a, b;
        for (Computer *c : {&a, &b}) {
            QVERIFY(c->index.open(c->dir.filePath("index.db")));
            c->acc = fillTakes(c->index);
            c->rclone.setProgram(fakeRclone(remote.path()));
            c->stacks = new Stacks(&c->index, &c->index);
            c->share = new StackShare(&c->index, c->stacks, &c->rclone, path, c->dir.path(), &c->index);
            c->share->setDelay(20);
        }
        // The index hears of the file, as a check of OneDrive would tell it.
        auto hear = [&](Computer &c) {
            const QFileInfo info(file);
            QJsonArray items{driveItem("apps", "root", "Apps", true, 0), driveItem("om", "apps", "omadrive", true, 0),
                             driveItem("st", "om", "stacks.json", false, info.size(),
                                       info.lastModified(QTimeZone::UTC).toString(Qt::ISODateWithMs))};
            Delta::applyPage(c.index, c.acc, QJsonObject{{"value", items}}, nullptr);
            c.index.rebuild();
            c.share->check("one");
        };
        auto settled = [&](Computer &c) { return !c.share->busy() && !c.share->waiting("one"); };

        // Offline: it waits, says so, and writes nothing.
        QSignalSpy failed(a.share, &StackShare::failed);
        QVERIFY(write(remote.filePath("offline"), ""));
        a.stacks->setVotes(a.node("a.jpg"), 1);
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(a.share->waiting("one") && !QFile::exists(file));
        QVERIFY(QFile::remove(remote.filePath("offline")));
        a.share->check("one");
        QTRY_VERIFY(settled(a) && QFile::exists(file));

        hear(b);
        QTRY_COMPARE(b.stacks->votes(b.node("a.jpg")), 1);
        QTRY_VERIFY(settled(b));

        // B saves, and then A's copy of the file, without B's vote, lands on
        // top. B hears of it, finds its vote missing, and writes both.
        const QByteArray fromA = read(file);
        b.stacks->setVotes(b.node("e.jpg"), 3);
        QTRY_VERIFY(settled(b) && read(file) != fromA);
        QVERIFY(write(file, fromA));
        touch(file, 60);
        hear(b);
        QTRY_VERIFY(!b.share->busy());
        QTRY_VERIFY(read(file).contains("id-e.jpg"));
        hear(a);
        QTRY_COMPARE(a.stacks->votes(a.node("e.jpg")), 3);
        QCOMPARE(a.stacks->votes(a.node("a.jpg")), 1);

        // A damaged file loses nothing; a later version's is left alone.
        QTRY_VERIFY(settled(a) && settled(b));
        QVERIFY(write(file, "{broken"));
        touch(file, 120);
        hear(a);
        QTRY_VERIFY(read(file).contains("id-e.jpg") && read(file).contains("id-a.jpg"));
        QTRY_VERIFY(settled(a));
        const QByteArray later = "{\"version\": 9, \"choices\": {}}";
        QVERIFY(write(file, later));
        a.stacks->setVotes(a.node("a.jpg"), 2);
        QTest::qWait(300);
        QVERIFY(!a.share->busy());
        QCOMPARE(read(file), later);
        QVERIFY(a.share->waiting("one"));
    }

    void stackSessionCulls() {
        QTemporaryDir cache;
        Index index;
        QVERIFY(index.open(":memory:"));
        const int acc = fillTakes(index);
        Stacks stacks(&index);
        Previews previews(&index, {cache.path(), 1200, 1});
        FakeThumbnails fake;
        previews.setFetch(fake.fetch(index, acc));
        StackSession session(&index, &stacks, &previews);
        auto node = [&](const QString &name) { return index.find(acc, name + ".jpg"); };
        auto rows = [&] {
            QStringList out;
            for (int r = 0; r < session.rowCount(); ++r)
                out << session.data(session.index(r), StackSession::NameRole).toString().section('.', 0, 0);
            return out.join(' ');
        };
        auto showing = [&] { return session.data(session.index(session.current()), StackSession::NameRole).toString().left(1); };

        QVERIFY(!session.open(index.find(acc, "clip.mp4")));
        QVERIFY(session.open(node("c")));
        QCOMPARE(rows(), QString("a b c d"));
        QCOMPARE(showing(), QString("a"));
        // The whole stack loads: every small one, then each to fill the window.
        QTRY_COMPARE(fake.asked.size(), 8);
        QCOMPARE(fake.asked.mid(0, 4).filter("small").size(), 4);
        QCOMPARE(fake.asked[4], QString("a.jpg/c1920x1920"));
        QVERIFY(!session.data(session.index(3), StackSession::CloseUpRole).toString().isEmpty());

        // Round and round.
        session.step(-1);
        QCOMPARE(showing(), QString("d"));
        session.step(1);
        QCOMPARE(showing(), QString("a"));

        // Out: to the end, and on to the next. The last one in the running
        // is where it stops.
        session.step(1);
        session.voteOut();
        QCOMPARE(rows(), QString("a c d b"));
        QCOMPARE(showing(), QString("c"));
        session.step(1);
        session.voteOut();
        QCOMPARE(rows(), QString("a c b d"));
        QCOMPARE(showing(), QString("c"));
        QVERIFY(!session.culled());
        // Up: it goes ahead, and stays the one showing.
        session.voteUp();
        QCOMPARE(rows(), QString("c a b d"));
        QCOMPARE(showing(), QString("c"));
        QVERIFY(session.culled());
        // Up on one voted out brings it back in.
        session.setCurrent(3);
        session.voteUp();
        QCOMPARE(rows(), QString("c a d b"));
        QCOMPARE(stacks.votes(node("d")), 0);

        // Out of the stack.
        QVERIFY(session.remove());
        QCOMPARE(rows(), QString("c a b"));
        QCOMPARE(showing(), QString("b"));

        // The folder's stacks, in order, past the photos on their own.
        QVERIFY(session.goToStack(1));
        QCOMPARE(rows(), QString("e f"));
        QVERIFY(!session.goToStack(1));

        // Adding starts beside the stack, in the order taken, untimed last.
        QVERIFY(session.startAdding());
        QCOMPARE(rows(), QString("a d b c g scan"));
        QCOMPARE(showing(), QString("g"));
        session.add(false);
        QCOMPARE(rows(), QString("a d b c scan"));
        QCOMPARE(session.stackSize(), 3);
        session.setCurrent(0);
        session.add(true); // with b and c, its stack
        QCOMPARE(rows(), QString("d scan"));
        session.stopAdding();
        QCOMPARE(rows(), QString("c a e f g b"));

        // A photo deleted on OneDrive leaves the stack; all of them, it closes.
        session.setCurrent(0);
        index.remove(acc, "id-c.jpg");
        index.rebuild();
        QCOMPARE(rows(), QString("a e f g b"));
        QVERIFY(session.opened());
        for (const char *id : {"id-a.jpg", "id-b.jpg", "id-e.jpg", "id-f.jpg", "id-g.jpg"})
            index.remove(acc, id);
        index.rebuild();
        QVERIFY(!session.opened());
        QCOMPARE(session.rowCount(), 0);
        QTRY_COMPARE(previews.inFlight(), 0); // no answers after it is gone
    }

    void windowCullsStacksFromTheKeyboard() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend::Options options = testOptions(dir.path());
        options.thumbnailDir = dir.filePath("thumbs");
        Backend backend(options);
        backend.setAccounts({"one"});
        const int acc = fillTakes(*backend.index());
        FakeThumbnails fake;
        backend.previews()->setFetch(fake.fetch(*backend.index(), acc));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                if (!error.toString().contains("thumbs")) // the fake pictures aren't pictures
                    warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *list = item(window->contentItem(), "list");
        auto *grid = item(window->contentItem(), "grid");
        auto *pane = item(window->contentItem(), "stackPane");
        QVERIFY(list && grid && pane);

        // Files shows every photo; Preview one for each stack, keeping the
        // selection on the stack the photo is in.
        QCOMPARE(list->property("count").toInt(), 9);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(list->hasActiveFocus());
        list->setProperty("currentIndex", 6); // f.jpg, after clip.mp4
        QTest::keyClick(window, Qt::Key_P);
        QTRY_COMPARE(grid->property("count").toInt(), 5); // a+3, clip, e+1, g, scan
        QTRY_COMPARE(grid->property("currentIndex").toInt(), 2);
        QQuickItem *badge = nullptr;
        QTRY_VERIFY((badge = item(grid, "stackBadge2")) && badge->isVisible());
        QTRY_VERIFY(!item(grid, "stackBadge3")->isVisible());
        const QColor undecided = badge->property("color").value<QColor>();

        // Enter opens it, titled, with its keys on screen; the grid's keys
        // are off.
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(pane->isVisible());
        QCOMPARE(item(pane, "stackTitle")->property("text").toString(), QString("Stack View"));
        auto *session = qobject_cast<StackSession *>(backend.stack());
        QCOMPARE(session->rowCount(), 2);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(session->current(), 1);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(session->current(), 0);
        QVERIFY(session->culled());
        QTRY_VERIFY(item(pane, "thumbBadge0") && item(pane, "thumbBadge0")->isVisible());
        QTest::keyClick(window, Qt::Key_P);
        QVERIFY(window->property("previewMode").toBool());

        // A adds, R takes out, and Escape goes back a step at a time.
        QTest::keyClick(window, Qt::Key_A);
        QVERIFY(session->adding());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(session->stackSize(), 3);
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!session->adding() && session->opened());
        session->setCurrent(2);
        QTest::keyClick(window, Qt::Key_R);
        QCOMPARE(session->stackSize(), 2);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!pane->isVisible());

        // Back on the stack, which now shows the one picked, and looks it.
        QTRY_VERIFY(grid->hasActiveFocus());
        QTRY_COMPARE(grid->property("currentIndex").toInt(), 2);
        auto *model = qobject_cast<QAbstractItemModel *>(backend.entries());
        QCOMPARE(model->data(model->index(2, 0), EntryModel::NameRole).toString(), QString("f.jpg"));
        QTRY_VERIFY((badge = item(grid, "stackBadge2")) && badge->property("color").value<QColor>() != undecided);

        // V opens a photo on its own too, to add to; and in Files.
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(pane->isVisible());
        QCOMPARE(session->stackSize(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_P);
        QTRY_VERIFY(list->isVisible());
        QTRY_COMPARE(list->property("count").toInt(), 9);
        QTRY_COMPARE(list->property("currentIndex").toInt(), 7); // g.jpg
        QTRY_COMPARE(backend.previews()->inFlight(), 0);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    // ---- The window --------------------------------------------------------

    void windowSearchesAndBrowsesFromTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(testOptions(dir.path()));
        fill(backend);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *search = item(window->contentItem(), "search");
        auto *list = item(window->contentItem(), "list");
        QVERIFY(search && list);
        QTRY_VERIFY(search->hasActiveFocus());
        QCOMPARE(list->property("count").toInt(), 2);

        // Typing replaces the folder with results.
        for (const char c : QByteArray("report"))
            QTest::keyClick(window, c);
        QCOMPARE(backend.query(), QString("report"));
        QCOMPARE(list->property("count").toInt(), 2);

        // Down takes the keyboard into the results; Escape brings it back.
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(list->hasActiveFocus());
        QCOMPARE(list->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(list->property("currentIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(search->hasActiveFocus());

        // Escape in the search bar clears it, back to the folder.
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(backend.query(), QString());
        QCOMPARE(list->property("count").toInt(), 2);

        // Into a folder and out again, and up from the top row to the search bar.
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(list->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(backend.crumbs(), QStringList({"one", "Docs"}));
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(backend.crumbs(), QStringList({"one"}));
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_VERIFY(search->hasActiveFocus());

        // S asks before syncing; Escape says no.
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(list->hasActiveFocus());
        auto *confirm = window->findChild<QObject *>("confirm");
        QVERIFY(confirm);
        QTest::keyClick(window, Qt::Key_S);
        QTRY_VERIFY(confirm->property("opened").toBool());
        QVERIFY(confirm->property("text").toString().contains("3 files"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!confirm->property("visible").toBool());
        QVERIFY(backend.engine()->roots("one").isEmpty());

        // And Enter says yes.
        QTRY_VERIFY(list->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_S);
        QTRY_VERIFY(confirm->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!confirm->property("visible").toBool());
        QCOMPARE(backend.engine()->roots("one"), QStringList({"Docs"}));

        auto click = [&](QQuickItem *target) {
            QVERIFY(target);
            const QPointF centre = target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, {}, centre.toPoint());
        };

        // The breadcrumbs: down into Docs › Taxes, then click "one" to go back.
        backend.open(0);
        backend.open(0);
        QCOMPARE(backend.crumbs(), QStringList({"one", "Docs", "Taxes"}));
        QQuickItem *top = nullptr;
        QTRY_VERIFY((top = item(window->contentItem(), "crumb0")));
        QCOMPARE(top->property("text").toString(), QString("one"));
        click(top);
        QCOMPARE(backend.crumbs(), QStringList({"one"}));
        QTRY_VERIFY(list->hasActiveFocus());
        QCOMPARE(list->property("currentIndex").toInt(), 0); // Docs, where it came from

        // The X in the search bar clears it and keeps the keyboard there.
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(search->hasActiveFocus());
        for (const char c : QByteArray("tax"))
            QTest::keyClick(window, c);
        QCOMPARE(backend.query(), QString("tax"));
        auto *clear = item(window->contentItem(), "clearButton");
        QTRY_VERIFY(clear->isVisible());
        click(clear);
        QCOMPARE(backend.query(), QString());
        QCOMPARE(search->property("text").toString(), QString());
        QVERIFY(search->hasActiveFocus());
        QTRY_VERIFY(!clear->isVisible());

        // The menu beside it: Show shortcuts opens the overlay; conflicts are
        // offered only when there are some.
        auto *menu = window->findChild<QObject *>("menu");
        QVERIFY(menu);
        click(item(window->contentItem(), "menuButton"));
        QTRY_VERIFY(menu->property("opened").toBool());
        auto *conflictsItem = window->findChild<QQuickItem *>("menuConflicts");
        QVERIFY(conflictsItem);
        QVERIFY(!conflictsItem->isEnabled());
        // Opened from the launcher, Quit quits; only a background copy has a
        // separate way to stop syncing.
        QCOMPARE(window->findChild<QQuickItem *>("menuQuit")->property("text").toString(), QString("Quit"));
        QVERIFY(!window->findChild<QQuickItem *>("menuStop")->isVisible());
        auto *shortcutsItem = window->findChild<QQuickItem *>("menuShortcuts");
        QTRY_VERIFY(shortcutsItem && shortcutsItem->isVisible());
        click(shortcutsItem);
        auto *overlay = window->findChild<QObject *>("help");
        QTRY_VERIFY(overlay->property("opened").toBool());
        QVERIFY(!menu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->property("visible").toBool());
        list->forceActiveFocus();

        // The shortcuts overlay.
        auto *help = window->findChild<QObject *>("help");
        QTRY_VERIFY(list->hasActiveFocus());
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // P shows the folder as previews, keeping the selection; exactly one
        // of Files and Preview is on.
        auto *grid = item(window->contentItem(), "grid");
        auto *filesMode = item(window->contentItem(), "filesMode");
        auto *previewMode = item(window->contentItem(), "previewMode");
        auto *slider = item(window->contentItem(), "tileSize");
        QVERIFY(grid && filesMode && previewMode && slider);
        QVERIFY(!grid->isVisible() && !slider->isVisible());
        QVERIFY(filesMode->property("checked").toBool() && !previewMode->property("checked").toBool());
        QTRY_VERIFY(list->hasActiveFocus());
        list->setProperty("currentIndex", 1);
        QTest::keyClick(window, Qt::Key_P);
        QTRY_VERIFY(grid->isVisible());
        QVERIFY(!list->isVisible());
        QTRY_VERIFY(grid->hasActiveFocus());
        QTRY_COMPARE(grid->property("count").toInt(), 2);
        QCOMPARE(grid->property("currentIndex").toInt(), 1);
        // Only the fill itself loads at once: scrolling after it waits.
        QTRY_VERIFY(!grid->property("fresh").toBool());
        QVERIFY(previewMode->property("checked").toBool() && !filesMode->property("checked").toBool());
        QVERIFY(slider->isVisible());

        // + and - size the tiles, within bounds; the arrows move tile by tile.
        const int size = window->property("tileSize").toInt();
        QTest::keyClick(window, '-');
        QCOMPARE(window->property("tileSize").toInt(), qMax(96, size - 32));
        QTest::keyClick(window, '=');
        QCOMPARE(window->property("tileSize").toInt(), qMax(96, size - 32) + 32);
        for (int i = 0; i < 12; ++i)
            QTest::keyClick(window, '=');
        QCOMPARE(window->property("tileSize").toInt(), 384);
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(grid->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(grid->property("currentIndex").toInt(), 1);

        // Clicking Files goes back to the list.
        click(filesMode);
        QTRY_VERIFY(list->isVisible());
        QVERIFY(!grid->isVisible());
        QCOMPARE(list->property("currentIndex").toInt(), 1);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(OmadriveTests)
#include "omadrive_tests.moc"
