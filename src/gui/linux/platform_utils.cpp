#include "../platform_utils.h"
#include "../../core/desktop_paste.h"

#include "../logging.h"

#include <QApplication>
#include <QClipboard>
#include <QMimeData>
#include <QThread>

namespace zenny
{

void configureNonActivatingOverlay(WId)
{
}

void pasteTextToActiveWindow(const QString &text, bool useClipboard,
                             bool copyToClipboard, bool restoreClipboard)
{
    if (text.isEmpty()) {
        return;
    }

    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard) {
        return;
    }

    if (!useClipboard) {
        if (copyToClipboard) {
            clipboard->setText(text);
        }
        SPDLOG_WARN("Direct text input is not available on Linux; "
                    "enable clipboard paste instead");
        return;
    }

    QMimeData *originalData = nullptr;
    const bool shouldRestore = restoreClipboard && !copyToClipboard;
    if (!copyToClipboard) {
        const QMimeData *currentData = clipboard->mimeData();
        if (currentData) {
            originalData = new QMimeData();
            for (const QString &format : currentData->formats()) {
                originalData->setData(format, currentData->data(format));
            }
        }
    }

    clipboard->setText(text);
    QThread::msleep(20);

    const auto pasted = core::sendPasteShortcut();
    if (!pasted) {
        SPDLOG_WARN("Failed to paste text: {}", pasted.error());
    }
    if (originalData && (shouldRestore || !pasted)) {
        if (pasted) {
            QThread::msleep(50);
        }
        clipboard->setMimeData(originalData);
    }
    else {
        delete originalData;
    }
}

SelectedTextSnapshot readSelectedText()
{
    return {};
}

bool replaceSelectedText(const SelectedTextSnapshot &, const QString &, bool,
                         bool, bool)
{
    return false;
}

} // namespace zenny
