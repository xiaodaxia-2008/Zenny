#include "app_config.h"
#include "../core/config_store.h"
#include "json_utils.h"
#include "logging.h"
#include "utils.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QLocale>
#include <QStringList>
#include <QTimer>
#include <QTranslator>

#include <filesystem>
#include <memory>
#include <stdexcept>

namespace zenny
{

// ═══════════════════════════════════════════════════════════════════
// Internal state
// ═══════════════════════════════════════════════════════════════════

namespace
{

AppConfigData s_defaultConfig;
AppConfigData s_config;
bool s_loaded = false;
bool s_dirty = false;
QTimer *s_saveTimer = nullptr;
std::shared_ptr<core::ConfigStore> s_configStore;
nlohmann::json s_configBaseline;

void scheduleSave()
{
    if (!QCoreApplication::instance()) {
        saveAppConfig();
        return;
    }

    if (!s_saveTimer) {
        s_saveTimer = new QTimer(QCoreApplication::instance());
        s_saveTimer->setSingleShot(true);
        s_saveTimer->setInterval(500);
        QObject::connect(s_saveTimer, &QTimer::timeout, []() {
            if (s_dirty) {
                saveAppConfig();
            }
        });
    }
    s_saveTimer->start();
}

} // namespace

// ═══════════════════════════════════════════════════════════════════
// Config loading / saving
// ═══════════════════════════════════════════════════════════════════

void ensureLoaded()
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;

    try {
        QFile defaultFile(":/resources/misc/config.json");
        if (!defaultFile.open(QIODevice::ReadOnly)) {
            throw std::runtime_error("cannot open bundled default config");
        }
        const auto defaults =
            nlohmann::json::parse(defaultFile.readAll().constData());
        s_defaultConfig = defaults.get<AppConfigData>();
        const auto userPath = appConfigPath().toUtf8();
        s_configStore = std::make_shared<core::ConfigStore>(
            defaults, std::filesystem::u8path(userPath.constData()));
        std::string error;
        if (!s_configStore->load(error)) {
            throw std::runtime_error(error);
        }
        s_configBaseline = s_configStore->document();
        s_config = s_configBaseline.get<AppConfigData>();
        SPDLOG_INFO("config: loaded {}", appConfigPath());

        // Keep the OCR provider list in sync with the supported engine.
        // Older user configs may still contain removed providers.
        const bool removedSystem = s_config.ocrPresets.erase("system-ocr") > 0;
        const bool removedTesseract =
            s_config.ocrPresets.erase("tesseract-ocr") > 0;
        if (removedSystem || removedTesseract) {
            if (s_config.settings.ocrProviderId == "system-ocr" ||
                s_config.settings.ocrProviderId == "tesseract-ocr")
            {
                s_config.settings.ocrProviderId = "ppocrv6-small-ocr";
            }
            s_dirty = true;
        }
    }
    catch (const std::exception &e) {
        SPDLOG_WARN("config: failed to load: {}", e.what());
        s_config = s_defaultConfig;
    }
}

AppConfigData &appConfig()
{
    ensureLoaded();
    return s_config;
}

bool saveAppConfig()
{
    ensureLoaded();
    if (!s_configStore) {
        SPDLOG_WARN("config: config store is not initialized");
        return false;
    }
    auto document = nlohmann::json(s_config);
    auto merged = s_configStore->mergeDocument(s_configBaseline, document);
    if (!merged) {
        SPDLOG_WARN("config: cannot write {}: {}", appConfigPath(),
                    merged.error());
        return false;
    }
    s_config = merged->get<AppConfigData>();
    s_configBaseline = std::move(*merged);
    s_dirty = false;
    SPDLOG_DEBUG("config: saved {}", appConfigPath());
    return true;
}

std::shared_ptr<core::ConfigStore> sharedAppConfigStore()
{
    ensureLoaded();
    return s_configStore;
}

bool refreshAppConfigFromStore()
{
    ensureLoaded();
    if (!s_configStore) {
        return false;
    }
    if (s_dirty) {
        return saveAppConfig();
    }
    try {
        auto current = s_configStore->document();
        auto config = current.get<AppConfigData>();
        s_config = std::move(config);
        s_configBaseline = std::move(current);
        return true;
    }
    catch (const std::exception &error) {
        SPDLOG_WARN("config: cannot refresh shared configuration: {}",
                    error.what());
        return false;
    }
}

bool resetAppConfigToDefaults()
{
    ensureLoaded();
    s_config = s_defaultConfig;
    s_dirty = true;
    if (s_saveTimer) {
        s_saveTimer->stop();
    }
    SPDLOG_INFO("config: resetting user config to defaults");
    return saveAppConfig();
}

QString appConfigPath()
{
    return QDir(zenny::appDataDir()).filePath("config.json");
}

void markConfigDirty()
{
    s_dirty = true;
    scheduleSave();
}

// ═══════════════════════════════════════════════════════════════════
// Language
// ═══════════════════════════════════════════════════════════════════

namespace
{

QTranslator *s_appTranslator = nullptr;
QTranslator *s_qtTranslator = nullptr;

QLocale localeForLanguage(const QString &language)
{
    if (language == QStringLiteral("zh")) {
        return QLocale(QLocale::Chinese, QLocale::China);
    }
    return QLocale(QLocale::English);
}

QString normalizedLanguage(const QString &language)
{
    if (language == QStringLiteral("zh") || language == QStringLiteral("en")) {
        return language;
    }
    return systemAppLanguage();
}

void removeTranslator(QTranslator *&translator)
{
    if (!translator) {
        return;
    }
    QApplication::removeTranslator(translator);
    delete translator;
    translator = nullptr;
}

} // namespace

QString systemAppLanguage()
{
    return QLocale::system().language() == QLocale::Chinese
               ? QStringLiteral("zh")
               : QStringLiteral("en");
}

QString currentAppLanguage()
{
    const auto &lang = appConfig().settings.language;
    if (lang.empty() || lang == "system") {
        return systemAppLanguage();
    }
    return normalizedLanguage(QString::fromStdString(lang));
}

void installAppTranslations(const QString &language, QObject *parent,
                            QTranslator *&appTranslator,
                            QTranslator *&qtTranslator)
{
    removeTranslator(s_appTranslator);
    removeTranslator(s_qtTranslator);
    appTranslator = nullptr;
    qtTranslator = nullptr;

    const QString normalized = normalizedLanguage(language);
    if (normalized == QStringLiteral("en")) {
        return;
    }

    const QLocale locale = localeForLanguage(normalized);
    auto *appT = new QTranslator(parent);
    if (appT->load(locale, QStringLiteral("Zenny"), QStringLiteral("_"),
                   QStringLiteral(":/i18n")))
    {
        SPDLOG_DEBUG("loading app translation for {}", normalized);
        s_appTranslator = appT;
        QApplication::installTranslator(s_appTranslator);
    }
    else {
        delete appT;
    }

    auto *qtT = new QTranslator(parent);
    if (qtT->load(locale, QStringLiteral("qt"), QStringLiteral("_"),
                  QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
    {
        s_qtTranslator = qtT;
        QApplication::installTranslator(s_qtTranslator);
    }
    else {
        delete qtT;
    }

    appTranslator = s_appTranslator;
    qtTranslator = s_qtTranslator;
}

} // namespace zenny
