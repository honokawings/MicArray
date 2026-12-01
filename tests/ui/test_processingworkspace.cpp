#include "app/appsettings.h"
#include "media/audioframedecoder.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/noisereductionpage.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/powerspectrumwidget.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSignalSpy>
#include <QSlider>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

using namespace MicArray;

class ProcessingWorkspaceTest : public QObject
{
    Q_OBJECT

private slots:
    void migratesLegacyModesAndChangesCoefficients()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        NoiseReductionSettings legacy;
        legacy.algorithm = NoiseReductionAlgorithm::AdaptiveWiener;
        legacy.monitorEnabled = false;
        settings.saveNoiseReduction(legacy);
        NoiseReductionPage workspace(&settings);
        QCOMPARE(workspace.currentSettings().mode, NoiseReductionMode::TwoPoint);
        QCOMPARE(workspace.currentSettings().algorithm, NoiseReductionAlgorithm::FixedParameterWiener);
        QCOMPARE(workspace.currentSettings().inputMode, NoiseReductionInputMode::Raw48SoftwareBeamforming);
        QVERIFY(workspace.currentSettings().reuseLocalizationVideoCalibration);
        QVERIFY(workspace.currentSettings().enabled);
        auto *pad = workspace.findChild<CoefficientPad *>();
        QVERIFY(pad);
        QTest::keyClick(pad, Qt::Key_Right);
        QTest::keyClick(pad, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(settings.noiseReduction().dualB1SuppressionCoefficient, 5.25);
        QCOMPARE(settings.noiseReduction().dualB2SuppressionCoefficient, 7.5);
        QTest::mouseClick(pad, Qt::LeftButton, {}, QPoint(pad->width() - 1, 1));
        QCOMPARE(workspace.currentSettings().dualB1SuppressionCoefficient, 100.0);
        QCOMPARE(workspace.currentSettings().dualB2SuppressionCoefficient, 100.0);
    }

    void developerControlsAndCameraShareOneView()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        NoiseReductionPage workspace(&settings);
        workspace.resize(1060, 680);
        workspace.show();
        auto *tabs = workspace.functionTabs();
        QVERIFY(tabs);
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("降噪处理"));
        QCOMPARE(workspace.findChildren<VideoPreviewWidget *>().size(), 1);
        QCOMPARE(workspace.findChildren<PowerSpectrumWidget *>().size(), 1);
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        QVERIFY(loc);
        tabs->setCurrentWidget(loc);
        auto *advanced = loc->findChild<QTabWidget *>(QStringLiteral("localizationDeveloperTabs"));
        auto *slider = loc->findChild<QSlider *>();
        QVERIFY(advanced && slider);
        QVERIFY(!advanced->isVisible());
        QVERIFY(slider->isVisible());
        slider->setValue(970);
        QCOMPARE(settings.liveLocalization().updateIntervalMs, 50);
        QCOMPARE(settings.liveLocalization().displayMode, QStringLiteral("heatmap"));
        workspace.setDeveloperMode(true);
        QVERIFY(advanced->isVisible());
        auto *camera = loc->findChild<QDoubleSpinBox *>(QStringLiteral("liveCameraCenterAzimuthSpin"));
        auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
        QVERIFY(camera && view);
        camera->setValue(15);
        const auto center = view->unprojectVideoPointForCurrentMode({0.5, 0.5});
        QVERIFY(qAbs(center.azimuthDegrees - 15) < 0.001);
        workspace.setDeveloperMode(false);
        QVERIFY(!advanced->isVisible());
    }

    void sourceSwitchClearsSpectrumAndRejectsPreviousFrames()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        NoiseReductionSettings initial;
        initial.monitorEnabled = false;
        settings.saveNoiseReduction(initial);
        NoiseReductionPage workspace(&settings);
        auto *spectrum = workspace.findChild<PowerSpectrumWidget *>();
        auto *monitor = workspace.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        auto *view = workspace.findChild<VideoPreviewWidget *>();
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        QVERIFY(spectrum && monitor && view && loc);
        QVERIFY(!workspace.canAcceptAudioFrame());
        monitor->setCurrentIndex(monitor->findData(static_cast<int>(NoiseSignalSource::FirstElement)));
        QCOMPARE(workspace.currentSettings().firstPlotSource, NoiseSignalSource::FirstElement);
        QSignalSpy localizationFrames(loc, &LiveLocalizationPage::audioFrameRequested);
        const QByteArray raw(AudioFrameDecoder::FramePayloadBytes, '\0');
        workspace.setActive(true);
        QVERIFY(workspace.canAcceptAudioFrame());
        QImage video(128, 72, QImage::Format_RGB32);
        video.fill(Qt::black);
        workspace.setVideoFrame(video, 1, 0);
        for (int i = 0; i < 12; ++i) {
            workspace.submitRawAudioFrame(raw, 1, i * 4167);
        }
        QCOMPARE(localizationFrames.size(), 12);
        QTRY_VERIFY_WITH_TIMEOUT(!spectrum->spectrum().isEmpty(), 10000);
        QCOMPARE(spectrum->sourceName(), noiseSignalSourceName(NoiseSignalSource::FirstElement));
        QTRY_COMPARE_WITH_TIMEOUT(workspace.pendingAudioFrames(), 0, 10000);
        for (int i = 0; i < 32; ++i) {
            workspace.submitRawAudioFrame(raw, 2, i * 4167);
        }
        QVERIFY(!workspace.canAcceptAudioFrame());
        workspace.setActive(false);
        workspace.setActive(true);
        QTRY_COMPARE_WITH_TIMEOUT(workspace.pendingAudioFrames(), 0, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(workspace.canAcceptAudioFrame(), 10000);
        QVERIFY(spectrum->spectrum().isEmpty());
        QVERIFY(view->frame().isNull());
        QVERIFY(view->pixmap().isNull());
    }
};

QTEST_MAIN(ProcessingWorkspaceTest)
#include "test_processingworkspace.moc"
