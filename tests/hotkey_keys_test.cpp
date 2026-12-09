#include "../src/gui/hotkey_keys.h"

#include <catch2/catch_test_macros.hpp>

using zenny::canonicalSingleKeyName;

TEST_CASE("Single-key hotkey names have canonical forms")
{
    REQUIRE(canonicalSingleKeyName("RightCtrl") == QStringLiteral("RightCtrl"));
    REQUIRE(canonicalSingleKeyName("Right Ctrl") ==
            QStringLiteral("RightCtrl"));
    REQUIRE(canonicalSingleKeyName("RCONTROL") == QStringLiteral("RightCtrl"));
    REQUIRE(canonicalSingleKeyName("RightAlt") == QStringLiteral("RightAlt"));
    REQUIRE(canonicalSingleKeyName("Right Alt") == QStringLiteral("RightAlt"));
    REQUIRE(canonicalSingleKeyName("AltGr") == QStringLiteral("RightAlt"));
    REQUIRE(canonicalSingleKeyName("LeftShift") == QStringLiteral("LeftShift"));
    REQUIRE(canonicalSingleKeyName("RightWin") == QStringLiteral("RightWin"));
    REQUIRE(canonicalSingleKeyName("LeftWindows") == QStringLiteral("LeftWin"));
}

TEST_CASE("Single-key hotkey names do not swallow regular shortcuts")
{
    REQUIRE(canonicalSingleKeyName("Ctrl+Alt+Space").isEmpty());
    REQUIRE(canonicalSingleKeyName("Ctrl").isEmpty());
    REQUIRE(canonicalSingleKeyName("Alt").isEmpty());
    REQUIRE(canonicalSingleKeyName("Space").isEmpty());
    REQUIRE(canonicalSingleKeyName("F1").isEmpty());
    REQUIRE(canonicalSingleKeyName("").isEmpty());
}
