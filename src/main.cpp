#include "NotificationService.h"
#include "MailController.h"
#include "platform/TrayService.h"
#include "platform/SingleInstance.h"
#include "platform/LanguageService.h"
#include <QApplication>
#include <QtWebEngineQuick>
#include "reader/MailWebProfile.h"
#include <QIcon>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJSValue>
#include <QLockFile>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QQuickItem>
#include <QQmlProperty>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <memory>

int main(int argc, char **argv) {
    registerMailDocumentScheme();
    QtWebEngineQuick::initialize();
    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(QStringLiteral(":/data/nkmail.svg")));
    app.setApplicationName(QStringLiteral("nkmail"));
    app.setApplicationDisplayName(QStringLiteral("NkMail"));
    app.setOrganizationName(QStringLiteral("NextKde"));
    app.setApplicationVersion(QStringLiteral(NKMAIL_VERSION));
#ifdef NKMAIL_FLATPAK_BUILD
    app.setDesktopFileName(QStringLiteral("org.nextkde.NkMail"));
#else
    app.setDesktopFileName(QStringLiteral("nkmail"));
#endif
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QQuickWindow::setDefaultAlphaBuffer(true);
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("A quiet, native mail client powered by Kos.Ui and mailio."));
    parser.addHelpOption(); parser.addVersionOption();
    parser.addOption({"language", "Interface language: system, zh_CN or en.", "language"});
    parser.addOption({"demo", "Use isolated synthetic mail; no network or saved credentials."});
    parser.addOption({"data-dir", "Use a separate local data directory.", "path"});
    parser.addOption({"screenshot", "Capture this application's synthetic preview window and exit (requires --demo).", "path"});
    parser.addOption({"review-scenario", "Synthetic review: inbox, compose, compose-close, compose-emoji, compose-font, account or details.", "name", "inbox"});
    parser.addOption({"appearance", "Review appearance: light or dark.", "name", "light"});
    parser.addOption({"review-width", "Synthetic preview window width.", "pixels", "1240"});
    parser.addOption({"review-height", "Synthetic preview window height.", "pixels", "800"});
    parser.process(app);
    const bool demo = parser.isSet("demo");
    if (parser.isSet("language") && !QStringList{"system", "zh_CN", "en"}.contains(parser.value("language"))) {
        std::fprintf(stderr, "Unsupported interface language. Use system, zh_CN or en.\n"); return 2;
    }
    if (parser.isSet("screenshot") && !demo) {
        std::fprintf(stderr, "Screenshot export is only permitted with isolated --demo data.\n"); return 2;
    }
    nkmail::SingleInstance instance;
    // Screenshot exports have no tray and must not activate a live user's window.
    if (!parser.isSet("screenshot")) {
        const auto ownership = instance.acquire();
        if (ownership == nkmail::SingleInstance::Result::Activated) {
            std::fprintf(stdout, "Activated existing NkMail window.\n");
            return 0;
        }
        if (ownership == nkmail::SingleInstance::Result::Error) {
            std::fprintf(stderr, "Cannot acquire or activate NkMail's desktop session instance.\n");
            return 2;
        }
    }
    QTemporaryDir demoDirectory;
    QString root = parser.isSet("data-dir") ? parser.value("data-dir") : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (demo) {
        if (!demoDirectory.isValid()) { std::fprintf(stderr, "Cannot create private preview storage.\n"); return 2; }
        root = demoDirectory.path();
    }
    QDir().mkpath(root);
    QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QLockFile dataLock(QDir(root).filePath("nkmail.lock"));
    if (!dataLock.tryLock(0)) {
        std::fprintf(stderr, "This mailbox data directory is already open in another NkMail instance.\n"); return 2;
    }
    nkmail::LanguageService language(QDir(root).filePath("language.ini"));
    if (parser.isSet("language")) language.setLanguage(parser.value("language"));
    nkmail::MailController mail(demo, root);
    std::unique_ptr<nkmail::TrayService> desktop;
    if (!parser.isSet("screenshot")) desktop = std::make_unique<nkmail::TrayService>(nkmail::createSystemTray());
    std::unique_ptr<nkmail::NotificationService> notifications;
    if (desktop) {
        QObject::connect(&mail, &nkmail::MailController::totalUnreadChanged, desktop.get(), [&] { desktop->setUnreadCount(mail.totalUnread()); });
        desktop->setUnreadCount(mail.totalUnread());
        if (!demo) {
            notifications = std::make_unique<nkmail::NotificationService>();
            QObject::connect(&mail, &nkmail::MailController::newMailNotification, notifications.get(), &nkmail::NotificationService::notify);
            QObject::connect(notifications.get(), &nkmail::NotificationService::activated, &mail, [&](const QVariantMap &target) {
                desktop->showWindow(); mail.activateNotification(target);
            });
        }
    }
    QQmlApplicationEngine engine;
    QObject::connect(&language, &nkmail::LanguageService::languageChanged, &engine, &QQmlApplicationEngine::retranslate);
    engine.rootContext()->setContextProperty(QStringLiteral("reviewAppearance"), demo ? parser.value("appearance") : QStringLiteral("system"));
    engine.rootContext()->setContextProperty(QStringLiteral("forceGlassPreview"),
        qEnvironmentVariableIsSet("NKMAIL_FORCE_GLASS"));
    // Window preferences follow the mailbox data directory. Demo uses its private
    // temporary directory; screenshot reviews never read or write preferences.
    const bool persistWindow = !parser.isSet("screenshot");
    std::unique_ptr<QSettings> windowSettings;
    QVariantMap initialProperties{{QStringLiteral("mail"), QVariant::fromValue(&mail)}};
    initialProperties.insert(QStringLiteral("desktop"), QVariant::fromValue(desktop.get()));
    initialProperties.insert(QStringLiteral("i18n"), QVariant::fromValue(&language));
    if (persistWindow) {
        windowSettings = std::make_unique<QSettings>(QDir(root).filePath("window.ini"), QSettings::IniFormat);
        initialProperties.insert(QStringLiteral("sidebarPreferredWidth"), qBound(152, windowSettings->value("sidebarWidth", 189).toInt(), 340));
        initialProperties.insert(QStringLiteral("listPreferredWidth"), qBound(260, windowSettings->value("listWidth", 280).toInt(), 520));
    }
    engine.setInitialProperties(initialProperties);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule(QStringLiteral("NextKde.Mail"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (desktop && window) {
        QObject::connect(&instance, &nkmail::SingleInstance::activationRequested,
                         desktop.get(), &nkmail::TrayService::showWindow);
        desktop->attach(window, [window] {
            QVariant accepted;
            return QMetaObject::invokeMethod(window, "prepareForQuit", Q_RETURN_ARG(QVariant, accepted))
                && accepted.toBool();
        });
        QObject::connect(desktop.get(), &nkmail::TrayService::exitRequested, &app, &QCoreApplication::quit);
    }
    QRect normalGeometry;
    bool maximized = false;
    QTimer preferenceSave;
    preferenceSave.setSingleShot(true);
    preferenceSave.setInterval(350);
    if (window && windowSettings) {
        auto *screen = window->screen() ? window->screen() : app.primaryScreen();
        const QRect fallback = screen ? screen->availableGeometry() : QRect(0, 0, 1280, 820);
        QRect restored(windowSettings->value("x", fallback.x() + 40).toInt(),
                       windowSettings->value("y", fallback.y() + 40).toInt(),
                       windowSettings->value("width", 1180).toInt(),
                       windowSettings->value("height", 760).toInt());
        // Restore to the screen with the greatest intersection; unplugged screens
        // fall back to the current screen rather than stranding a frameless window.
        QRect available = fallback;
        qint64 overlap = 0;
        for (auto *candidate : app.screens()) {
            const QRect intersection = candidate->availableGeometry().intersected(restored);
            const qint64 area = qint64(intersection.width()) * intersection.height();
            if (!intersection.isEmpty() && area > overlap) { overlap = area; available = candidate->availableGeometry(); }
        }
        restored.setSize(QSize(qBound(qMin(580, available.width()), restored.width(), available.width()),
                               qBound(qMin(520, available.height()), restored.height(), available.height())));
        restored.moveLeft(qBound(available.left(), restored.x(), available.right() - restored.width() + 1));
        restored.moveTop(qBound(available.top(), restored.y(), available.bottom() - restored.height() + 1));
        window->setGeometry(restored);
        window->setProperty("showAvatars", windowSettings->value("showAvatars", false));
        normalGeometry = restored;
        maximized = windowSettings->value("maximized", false).toBool();
        if (maximized) window->showMaximized();
        const auto savePreferences = [&] {
            windowSettings->setValue("x", normalGeometry.x()); windowSettings->setValue("y", normalGeometry.y());
            windowSettings->setValue("width", normalGeometry.width()); windowSettings->setValue("height", normalGeometry.height());
            windowSettings->setValue("maximized", maximized);
            windowSettings->setValue("sidebarWidth", window->property("sidebarPreferredWidth"));
            windowSettings->setValue("listWidth", window->property("listPreferredWidth"));
            windowSettings->setValue("showAvatars", window->property("showAvatars"));
            windowSettings->sync();
            QFile::setPermissions(windowSettings->fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        };
        QObject::connect(&preferenceSave, &QTimer::timeout, &preferenceSave, savePreferences);
        QObject::connect(&app, &QCoreApplication::aboutToQuit, &preferenceSave, savePreferences);
        const auto geometryChanged = [&] {
            if (window->visibility() == QWindow::Windowed) normalGeometry = window->geometry();
            preferenceSave.start();
        };
        QObject::connect(window, &QWindow::xChanged, &preferenceSave, geometryChanged);
        QObject::connect(window, &QWindow::yChanged, &preferenceSave, geometryChanged);
        QObject::connect(window, &QWindow::widthChanged, &preferenceSave, geometryChanged);
        QObject::connect(window, &QWindow::heightChanged, &preferenceSave, geometryChanged);
        QObject::connect(window, &QWindow::visibilityChanged, &preferenceSave, [&](QWindow::Visibility visibility) {
            if (visibility == QWindow::Maximized) maximized = true;
            else if (visibility == QWindow::Windowed) maximized = false;
            preferenceSave.start();
        });
        QQmlProperty(window, "showAvatars").connectNotifySignal(&preferenceSave, SLOT(start()));
        // QQmlProperty bridges QML-generated notify signals to the debounce timer.
        QQmlProperty(window, "sidebarPreferredWidth").connectNotifySignal(&preferenceSave, SLOT(start()));
        QQmlProperty(window, "listPreferredWidth").connectNotifySignal(&preferenceSave, SLOT(start()));
    }
    if (demo && window && (parser.isSet("screenshot") || parser.isSet("review-width") || parser.isSet("review-height"))) {
        window->resize(qBound(580, parser.value("review-width").toInt(), 2000), qBound(520, parser.value("review-height").toInt(), 1600));
    }
    if (demo && parser.isSet("review-scenario") && !parser.isSet("screenshot")) {
        const QString scenario = parser.value("review-scenario");
        QTimer::singleShot(1200, &app, [window, scenario] {
            if (window) QMetaObject::invokeMethod(window, "showReview", Q_ARG(QVariant, QVariant(scenario)));
        });
    }
    if (parser.isSet("screenshot")) {
        const QString path = parser.value("screenshot");
        const QString scenario = parser.value("review-scenario");
        QTimer::singleShot(1200, &app, [window, scenario] {
            if (window) QMetaObject::invokeMethod(window, "showReview", Q_ARG(QVariant, QVariant(scenario)));
        });
        QTimer::singleShot(3000, &app, [window, path, scenario, &app] {
            auto *capture = scenario.startsWith(QStringLiteral("compose")) && window
                ? window->findChild<QQuickWindow *>(QStringLiteral("composerDialog")) : window;
            if (!capture || !capture->isExposed()) { std::fprintf(stderr, "Preview window is not exposed.\n"); app.exit(3); return; }
            // The Flatpak must carry its native protocol module; a successful
            // X11 screenshot alone cannot prove compositor takeover on Wayland.
            const bool requireCompositor = qEnvironmentVariableIntValue("NKMAIL_REVIEW_REQUIRE_COMPOSITOR_CONTROLS") == 1;
#ifdef NKMAIL_FLATPAK_BUILD
            const bool requirePlatform = true;
#else
            const bool requirePlatform = requireCompositor;
#endif
            QQuickItem *controls = nullptr;
            // QObject ownership can include a hidden composer window. Select
            // controls belonging to the window actually being captured.
            for (auto *candidate : capture->findChildren<QQuickItem *>(QStringLiteral("windowControls"))) {
                if (candidate->window() == capture) {
                    controls = candidate;
                    break;
                }
            }
            if (requirePlatform && (!controls || !controls->property("platformReady").toBool())) {
                const auto error = QCoreApplication::translate("MailDiagnostics", "Window-control protocol module did not load.").toUtf8();
                std::fprintf(stderr, "%s\n", error.constData()); app.exit(3); return;
            }
            // Review only. Check that all three published circles have yielded
            // client drawing and input, without inferring actions from object names.
            const auto clientYielded = [controls] {
                if (!controls || !controls->property("compositorActive").toBool()
                        || !controls->property("externalDrawing").toBool())
                    return false;
                const auto layout = controls->property("buttonLayout");
                const auto buttons = layout.canConvert<QJSValue>() ? layout.value<QJSValue>().toVariant().toList()
                                                                   : layout.toList();
                if (buttons.size() != 3)
                    return false;
                for (const auto &button : buttons) {
                    const auto rect = button.toMap();
                    const QRectF bounds(rect.value("x").toReal(), rect.value("y").toReal(),
                                        rect.value("width").toReal(), rect.value("height").toReal());
                    if (!bounds.isValid())
                        return false;
                    const auto center = bounds.center();
                    for (auto *item : controls->childItems()) {
                        if (item->isVisible() && item->contains(item->mapFromItem(controls, center))
                                && (item->opacity() != 0.0 || item->isEnabled()))
                            return false;
                    }
                }
                return true;
            };
            if (requireCompositor && !clientYielded()) {
                const auto error = QCoreApplication::translate("MailDiagnostics", "Compositor window-control takeover was not confirmed.").toUtf8();
                std::fprintf(stderr, "%s\n", error.constData()); app.exit(3); return;
            }
            const QImage image = capture->grabWindow();
            if (image.isNull()) { std::fprintf(stderr, "Application screenshot capture failed.\n"); app.exit(3); return; }
            QDir().mkpath(QFileInfo(path).absolutePath());
            if (!image.save(path)) { std::fprintf(stderr, "Cannot save application screenshot.\n"); app.exit(3); return; }
            std::fprintf(stdout, "Synthetic application screenshot saved.\n"); app.exit(0);
        });
    }
    return app.exec();
}
