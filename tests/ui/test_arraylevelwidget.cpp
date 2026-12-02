#include "ui/arraylevelwidget.h"
#include "ui/uitheme.h"

#include <QImage>
#include <QSignalSpy>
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
};

QTEST_MAIN(ArrayLevelTest)
#include "test_arraylevelwidget.moc"
