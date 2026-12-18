#pragma once

#include <expected>
#include <string>
#include <vector>

// clang-format off
#include <windows.h>
// clang-format on

namespace zenny::core
{
// Preserves the current clipboard contents so that a temporary clipboard use
// can be reverted afterwards. HGLOBAL formats are copied byte for byte, and the
// common GDI-backed formats (bitmap, palette, enhanced metafile) are duplicated
// as owned objects.
class ClipboardSnapshot
{
public:
    ClipboardSnapshot() = default;
    ~ClipboardSnapshot();
    ClipboardSnapshot(const ClipboardSnapshot &) = delete;
    ClipboardSnapshot &operator=(const ClipboardSnapshot &) = delete;
    ClipboardSnapshot(ClipboardSnapshot &&) = delete;
    ClipboardSnapshot &operator=(ClipboardSnapshot &&) = delete;

    // Copies every format currently on the clipboard. Returns an error when a
    // format cannot be preserved, leaving the snapshot empty.
    std::expected<void, std::string> capture();
    // Puts the captured formats back on the clipboard.
    bool restore();

private:
    struct DataEntry
    {
        UINT format = 0;
        HGLOBAL memory = nullptr;
    };

    struct ObjectEntry
    {
        UINT format = 0;
        HANDLE object = nullptr;
    };

    void clear();

    std::vector<DataEntry> m_data;
    std::vector<ObjectEntry> m_objects;
};
} // namespace zenny::core
