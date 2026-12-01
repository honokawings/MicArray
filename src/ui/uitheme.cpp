#include "ui/uitheme.h"

#include <QColor>

// Referencing the resource explicitly also links the icons from MicArrayCore in static builds.
static void ensureWorkspaceIcons()
{
    static const bool registered = [] { Q_INIT_RESOURCE(workspaceicons); return true; }();
    Q_UNUSED(registered);
}

namespace MicArray {

UiTheme uiThemeFromName(const QString &name)
{
    return name.trimmed().compare(QStringLiteral("dark"), Qt::CaseInsensitive) == 0
        ? UiTheme::Dark
        : UiTheme::Light;
}

QString uiThemeName(UiTheme theme)
{
    return theme == UiTheme::Dark ? QStringLiteral("dark") : QStringLiteral("light");
}

QPalette paletteForUiTheme(UiTheme theme)
{
    const bool dark = theme == UiTheme::Dark;
    const QColor canvas(dark ? "#141c27" : "#f1f4f8");
    const QColor surface(dark ? "#202b39" : "#ffffff");
    const QColor subtle(dark ? "#2a384a" : "#e7edf5");
    const QColor text(dark ? "#edf3fa" : "#172738");
    const QColor muted(dark ? "#b2c0cf" : "#516579");
    const QColor line(dark ? "#50617a" : "#bfccd9");
    const QColor accent(dark ? "#8ec4ff" : "#155cad");
    const QColor onAccent(dark ? "#112236" : "#ffffff");
    const QColor disabled(dark ? "#94a3b3" : "#65788a");

    QPalette palette;
    palette.setColor(QPalette::Window, canvas);
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Base, surface);
    palette.setColor(QPalette::AlternateBase, subtle);
    palette.setColor(QPalette::Button, surface);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::PlaceholderText, muted);
    palette.setColor(QPalette::ToolTipBase, surface);
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Mid, line);
    palette.setColor(QPalette::Dark, muted);
    palette.setColor(QPalette::Light, subtle);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, onAccent);
    palette.setColor(QPalette::Link, accent);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Button, subtle);
    return palette;
}

QString styleSheetForUiTheme(UiTheme theme)
{
    ensureWorkspaceIcons();
    const auto palette = paletteForUiTheme(theme);
    return QStringLiteral(R"(
QMainWindow, QDialog {
    background: palette(window);
}
QFrame[panel="true"], QGroupBox, QTabWidget::pane {
    background: palette(base);
    border: 1px solid palette(mid);
    border-radius: 6px;
}
QGroupBox {
    margin-top: 10px;
    padding-top: 9px;
    font-weight: 600;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 10px;
    padding: 0 5px;
    color: palette(window-text);
}
QTabWidget::tab-bar {
    alignment: left;
}
QTabBar::tab {
    color: palette(dark);
    border: none;
    border-bottom: 3px solid transparent;
    background: transparent;
    padding: 7px 11px 5px 11px;
}
QTabBar::tab:hover {
    background: palette(alternate-base);
}
QTabBar#workspaceFunctionBar::tab {
    padding-left: 7px;
    padding-right: 7px;
}
QTabBar::tab:selected {
    color: palette(highlight);
    border-bottom-color: palette(highlight);
    font-weight: 600;
}
QTabBar:focus::tab:selected {
    background: palette(alternate-base);
}
QPushButton, QComboBox, QAbstractSpinBox, QLineEdit,
QToolButton#workspaceMenu {
    min-height: 1.35em;
    color: palette(button-text);
    background: palette(button);
    border: 1px solid palette(mid);
    border-radius: 5px;
    padding: 5px 8px;
}
QPushButton:hover, QComboBox:hover, QAbstractSpinBox:hover, QLineEdit:hover,
QToolButton#workspaceMenu:hover {
    border-color: palette(dark);
}
QPushButton:pressed, QToolButton#workspaceMenu:pressed {
    background: palette(alternate-base);
}
QPushButton:focus, QComboBox:focus, QAbstractSpinBox:focus, QLineEdit:focus,
QToolButton#workspaceMenu:focus {
    border: 2px solid palette(highlight);
    padding: 4px 7px;
}
QPushButton[primaryAction="true"]:enabled {
    background: palette(highlight);
    color: palette(highlighted-text);
    border: 1px solid palette(highlight);
}
QPushButton[primaryAction="true"]:enabled:hover {
    background: %1;
}
QPushButton[primaryAction="true"]:enabled:pressed {
    background: %2;
}
QPushButton[primaryAction="true"]:enabled:focus {
    border: 2px solid palette(window-text);
}
QPushButton:disabled, QComboBox:disabled, QAbstractSpinBox:disabled,
QLineEdit:disabled {
    color: %3;
    background: palette(alternate-base);
}
QComboBox QLineEdit, QAbstractSpinBox QLineEdit {
    background: transparent;
    border: none;
    min-height: 0;
    padding: 0;
}
QComboBox {
    padding-right: 22px;
}
QComboBox:focus {
    padding-right: 21px;
}
QComboBox::drop-down, QAbstractSpinBox::up-button, QAbstractSpinBox::down-button {
    subcontrol-origin: border;
    border: none;
    width: 20px;
    background: transparent;
}
QComboBox::drop-down {
    subcontrol-position: center right;
}
QAbstractSpinBox::up-button {
    subcontrol-position: top right;
}
QAbstractSpinBox::down-button {
    subcontrol-position: bottom right;
}
QComboBox::down-arrow, QAbstractSpinBox::down-arrow {
    image: url(:/workspace/icons/chevron-down.png);
    width: 12px;
    height: 12px;
}
QAbstractSpinBox::up-arrow {
    image: url(:/workspace/icons/chevron-up.png);
    width: 12px;
    height: 12px;
}
QCheckBox::indicator {
    width: 15px;
    height: 15px;
    border: 1px solid palette(dark);
    border-radius: 3px;
    background: palette(base);
}
QCheckBox::indicator:checked {
    border-color: palette(highlight);
    background: palette(highlight);
    image: url(:/workspace/icons/check-%4.png);
}
QCheckBox::indicator:disabled {
    border-color: palette(mid);
    background: %3;
}
QCheckBox::indicator:unchecked:disabled {
    background: palette(alternate-base);
}
QCheckBox:focus {
    color: palette(highlight);
}
QCheckBox::indicator:focus {
    border: 2px solid palette(highlight);
    width: 13px;
    height: 13px;
}
QToolButton#workspaceMenu::menu-indicator {
    subcontrol-origin: padding;
    subcontrol-position: center right;
    right: 3px;
}
QSlider::groove:horizontal {
    height: 4px;
    border-radius: 2px;
    background: palette(mid);
}
QSlider::sub-page:horizontal {
    background: palette(highlight);
    border-radius: 2px;
}
QSlider::handle:horizontal {
    width: 14px;
    margin: -6px 0;
    background: palette(base);
    border: 2px solid palette(highlight);
    border-radius: 8px;
}
QSlider::handle:horizontal:focus, QSlider::handle:horizontal:pressed {
    background: palette(highlight);
}
QPlainTextEdit, QTextEdit, QTableView, QListView {
    background: palette(base);
    color: palette(text);
    border: 1px solid palette(mid);
    border-radius: 5px;
    selection-background-color: palette(highlight);
    selection-color: palette(highlighted-text);
}
QHeaderView::section {
    background: palette(alternate-base);
    color: palette(text);
    border: none;
    padding: 5px;
}
QToolTip {
    color: palette(tool-tip-text);
    background: palette(tool-tip-base);
    border: 1px solid palette(mid);
    padding: 4px 6px;
}
)")
        .arg(theme == UiTheme::Dark ? QStringLiteral("#aed4ff") : QStringLiteral("#104e95"),
             theme == UiTheme::Dark ? QStringLiteral("#79b3f1") : QStringLiteral("#113e72"),
             palette.color(QPalette::Disabled, QPalette::ButtonText).name(), uiThemeName(theme));
}

} // namespace MicArray
