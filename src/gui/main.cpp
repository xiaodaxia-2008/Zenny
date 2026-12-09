#include "app_config.h"
#include "local_ai_api_server.h"
#include "logging.h"
#include "main_window.h"
#include "single_instance.h"
#include "theme.h"

#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QMessageBox>

int main(int argc, char *argv[])
{
    spdlog::set_level(spdlog::level::debug);
    spdlog::default_logger()->set_level(spdlog::level::debug);
    SPDLOG_DEBUG("starting application");

    QApplication app(argc, argv);
    QFont appFont = app.font();
    appFont.setPointSizeF(appFont.pointSizeF() + 1.0);
    app.setFont(appFont);
    SPDLOG_DEBUG("QApplication created");
    QApplication::setApplicationName("Zenny");
    QApplication::setApplicationDisplayName("Zenny Voice Input");
    QApplication::setApplicationVersion(PROJECT_VERSION_STR);
    QApplication::setOrganizationName("ZenShawn");
    QApplication::setWindowIcon(QIcon(":/resources/icons/icon.png"));

    zenny::SingleInstance singleInstance(QStringLiteral("Zenny"));
    if (!singleInstance.start()) {
        return 0;
    }

    QObject::connect(&app, &QCoreApplication::aboutToQuit,
                     &zenny::saveAppConfig);

    zenny::initLogger();
    SPDLOG_DEBUG("file logger initialized");

    SPDLOG_DEBUG("config path {}", zenny::appConfigPath());

    try {
        // Load the user config before starting the API server thread.
        (void)zenny::appConfig();

        // Apply the configured theme before any window is shown.
        zenny::applyTheme(
            zenny::themeModeFromString(zenny::appConfig().settings.theme));

        // Construct the server first so MainWindow can connect its signals.
        // Start listening only after its controller has been initialized.
        zenny::LocalAiApiServer apiServer;

        const bool startHidden = zenny::appConfig().settings.startMinimized;

        SPDLOG_DEBUG("constructing MainWindow");
        zenny::MainWindow window;
        apiServer.applySettings();
        QObject::connect(&singleInstance,
                         &zenny::SingleInstance::activationRequested, &window,
                         [&window]() {
                             window.showNormal();
                             window.raise();
                             window.activateWindow();
                         });
        SPDLOG_DEBUG("MainWindow constructed");
        if (!startHidden) {
            SPDLOG_DEBUG("showing MainWindow");
            window.show();
        }
        else {
            SPDLOG_DEBUG("start hidden is enabled");
        }

        SPDLOG_DEBUG("entering event loop");
        const int exitCode = app.exec();
        apiServer.shutdown();
        return exitCode;
    }
    catch (const std::exception &e) {
        SPDLOG_ERROR("exception during startup: {}", e.what());
        const auto result = QMessageBox::critical(
            nullptr, QStringLiteral("Zenny"),
            QObject::tr("An error occurred: %1\n\n"
                        "Reset configuration to defaults?")
                .arg(e.what()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (result == QMessageBox::Yes) {
            zenny::resetAppConfigToDefaults();
            QMessageBox::information(
                nullptr, QStringLiteral("Zenny"),
                QObject::tr("Configuration has been reset. "
                            "Please restart the application."));
        }
        return 1;
    }
}
