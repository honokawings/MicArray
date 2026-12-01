#pragma once

#include <QPalette>
#include <QString>

namespace MicArray {

enum class UiTheme {
    Light,
    Dark,
};

UiTheme uiThemeFromName(const QString &name);
QString uiThemeName(UiTheme theme);
QPalette paletteForUiTheme(UiTheme theme);
QString styleSheetForUiTheme(UiTheme theme);

} // namespace MicArray
