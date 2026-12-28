// Omadrive — search every file in your OneDrive accounts instantly, and keep the
// ones you pick synced under ~/omadrive.
//
//   omadrive [words]       open the window, with that search made
//   omadrive --background  sync without a window (what login starts)
//   omadrive --conflicts   open the window on the conflicts
//   omadrive --sync        have the running copy check OneDrive now
//   omadrive --quit        stop the running copy
//
// Only one copy runs: a second launch hands its request to the first.

#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>
#include <memory>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include "backend.h"
#include "instance.h"
#include "theme.h"
#include "translator.h"

namespace {

int signalPipe[2];

// A signal handler may do next to nothing, so it only wakes the event loop,
// which then quits properly: the bar widget hears that Omadrive stopped.
void quitOnSignals(QCoreApplication &app) {
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, signalPipe) != 0)
        return;
    auto *notifier = new QSocketNotifier(signalPipe[1], QSocketNotifier::Read, &app);
    QObject::connect(notifier, &QSocketNotifier::activated, &app, [] {
        char c;
        [[maybe_unused]] const auto n = ::read(signalPipe[1], &c, 1);
        QCoreApplication::quit();
    });
    struct sigaction action = {};
    action.sa_handler = [](int) {
        const char c = 1;
        [[maybe_unused]] const auto n = ::write(signalPipe[0], &c, 1);
    };
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
}

} // namespace

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("omadrive");
    app.setApplicationVersion("0.2.0");

    // Matches the window to omadrive.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("omadrive");
    app.setWindowIcon(QIcon::fromTheme("omadrive", QIcon(":/omadrive.svg")));

    QStringList words = app.arguments().mid(1);
    const bool background = words.removeAll("--background") > 0;
    const bool quit = words.removeAll("--quit") > 0;
    const bool sync = words.removeAll("--sync") > 0;
    const bool conflicts = words.removeAll("--conflicts") > 0;
    const QString query = words.join(' ');
    // `omarchy agent look app` runs a throwaway copy offscreen; it must never
    // reach the real one, or the bar's status file.
    const bool looking = qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT");

    Instance instance;
    if (!looking) {
        // Requests for the running copy, which start nothing when there is none.
        if (quit || sync) {
            instance.forward({quit ? "quit" : "sync"});
            return 0;
        }
        if (instance.forward(background ? QStringList{"background"}
                                        : QStringList{"show", query, conflicts ? "conflicts" : ""}))
            return 0;
        if (!instance.listen())
            qWarning("omadrive: couldn't take %s; a second launch will start a second copy",
                     qPrintable(instance.socketPath()));
    } else if (quit || sync) {
        return 0;
    }

    if (background) {
        // Nothing to close: it runs until told to quit, or logged out. (A
        // transfer finishing would otherwise count as the last thing open.)
        app.setQuitOnLastWindowClosed(false);
        QCoreApplication::setQuitLockEnabled(false);
    }
    quitOnSignals(app);

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend::Options options = Backend::defaults();
    options.keepsRunning = background;
    if (looking) {
        options.statusPath.clear();
        options.stacksRemote.clear();
    }
    Backend backend(options);
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::retranslate);

    // The window is made when it is wanted and, in the background, thrown
    // away when it closes: syncing needs none of it.
    std::unique_ptr<QQmlApplicationEngine> engine;
    auto window = [&engine]() -> QQuickWindow * {
        return engine && !engine->rootObjects().isEmpty() ? qobject_cast<QQuickWindow *>(engine->rootObjects().constFirst())
                                                          : nullptr;
    };
    auto show = [&](const QString &search, bool showConflicts) {
        if (!search.isEmpty())
            backend.setQuery(search);
        if (QQuickWindow *w = window()) {
            w->show();
            w->raise();
            w->requestActivate();
            // Wayland gives the focus only to a window whose launch brought a
            // token, which a request over the socket doesn't carry; Hyprland
            // gives it on asking. Its Lua config (0.56 on) takes the first
            // form; older ones the second.
            QProcess::startDetached("sh", {"-c", "hyprctl dispatch 'hl.dsp.focus({ window = \"class:^(omadrive)$\" })' "
                                                 ">/dev/null 2>&1 || hyprctl dispatch focuswindow 'class:^(omadrive)$'"});
        } else {
            engine = std::make_unique<QQmlApplicationEngine>();
            QObject::connect(&translator, &Translator::changed, engine.get(), &QQmlEngine::retranslate);
            engine->rootContext()->setContextProperty("translator", &translator);
            engine->rootContext()->setContextProperty("theme", &theme);
            engine->rootContext()->setContextProperty("backend", &backend);
            engine->load(QUrl("qrc:/Main.qml"));
            QQuickWindow *made = window();
            if (!made)
                return false;
            if (background) {
                QObject::connect(made, &QWindow::visibleChanged, &app, [&](bool visible) {
                    if (visible)
                        return;
                    backend.setActive(false);
                    QTimer::singleShot(0, &app, [&] {
                        if (QQuickWindow *closed = window(); closed && !closed->isVisible())
                            engine.reset();
                    });
                });
            }
        }
        if (showConflicts)
            QMetaObject::invokeMethod(window(), "showConflicts");
        return true;
    };

    QObject::connect(&instance, &Instance::requested, &app, [&](const QStringList &request) {
        const QString what = request.value(0);
        if (what == "quit")
            QCoreApplication::quit();
        else if (what == "sync")
            backend.syncNow();
        else if (what == "show")
            show(request.value(1), request.value(2) == "conflicts");
        // "background": already running, which is all it asks.
    });

    if (background) {
        backend.setActive(false);
        return app.exec();
    }
    if (!show(query, conflicts))
        return 1;

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        QQuickWindow *lookWindow = window();
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (size.size() == 2)
            lookWindow->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [lookWindow, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : lookWindow->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [lookWindow, shot] {
            lookWindow->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
