#pragma once

#include "embedded_resources.h"

#include <Raven.h>
#include <spdlog/spdlog.h>

#include <string_view>

namespace zenny::gui
{
inline void applyAppLanguage(std::string_view languageSetting)
{
    if (languageSetting == "zh" || languageSetting == "zh-CN") {
        Rlocale_set_language("zh-CN");
    }
    else if (languageSetting == "en") {
        Rlocale_set_language("en");
    }
    else {
        const char *sysLang = Rlocale_get_system_language();
        if (sysLang && std::string_view(sysLang).starts_with("zh")) {
            Rlocale_set_language("zh-CN");
        }
        else {
            Rlocale_set_language("en");
        }
    }
}

inline std::string_view embeddedResource(std::string_view virtualPath)
{
    for (const auto &res : kEmbeddedResources) {
        if (virtualPath == res.virtualPath) {
            return {reinterpret_cast<const char *>(res.data), res.size};
        }
    }
    return {};
}

inline void registerEmbeddedResources()
{
    for (const auto &res : kEmbeddedResources) {
        Rfile_register_memory(res.virtualPath, res.data, res.size, R_FALSE);
    }
}

inline Rid loadXmlWidget(const char *virtualPath)
{
    Rid doc = Rxml_document_load(virtualPath);
    if (doc == R_INVALID_ID) {
        spdlog::error("[ui] Failed to load XML widget: {}", virtualPath);
        return R_INVALID_ID;
    }
    Rid widget = Rxml_document_create_widget(doc);
    Rxml_document_destroy(doc);
    if (widget == R_INVALID_ID) {
        spdlog::error("[ui] Failed to instantiate XML widget: {}", virtualPath);
    }
    return widget;
}

inline Rid loadXmlWindow(const char *virtualPath)
{
    Rid doc = Rxml_document_load(virtualPath);
    if (doc == R_INVALID_ID) {
        spdlog::error("[ui] Failed to load XML window: {}", virtualPath);
        return R_INVALID_ID;
    }
    Rid window = Rxml_document_create_window(doc);
    Rxml_document_destroy(doc);
    if (window == R_INVALID_ID) {
        spdlog::error("[ui] Failed to instantiate XML window: {}", virtualPath);
    }
    return window;
}
} // namespace zenny::gui
