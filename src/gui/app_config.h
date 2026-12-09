#pragma once

#include "../core/app_config_types.h"

#include <QString>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class QObject;
class QTranslator;

namespace zenny
{
namespace core
{
class ConfigStore;
}

// ═══════════════════════════════════════════════════════════════════
// Config structs — typed mirror of resources/misc/config.json
// ═══════════════════════════════════════════════════════════════════

// ═══════════════════════════════════════════════════════════════════
// Global config access
// ═══════════════════════════════════════════════════════════════════

AppConfigData &appConfig();
void markConfigDirty();
bool resetAppConfigToDefaults();
bool saveAppConfig();
std::shared_ptr<core::ConfigStore> sharedAppConfigStore();
bool refreshAppConfigFromStore();

// ═══════════════════════════════════════════════════════════════════
// Utility
// ═══════════════════════════════════════════════════════════════════

QString appConfigPath();

// ═══════════════════════════════════════════════════════════════════
// Language
// ═══════════════════════════════════════════════════════════════════

QString systemAppLanguage();
QString currentAppLanguage();
void installAppTranslations(const QString &language, QObject *parent,
                            QTranslator *&appTranslator,
                            QTranslator *&qtTranslator);

} // namespace zenny
