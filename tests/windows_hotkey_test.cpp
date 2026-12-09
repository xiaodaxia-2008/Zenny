#include "../src/core/desktop_text_input.h"
#include "../src/gui/hotkey_keys.h"

#include <QKeyEvent>
#include <QString>

#include <Windows.h>

#include <catch2/catch_test_macros.hpp>

namespace
{

QString nativeSingleKeyName(int key, quint32 nativeVirtualKey,
                            quint32 nativeScanCode)
{
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier, nativeScanCode,
                    nativeVirtualKey, 0, QString(), false, 1);
    return zenny::nativeSingleKeyName(&event);
}

} // namespace

TEST_CASE("Windows core text input rejects invalid UTF-8")
{
    REQUIRE(zenny::core::typeTextToActiveWindow(""));
    const auto result =
        zenny::core::typeTextToActiveWindow(std::string("\xff", 1));
    REQUIRE_FALSE(result);
    REQUIRE(result.error() == "text is not valid UTF-8");
}

TEST_CASE("Windows Qt modifier events preserve single-key identity")
{
    REQUIRE(nativeSingleKeyName(Qt::Key_Control, VK_CONTROL, 0x1D) ==
            QStringLiteral("LeftCtrl"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Control, VK_CONTROL, 0xE01D) ==
            QStringLiteral("RightCtrl"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Alt, VK_MENU, 0x38) ==
            QStringLiteral("LeftAlt"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Alt, VK_MENU, 0xE038) ==
            QStringLiteral("RightAlt"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Shift, VK_SHIFT, 0x2A) ==
            QStringLiteral("LeftShift"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Shift, VK_SHIFT, 0x36) ==
            QStringLiteral("RightShift"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Meta, VK_LWIN, 0xE05B) ==
            QStringLiteral("LeftWin"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Meta, VK_RWIN, 0xE05C) ==
            QStringLiteral("RightWin"));
}

TEST_CASE(
    "Windows Qt explicitly reported left/right modifier keys are accepted")
{
    REQUIRE(nativeSingleKeyName(Qt::Key_Control, VK_LCONTROL, 0x1D) ==
            QStringLiteral("LeftCtrl"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Control, VK_RCONTROL, 0xE01D) ==
            QStringLiteral("RightCtrl"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Alt, VK_LMENU, 0x38) ==
            QStringLiteral("LeftAlt"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Alt, VK_RMENU, 0xE038) ==
            QStringLiteral("RightAlt"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Shift, VK_LSHIFT, 0x2A) ==
            QStringLiteral("LeftShift"));
    REQUIRE(nativeSingleKeyName(Qt::Key_Shift, VK_RSHIFT, 0x36) ==
            QStringLiteral("RightShift"));
}
