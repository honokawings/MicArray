#include "ui/arraylevelwidget.h"
#include "ui/developeraccess.h"
#include "ui/mainwindow.h"
#include "ui/uitheme.h"

#include <QAction>
#include <QDialog>
#include <QImage>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <limits>

using namespace MicArray;

namespace {

QImage render(ArrayLevelWidget &widget)
{
    QImage image(widget.size(), QImage::Format_RGB32);
    widget.render(&image);
    return image;
}

QPoint peakDot(const QImage &image)
{
    QRect redPixels;
    for (int y = 0; y < image.height(); ++y) {
        bool foundInRow = false;
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (color.red() > 130 && color.red() > color.green() * 1.4 && color.green() > color.blue()) {
                redPixels |= QRect(x, y, 1, 1);
                foundInRow = true;
            }
        }
        // The readout below the illuminated dot can contain red subpixels on Windows.
        if (!foundInRow && !redPixels.isEmpty()) {
            break;
        }
    }
    return redPixels.isEmpty() ? QPoint(-1, -1) : redPixels.center();
}

} // namespace

class ArrayLevelTest : public QObject
{
    Q_OBJECT

private slots:
    void mapsEveryDotToItsPhysicalChannel_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << QSize(260, 198) << false;
        QTest::newRow("dark-and-compact") << QSize(108, 78) << true;
    }

    void mapsEveryDotToItsPhysicalChannel()
    {
        QFETCH(QSize, size);
        QFETCH(bool, dark);
        ArrayLevelWidget widget;
        widget.setPalette(paletteForUiTheme(dark ? UiTheme::Dark : UiTheme::Light));
        widget.resize(size);
        widget.show();
        QCoreApplication::processEvents();
        QSignalSpy selected(&widget, &ArrayLevelWidget::channelSelected);
        QVector<QPoint> centers;
        for (int channel = 0; channel < 48; ++channel) {
            QVector<float> levels(48, -120);
            levels[channel] = 0;
            widget.setLevels(levels);
            const QPoint center = peakDot(render(widget));
            QVERIFY2(widget.rect().contains(center), qPrintable(QStringLiteral("CH%1").arg(channel)));
            if (channel % 8) {
                QVERIFY(center.x() > centers.last().x());
                QVERIFY(qAbs(center.y() - centers.last().y()) <= 1);
            }
            if (channel >= 8) {
                QVERIFY(center.y() > centers.at(channel - 8).y());
                QVERIFY(qAbs(center.x() - centers.at(channel - 8).x()) <= 1);
            }
            centers.append(center);
            QTest::mouseClick(&widget, Qt::LeftButton, {}, center);
            QCOMPARE(widget.selectedChannel(), channel);
            QCOMPARE(selected.count(), 1);
            QCOMPARE(selected.takeFirst().first().toInt(), channel);
        }
        QTest::mousePress(&widget, Qt::LeftButton, {}, centers.first());
        QTest::mouseRelease(&widget, Qt::LeftButton, {}, centers.last());
        QVERIFY(selected.isEmpty());
    }

    void selectionSupportsKeyboardAndSilentRestore()
    {
        ArrayLevelWidget widget;
        QSignalSpy selected(&widget, &ArrayLevelWidget::channelSelected);
        widget.setSelectedChannel(39);
        widget.setSelectedChannel(-1);
        widget.setSelectedChannel(48);
        QCOMPARE(widget.selectedChannel(), 39);
        QTest::keyClick(&widget, Qt::Key_Right);
        QVERIFY(selected.isEmpty());
        QTest::keyClick(&widget, Qt::Key_Down);
        QTest::keyClick(&widget, Qt::Key_Down);
        QCOMPARE(widget.selectedChannel(), 47);
        QCOMPARE(selected.count(), 1);
        QTest::keyClick(&widget, Qt::Key_Left);
        QCOMPARE(widget.selectedChannel(), 46);
        QTest::keyClick(&widget, Qt::Key_Up);
        QCOMPARE(widget.selectedChannel(), 38);
        QTest::keyClick(&widget, Qt::Key_Home);
        QCOMPARE(widget.selectedChannel(), 0);
        QTest::keyClick(&widget, Qt::Key_End);
        QCOMPARE(widget.selectedChannel(), 47);
        selected.clear();
        QTest::keyClick(&widget, Qt::Key_Space);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(selected.count(), 2);
        QVERIFY(widget.accessibleDescription().contains(QStringLiteral("CH47")));
    }

    void levelChangesAreLocalAndResetOnMissingAudio()
    {
        ArrayLevelWidget widget;
        widget.resize(240, 180);
        widget.setSelectedChannel(4);
        const QImage empty = render(widget);
        QVector<float> levels(48, -120);
        levels[29] = 0;
        widget.setLevels(levels);
        const QImage peak = render(widget);
        const QPoint center = peakDot(peak);
        QVERIFY(widget.rect().contains(center));
        const QColor loud = peak.pixelColor(center);
        levels[29] = -30;
        widget.setLevels(levels);
        const QColor medium = render(widget).pixelColor(center);
        QVERIFY(medium.green() > medium.red());
        QVERIFY(loud.red() > medium.red() + 50);
        levels[29] = std::numeric_limits<float>::quiet_NaN();
        widget.setLevels(levels);
        QCOMPARE(render(widget).pixelColor(center), empty.pixelColor(center));
        widget.setLevels(QVector<float>(47, 0.0f));
        QCOMPARE(render(widget), empty);
        widget.setLevels(QVector<float>(48, 0.0f));
        widget.clearLevels();
        QCOMPARE(render(widget), empty);
        QCOMPARE(widget.selectedChannel(), 4);
    }

    void fullColorScaleUsesConfiguredBounds()
    {
        ArrayLevelWidget widget;
        widget.resize(240, 180);
        QVector<float> levels(48, -120.0f);
        levels[29] = 0;
        widget.setLevels(levels);
        const QPoint center = peakDot(render(widget));
        QVERIFY(widget.rect().contains(center));
        const ArrayLevelRange range{-65, -15};
        widget.setColorRange(range);
        const auto colorAt = [&](float db) {
            levels[29] = db;
            widget.setLevels(levels);
            return render(widget).pixelColor(center);
        };
        const auto violet = colorAt(-65);
        const auto blue = colorAt(-55);
        const auto cyan = colorAt(-45);
        const auto green = colorAt(-35);
        const auto amber = colorAt(-25);
        const auto red = colorAt(-15);
        QVERIFY(violet.blue() > violet.red() && violet.red() > violet.green());
        QVERIFY(blue.blue() > blue.green() && blue.green() > blue.red());
        QVERIFY(cyan.green() > cyan.red() * 2 && cyan.green() > cyan.blue() * 0.8);
        QVERIFY(green.green() > green.red() * 2 && green.green() > green.blue());
        QVERIFY(amber.red() > amber.green() && amber.green() > amber.blue() + 55);
        QVERIFY(red.red() > red.green() + 65 && red.green() > red.blue());
        QCOMPARE(colorAt(-100), violet);
        QCOMPARE(colorAt(0), red);
        QVERIFY(colorAt(-120) != violet);
        widget.clearLevels();
        QCOMPARE(render(widget).pixelColor(center), colorAt(-120));
    }

    void developerColorRangePreviewsCancelsAndPersists()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("MicArrayTests"));
        QCoreApplication::setApplicationName(QStringLiteral("ArrayLevelRangeTest"));
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
        AppSettings store;
        store.saveMonitorGainDb(-9.5);
        const ArrayLevelRange custom{-60, -30};
        {
            MainWindow window;
            window.show();
            auto *widget = window.findChild<ArrayLevelWidget *>();
            auto *access = window.findChild<DeveloperAccess *>();
            auto *action = window.findChild<QAction *>(QStringLiteral("arrayLevelRangeAction"));
            QVERIFY(widget && access && action);
            QVERIFY(!action->isVisible());
            emit access->unlockedChanged(true);
            QVERIFY(action->isVisible());
            QCoreApplication::processEvents();
            QVector<float> levels(48, -120);
            levels[22] = 0;
            widget->setLevels(levels);
            const QImage fullScale = render(*widget);
            const QPoint center = peakDot(fullScale);
            QVERIFY(widget->rect().contains(center));
            levels[22] = -30;
            widget->setLevels(levels);
            const QColor original = render(*widget).pixelColor(center);
            for (bool save : {false, true}) {
                action->trigger();
                auto *dialog = window.findChild<QDialog *>(QStringLiteral("arrayLevelRangeDialog"));
                QVERIFY(dialog && dialog->isVisible());
                auto *low = dialog->findChild<QSpinBox *>(QStringLiteral("arrayMinimumDbfs"));
                auto *high = dialog->findChild<QSpinBox *>(QStringLiteral("arrayMaximumDbfs"));
                QVERIFY(low && high);
                QCOMPARE(low->value(), -72);
                QCOMPARE(high->value(), 0);
                low->setValue(custom.minimumDbfs);
                high->setValue(custom.maximumDbfs);
                QCOMPARE(low->maximum(), custom.maximumDbfs - 1);
                QCOMPARE(high->minimum(), custom.minimumDbfs + 1);
                const QColor peak = render(*widget).pixelColor(center);
                QCOMPARE(peak, fullScale.pixelColor(center));
                QVERIFY(peak != original);
                QCOMPARE(store.arrayLevelRange(), ArrayLevelRange{});
                QTest::keyClick(save ? static_cast<QWidget *>(high) : dialog, save ? Qt::Key_Return : Qt::Key_Escape);
                QTRY_VERIFY(!window.findChild<QDialog *>(QStringLiteral("arrayLevelRangeDialog")));
                QCOMPARE(render(*widget).pixelColor(center), save ? peak : original);
            }
            QCOMPARE(store.noiseReduction().monitorGainDb, -9.5);
            emit access->unlockedChanged(false);
            QVERIFY(!action->isVisible());
        }
        MainWindow reopened;
        reopened.resize(1000, 670);
        reopened.show();
        QCoreApplication::processEvents();
        auto *widget = reopened.findChild<ArrayLevelWidget *>();
        QVector<float> levels(48, -120);
        levels[22] = 0;
        widget->setLevels(levels);
        const QImage peak = render(*widget);
        const QPoint restored = peakDot(peak);
        QVERIFY(widget->rect().contains(restored));
        levels[22] = custom.maximumDbfs;
        widget->setLevels(levels);
        QCOMPARE(render(*widget).pixelColor(restored), peak.pixelColor(restored));
        QCOMPARE(AppSettings().arrayLevelRange(), custom);
    }
};

QTEST_MAIN(ArrayLevelTest)
#include "test_arraylevelwidget.moc"
