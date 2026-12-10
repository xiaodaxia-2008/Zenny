#include "../app_data_dir.h"

#include <cstdlib>
#include <shlobj.h>
#include <windows.h>

namespace zenny::core
{
std::filesystem::path appDataDir()
{
    if (const wchar_t *overrideDir = _wgetenv(L"ZENNY_DATA_DIR");
        overrideDir && *overrideDir)
    {
        return std::filesystem::path(overrideDir).lexically_normal();
    }

    PWSTR roamingAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr,
                                       &roamingAppData)) &&
        roamingAppData)
    {
        std::filesystem::path base(roamingAppData);
        CoTaskMemFree(roamingAppData);
        return base / "ZenShawn" / "Zenny";
    }
    if (roamingAppData) {
        CoTaskMemFree(roamingAppData);
    }

    if (const wchar_t *appData = _wgetenv(L"APPDATA"); appData && *appData) {
        return std::filesystem::path(appData) / "ZenShawn" / "Zenny";
    }
    return std::filesystem::current_path() / ".ZennyData";
}
} // namespace zenny::core
