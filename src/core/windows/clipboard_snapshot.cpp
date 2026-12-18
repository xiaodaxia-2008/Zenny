#include "clipboard_snapshot.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace zenny::core
{
namespace
{
bool openClipboard()
{
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(nullptr)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

bool isObjectFormat(UINT format)
{
    return format == CF_BITMAP || format == CF_PALETTE ||
           format == CF_ENHMETAFILE;
}

bool isUnsupportedFormat(UINT format)
{
    return format == CF_METAFILEPICT || format == CF_OWNERDISPLAY ||
           (format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST);
}

void releaseObject(UINT format, HANDLE object)
{
    if (!object) {
        return;
    }
    switch (format) {
    case CF_BITMAP:
        DeleteObject(static_cast<HBITMAP>(object));
        break;
    case CF_PALETTE:
        DeleteObject(static_cast<HPALETTE>(object));
        break;
    case CF_ENHMETAFILE:
        DeleteEnhMetaFile(static_cast<HENHMETAFILE>(object));
        break;
    default:
        break;
    }
}

HANDLE duplicateObject(UINT format, HANDLE source)
{
    switch (format) {
    case CF_BITMAP:
        return CopyImage(static_cast<HBITMAP>(source), IMAGE_BITMAP, 0, 0, 0);
    case CF_PALETTE: {
        const auto palette = static_cast<HPALETTE>(source);
        WORD count = 0;
        if (!GetObjectW(palette, sizeof(count), &count) || !count) {
            return nullptr;
        }
        auto *log = static_cast<LOGPALETTE *>(std::malloc(
            sizeof(LOGPALETTE) +
            (static_cast<std::size_t>(count) - 1) * sizeof(PALETTEENTRY)));
        if (!log) {
            return nullptr;
        }
        log->palVersion = 0x300;
        log->palNumEntries = count;
        const UINT entries =
            GetPaletteEntries(palette, 0, count, log->palPalEntry);
        HPALETTE copy = entries == count ? CreatePalette(log) : nullptr;
        std::free(log);
        return copy;
    }
    case CF_ENHMETAFILE:
        return CopyEnhMetaFileW(static_cast<HENHMETAFILE>(source), nullptr);
    default:
        return nullptr;
    }
}
} // namespace

ClipboardSnapshot::~ClipboardSnapshot()
{
    clear();
}

void ClipboardSnapshot::clear()
{
    for (const auto &entry : m_data) {
        if (entry.memory) {
            GlobalFree(entry.memory);
        }
    }
    for (const auto &entry : m_objects) {
        releaseObject(entry.format, entry.object);
    }
    m_data.clear();
    m_objects.clear();
}

std::expected<void, std::string> ClipboardSnapshot::capture()
{
    clear();
    if (!openClipboard()) {
        return std::unexpected("cannot open clipboard");
    }
    std::string error;
    UINT format = 0;
    while (error.empty() && (format = EnumClipboardFormats(format)) != 0) {
        const HANDLE source = GetClipboardData(format);
        if (!source) {
            error = "cannot read clipboard format";
            break;
        }
        if (isObjectFormat(format)) {
            const HANDLE copy = duplicateObject(format, source);
            if (!copy) {
                error = "cannot copy clipboard object";
                break;
            }
            m_objects.push_back({format, copy});
            continue;
        }
        if (isUnsupportedFormat(format)) {
            error = "clipboard contains data that cannot be safely preserved";
            break;
        }
        const auto size = GlobalSize(source);
        if (!size) {
            error = "cannot measure clipboard data";
            break;
        }
        HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, size);
        void *from = GlobalLock(source);
        void *to = copy ? GlobalLock(copy) : nullptr;
        if (!from || !to) {
            if (from) {
                GlobalUnlock(source);
            }
            if (to) {
                GlobalUnlock(copy);
            }
            if (copy) {
                GlobalFree(copy);
            }
            error = "cannot copy clipboard data";
            break;
        }
        std::memcpy(to, from, size);
        GlobalUnlock(source);
        GlobalUnlock(copy);
        m_data.push_back({format, copy});
    }
    CloseClipboard();
    if (!error.empty()) {
        clear();
        return std::unexpected(error);
    }
    return {};
}

bool ClipboardSnapshot::restore()
{
    if (!openClipboard()) {
        return false;
    }
    bool ok = EmptyClipboard();
    for (auto &entry : m_data) {
        if (SetClipboardData(entry.format, entry.memory)) {
            entry.memory = nullptr;
        }
        else {
            ok = false;
        }
    }
    for (auto &entry : m_objects) {
        if (SetClipboardData(entry.format, entry.object)) {
            entry.object = nullptr;
        }
        else {
            ok = false;
        }
    }
    CloseClipboard();
    return ok;
}
} // namespace zenny::core
