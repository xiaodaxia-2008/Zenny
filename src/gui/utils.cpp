#include "utils.h"
#include "core/app_data_dir.h"

namespace zenny
{
QString appDataDir()
{
    const auto u8 = zenny::core::appDataDir().u8string();
    return QString::fromUtf8(reinterpret_cast<const char *>(u8.data()),
                             static_cast<qsizetype>(u8.size()));
}

} // namespace zenny
