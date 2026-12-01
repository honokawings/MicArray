#include "app/appsettings.h"
#include "media/audioframedecoder.h"
#include "media/bandpassfilter.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/noisereductionpage.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/powerspectrumwidget.h"
#include "ui/processingnodelistwidget.h"
#include "ui/uitheme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest>

using namespace MicArray;

class ProcessingWorkspaceTest : public QObject
{
    Q_OBJECT

private slots:
    void compactPanelsScrollVerticallyInBothThemes_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void compactPanelsScrollVerticallyInBothThemes()
    {
        QFETCH(bool, dark);
        const auto theme = dark ? UiTheme::Dark : UiTheme::Light;
        NoiseReductionPage workspace(nullptr);
        QFont uiFont = workspace.font();
        uiFont.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")});
        uiFont.setPointSizeF(10.5);
        workspace.setFont(uiFont);
        workspace.setPalette(paletteForUiTheme(theme));
        workspace.setStyleSheet(styleSheetForUiTheme(theme));
        workspace.resize(820, 520);
        workspace.setDeveloperMode(true);
        workspace.show();
        auto *tabs = workspace.functionTabs();
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        auto *advanced = workspace.findChild<QTabWidget *>(QStringLiteral("localizationDeveloperTabs"));
        auto *list = workspace.findChild<ProcessingNodeListWidget *>();
        QVERIFY(tabs && loc && advanced && list);
        for (int index : {1, 2}) {
            tabs->setCurrentIndex(index);
            for (int inner = 0; inner < (index == 2 ? advanced->count() : list->count()); ++inner) {
                if (index == 2) {
                    advanced->setCurrentIndex(inner);
                } else {
                    list->setCurrentRow(inner);
                }
                auto *panel = qobject_cast<QScrollArea *>(index == 2 ? advanced->currentWidget() : tabs->currentWidget());
                QVERIFY(panel);
                QCoreApplication::processEvents();
                QVERIFY2(panel->horizontalScrollBar()->maximum() == 0,
                         qPrintable(QStringLiteral("tab %1/%2 overflows horizontally by %3 px")
                                    .arg(index).arg(inner).arg(panel->horizontalScrollBar()->maximum())));
                if (index == 1 && inner == 3) {
                    QVERIFY(panel->verticalScrollBar()->maximum() > 0);
                }
            }
        }
        QCOMPARE(workspace.size(), QSize(820, 520));
    }

    void sharedPreviewKeepsTheLatestSourceMessage()
    {
        NoiseReductionPage workspace(nullptr);
        auto *view = workspace.findChild<VideoPreviewWidget *>();
        QVERIFY(view);
        workspace.setEmptyVideoText(QStringLiteral("请选择录制文件"));
        QCOMPARE(view->text(), QStringLiteral("请选择录制文件"));
        QImage frame(64, 36, QImage::Format_RGB32);
        frame.fill(Qt::darkBlue);
        workspace.setVideoFrame(frame, 0, 0);
        workspace.setEmptyVideoText(QStringLiteral("等待设备画面"));
        QVERIFY(!view->pixmap().isNull());
        QCOMPARE(view->frame(), frame);
        workspace.setVideoFrame({}, 0, 0);
        QCOMPARE(view->text(), QStringLiteral("等待设备画面"));
    }

    void markerSelectionKeepsDirectionAndDragPreservesGrabOffset()
    {
        NoiseReductionVideoWidget view;
        view.resize(640, 480);
        view.setFrame(QImage(640, 360, QImage::Format_RGB32));
        view.setDirectionTargets({0, 0}, {-30, 0}, {30, 0});
        view.show();
        QSignalSpy selected(&view, &NoiseReductionVideoWidget::directionDragStarted);
        QSignalSpy finished(&view, &NoiseReductionVideoWidget::directionDragFinished);
        QSignalSpy clicked(&view, &NoiseReductionVideoWidget::videoPointClicked);
        const QPoint center = view.videoRect().center().toPoint();
        const QPoint press = center - QPoint(8, 5);
        QTest::mouseClick(&view, Qt::LeftButton, {}, press);
        QCOMPARE(selected.count(), 1);
        QCOMPARE(finished.count(), 0);
        QCOMPARE(clicked.count(), 0);
        const QPoint movement(40, -20);
        QTest::mousePress(&view, Qt::LeftButton, {}, press);
        QTest::mouseMove(&view, press + movement);
        QTest::mouseRelease(&view, Qt::LeftButton, {}, press + movement);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.takeFirst().at(1).toPointF(),
                 *view.normalizedVideoPoint(center + movement));
        QTest::keyClick(&view, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.takeFirst().at(1).toPointF(),
                 *view.normalizedVideoPoint(center + QPoint(12, 0)));
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(center.x(), 10));
        QCOMPARE(clicked.count(), 0);
        view.setDirectionTargets({175, 0}, {-30, 0}, {30, 0});
        QTest::keyClick(&view, Qt::Key_Home);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.takeFirst().at(1).toPointF(), QPointF(0.5, 0.5));
    }

    void calibrationClicksFollowVisibleTabAndClearEndsCapture()
    {
        NoiseReductionPage workspace(nullptr);
        workspace.resize(960, 620);
        workspace.setDeveloperMode(true);
        workspace.show();
        auto *tabs = workspace.functionTabs();
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
        auto *advanced = workspace.findChild<QTabWidget *>(QStringLiteral("localizationDeveloperTabs"));
        auto *start = workspace.findChild<QPushButton *>(QStringLiteral("startFourPointCalibrationButton"));
        auto *clear = workspace.findChild<QPushButton *>(QStringLiteral("clearVideoCalibrationButton"));
        QVERIFY(loc && view && advanced && start && clear);
        tabs->setCurrentWidget(loc);
        advanced->setCurrentIndex(1);
        QVERIFY(!start->isEnabled());
        workspace.setActive(true);
        QVERIFY(!start->isEnabled());
        workspace.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        QVERIFY(start->isEnabled());
        start->click();
        QSignalSpy capture(loc, &LiveLocalizationPage::calibrationSampleRequested);
        QSignalSpy direction(view, &NoiseReductionVideoWidget::videoPointClicked);
        const QPoint freePoint = view->videoRect().center().toPoint() - QPoint(40, 40);
        QTest::mouseClick(view, Qt::LeftButton, {}, freePoint);
        QCOMPARE(capture.count(), 1);
        tabs->setCurrentIndex(1);
        QTest::mouseClick(view, Qt::LeftButton, {}, freePoint);
        QCOMPARE(capture.count(), 1);
        QCOMPARE(direction.count(), 1);
        tabs->setCurrentWidget(loc);
        QTest::mouseClick(view, Qt::LeftButton, {}, freePoint);
        QCOMPARE(capture.count(), 2);
        advanced->setCurrentIndex(0);
        QTest::mouseClick(view, Qt::LeftButton, {}, freePoint + QPoint(40, 0));
        QCOMPARE(capture.count(), 2);
        QCOMPARE(direction.count(), 1);
        advanced->setCurrentIndex(1);
        clear->click();
        QVERIFY(start->isEnabled());
        QTest::mouseClick(view, Qt::LeftButton, {}, freePoint + QPoint(90, 0));
        QCOMPARE(capture.count(), 2);
        QCOMPARE(direction.count(), 1);
        start->click();
        QSignalSpy position(view, &LiveLocalizationView::calibrationPointClicked);
        QTest::keyClick(view, Qt::Key_Right, Qt::ShiftModifier);
        QTest::keyClick(view, Qt::Key_Return);
        QCOMPARE(position.count(), 1);
        QVERIFY(position.takeFirst().at(0).toPointF().x() > 0.5);
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(start->isEnabled());
        start->click();
        workspace.setActive(false);
        QVERIFY(!start->isEnabled());
    }

    void cameraEditsPreserveOtherAxesAndCanBeRevertedAfterFocusLeaves()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        LiveLocalizationSettings saved;
        saved.camera.centerAzimuthDegrees = 12.25;
        saved.camera.rollDegrees = 1.2345;
        settings.saveLiveLocalization(saved);
        NoiseReductionPage workspace(&settings);
        auto *camera = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("liveCameraCenterAzimuthSpin"));
        auto *restore = workspace.findChild<QPushButton *>(QStringLiteral("restoreCameraAdjustmentsButton"));
        QVERIFY(camera && restore);
        QVERIFY(!restore->isEnabled());
        camera->setValue(32.5);
        QTest::keyClick(camera, Qt::Key_Return);
        auto adjusted = settings.liveLocalization().camera;
        QCOMPARE(adjusted.centerAzimuthDegrees, 32.5);
        QCOMPARE(adjusted.rollDegrees, saved.camera.rollDegrees);
        QVERIFY(restore->isEnabled());
        restore->click();
        QCOMPARE(settings.liveLocalization().camera, saved.camera);
        QVERIFY(!restore->isEnabled());
    }

    void directionEditsAreLimitedToNoiseTab()
    {
        NoiseReductionPage workspace(nullptr);
        workspace.resize(820, 520);
        workspace.show();
        workspace.setActive(true);
        workspace.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
        auto *tabs = workspace.functionTabs();
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        auto *slider = loc->findChild<QSlider *>();
        QLabel *speed = nullptr;
        for (auto *label : loc->findChildren<QLabel *>()) {
            if (label->buddy() == slider) {
                speed = label;
            }
        }
        QVERIFY(view && tabs && speed && slider);
        const auto original = workspace.currentSettings().enhancedA;
        QSignalSpy configured(&workspace, &NoiseReductionPage::configureWorkerRequested);
        const QPoint center = view->videoRect().center().toPoint();
        QTest::mousePress(view, Qt::LeftButton, {}, center);
        QTest::mouseMove(view, center + QPoint(48, 10));
        QVERIFY(!configured.isEmpty());
        QVERIFY(configured.last().at(0).value<NoiseReductionSettings>().enhancedA != original);
        tabs->setCurrentWidget(loc);
        QCOMPARE(configured.last().at(0).value<NoiseReductionSettings>().enhancedA, original);
        QTest::mouseRelease(view, Qt::LeftButton, {}, center + QPoint(48, 10));
        const int labelBottom = speed->mapTo(loc, QPoint(0, speed->height())).y();
        const int sliderTop = slider->mapTo(loc, QPoint()).y();
        QVERIFY(speed->mapTo(loc, QPoint()).y() < 35);
        QVERIFY(sliderTop >= labelBottom && sliderTop - labelBottom <= 12);
        const auto count = configured.count();
        workspace.setDeveloperMode(true);
        for (int tab : {0, 2}) {
            tabs->setCurrentIndex(tab);
            QVERIFY(!view->markersVisible());
            QTest::mouseClick(view, Qt::LeftButton, {}, center + QPoint(50, 38));
            QTest::keyClick(view, Qt::Key_Right);
        }
        QCOMPARE(configured.count(), count);
        QCOMPARE(workspace.currentSettings().enhancedA, original);
        tabs->setCurrentIndex(1);
        QVERIFY(view->markersVisible());
        QTest::mouseClick(view, Qt::LeftButton, {}, center + QPoint(50, 38));
        QVERIFY(workspace.currentSettings().enhancedA != original);
    }

    void developerCutoffsAndNodeOrderMatchProcessing()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        NoiseReductionSettings legacy;
        legacy.bandPass = {true, BandPassPreset::Music, 30000, 48000};
        legacy.logMmse.fftSize = 256;
        legacy.logMmse.overlapRatio = 0.9999;
        settings.saveNoiseReduction(legacy);
        NoiseReductionPage workspace(&settings);
        auto *preset = workspace.findChild<QComboBox *>(QStringLiteral("noiseReductionBandPassPresetCombo"));
        auto *low = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("noiseReductionBandPassLowSpin"));
        auto *high = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("noiseReductionBandPassHighSpin"));
        auto *list = workspace.findChild<ProcessingNodeListWidget *>();
        auto *up = workspace.findChild<QPushButton *>(QStringLiteral("moveProcessingNodeUpButton"));
        auto *down = workspace.findChild<QPushButton *>(QStringLiteral("moveProcessingNodeDownButton"));
        QVERIFY(preset && low && high && list && up && down);
        const double maxHz = BandPassFilter::maximumCutoffHz(AudioFrameDecoder::DefaultSampleRate);
        QCOMPARE(workspace.currentSettings().bandPass.lowCutoffHz, maxHz - 1);
        QCOMPARE(workspace.currentSettings().bandPass.highCutoffHz, maxHz);
        QCOMPARE(workspace.currentSettings().bandPass.preset, BandPassPreset::Custom);
        QCOMPARE(workspace.currentSettings().logMmse.overlapRatio, 0.875);
        preset->setCurrentIndex(preset->findData(static_cast<int>(BandPassPreset::Voice)));
        QCOMPARE(low->value(), 100.0);
        QCOMPARE(high->value(), 8000.0);
        low->setValue(10000);
        QCOMPARE(low->value(), 7999.0);
        QCOMPARE(high->minimum(), 8000.0);
        QCOMPARE(settings.noiseReduction().bandPass.preset, BandPassPreset::Custom);
        QWheelEvent wheel(QPointF(), QPointF(), {}, QPoint(0, -120), {}, {}, Qt::ScrollUpdate, false);
        QApplication::sendEvent(low, &wheel);
        QCOMPARE(low->value(), 7999.0);
        preset->setCurrentIndex(preset->findData(static_cast<int>(BandPassPreset::Music)));
        QCOMPARE(low->value(), 40.0);
        QCOMPARE(high->value(), 16000.0);
        QCOMPARE(high->minimum(), 41.0);
        const auto originalOrder = list->postProcessingOrder();
        workspace.setDeveloperMode(true);
        workspace.show();
        auto *selector = workspace.findChild<QComboBox *>(QStringLiteral("processingNodeSelector"));
        auto *order = workspace.findChild<QPushButton *>(QStringLiteral("editProcessingOrderButton"));
        QVERIFY(selector && order);
        QCOMPARE(selector->model(), list->model());
        QVERIFY(!list->isVisible());
        QTest::mouseClick(order, Qt::LeftButton);
        QVERIFY(list->isVisible() && up->isVisible() && down->isVisible());
        QCOMPARE(list->dragDropMode(), QAbstractItemView::InternalMove);
        list->setCurrentRow(0);
        QVERIFY(!up->isEnabled() && !down->isEnabled());
        list->setCurrentRow(1);
        QVERIFY(!up->isEnabled() && down->isEnabled());
        down->click();
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(selector->currentIndex(), 2);
        QCOMPARE(selector->currentData().toInt(), static_cast<int>(originalOrder.first()));
        QCOMPARE(settings.noiseReduction().postProcessingOrder.at(1), originalOrder.first());
        up->click();
        QCOMPARE(settings.noiseReduction().postProcessingOrder, originalOrder);
        QTest::mouseClick(order, Qt::LeftButton);
        QVERIFY(!list->isVisible() && selector->isVisible());
        QCOMPARE(selector->currentIndex(), 1);
    }

    void developerStagesUseTheEditedValuesAndRespectBypass()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("settings.ini")));
        NoiseReductionPage workspace(&settings);
        workspace.resize(960, 640);
        workspace.setDeveloperMode(true);
        workspace.show();
        auto *list = workspace.findChild<ProcessingNodeListWidget *>();
        auto *log = workspace.findChild<QCheckBox *>(QStringLiteral("noiseReductionLogMmseEnabledCheck"));
        auto *fft = workspace.findChild<QComboBox *>(QStringLiteral("noiseReductionLogMmseFftSizeCombo"));
        auto *overlap = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("noiseReductionLogMmseOverlapSpin"));
        auto *snr = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("noiseReductionLogMmsePriorSnrSpin"));
        auto *agc = workspace.findChild<QCheckBox *>(QStringLiteral("noiseReductionAgcEnabledCheck"));
        auto *target = workspace.findChild<QDoubleSpinBox *>(QStringLiteral("noiseReductionAgcTargetSpin"));
        QVERIFY(list && log && fft && overlap && snr && agc && target);
        list->setCurrentRow(2);
        QVERIFY(log->isVisible() && !agc->isVisible());
        QTest::keyClick(log, Qt::Key_Space);
        fft->setCurrentIndex(fft->findData(1024));
        overlap->setValue(0.75);
        snr->setValue(snr->maximum());
        QVERIFY(snr->maximum() < 1.0);
        auto saved = settings.noiseReduction();
        QVERIFY(saved.logMmse.enabled);
        QCOMPARE(saved.logMmse.fftSize, 1024);
        QCOMPARE(saved.logMmse.overlapRatio, 0.75);
        QCOMPARE(saved.logMmse.priorSnrSmoothing, snr->value());
        list->setCurrentRow(3);
        QVERIFY(agc->isVisible() && !log->isVisible());
        QTest::keyClick(agc, Qt::Key_Space);
        target->setValue(-24.5);
        saved = settings.noiseReduction();
        QVERIFY(saved.automaticGainControl.enabled);
        QCOMPARE(saved.automaticGainControl.targetLevelDbfs, -24.5);
        QTest::keyClick(agc, Qt::Key_Space);
        QVERIFY(!settings.noiseReduction().automaticGainControl.enabled);
        workspace.setDeveloperMode(false);
        QCOMPARE(workspace.functionTabs()->currentIndex(), 1);
        QVERIFY(!agc->isVisible());
    }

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

    void suppressionNodeSharesTheOperatorEditorAcrossPermissionChanges()
    {
        QTemporaryDir temp;
        const QString ini = temp.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(ini);
        NoiseReductionPage workspace(&settings);
        workspace.resize(960, 640);
        workspace.show();
        const auto pads = workspace.findChildren<CoefficientPad *>();
        QCOMPARE(pads.size(), 1);
        auto *pad = pads.first();
        auto *tabs = workspace.functionTabs();
        auto *list = workspace.findChild<ProcessingNodeListWidget *>();
        auto *readout = workspace.findChild<QLabel *>(QStringLiteral("noiseReductionCoefficientValues"));
        auto *selector = workspace.findChild<QComboBox *>(QStringLiteral("processingNodeSelector"));
        auto *order = workspace.findChild<QPushButton *>(QStringLiteral("editProcessingOrderButton"));
        auto *marker = workspace.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
        auto *video = workspace.findChild<NoiseReductionVideoWidget *>();
        QVERIFY(list && readout && marker && video && selector && order);
        QCOMPARE(tabs->count(), 3);
        QWidget *noise = tabs->currentWidget();
        QVERIFY(noise->isAncestorOf(list) && noise->isAncestorOf(pad));
        QVERIFY(pad->isVisible() && readout->isVisible() && marker->isVisible());
        QVERIFY(!list->isVisible() && !selector->isVisible() && !order->isVisible());
        marker->setCurrentIndex(marker->findData(static_cast<int>(NoiseDirectionSelection::SuppressionB2)));
        QTest::keyClick(pad, Qt::Key_Right);
        workspace.setDeveloperMode(true);
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(tabs->currentWidget(), noise);
        QVERIFY(selector->isVisible() && !list->isVisible() && pad->isVisible() && readout->isVisible());
        QCOMPARE(list->nodeIdAtRow(list->currentRow()), ProcessingNodeListWidget::SuppressionNodeId);
        selector->setFocus();
        QTest::keyClick(selector, Qt::Key_Down);
        QVERIFY(!pad->isVisible() && !readout->isVisible());
        QVERIFY(marker->isVisible() && video->markersVisible());
        QTest::keyClick(selector, Qt::Key_Up);
        QVERIFY(pad->isVisible() && readout->isVisible());
        QTest::keyClick(pad, Qt::Key_Up);
        QCOMPARE(readout->text(), QStringLiteral("B1  5.25     B2  5.25"));
        QTest::mouseClick(order, Qt::LeftButton);
        QVERIFY(list->isVisible());
        list->setCurrentRow(2);
        workspace.setDeveloperMode(false);
        QCOMPARE(tabs->currentWidget(), noise);
        QVERIFY(!list->isVisible() && pad->isVisible() && readout->isVisible());
        QVERIFY(marker->isVisible() && video->markersVisible());
        QCOMPARE(marker->currentData().toInt(), static_cast<int>(NoiseDirectionSelection::SuppressionB2));
        QCOMPARE(pad->coefficients(), QPointF(5.25, 5.25));
        QTest::keyClick(pad, Qt::Key_Down);
        workspace.setDeveloperMode(true);
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(selector->currentIndex(), 2);
        QVERIFY(!order->isChecked() && !list->isVisible() && !pad->isVisible());
        list->setCurrentRow(0);
        QCOMPARE(readout->text(), QStringLiteral("B1  5.25     B2  5.00"));
        const auto saved = AppSettings(ini).noiseReduction();
        QCOMPARE(saved.dualB1SuppressionCoefficient, 5.25);
        QCOMPARE(saved.dualB2SuppressionCoefficient, 5.0);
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
        slider->setValue(slider->maximum());
        QCOMPARE(settings.liveLocalization().updateIntervalMs, 40);
        QCOMPARE(settings.liveLocalization().heatmapGridColumns, 32);
        QCOMPARE(settings.liveLocalization().windowSamples, 512);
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

    void localizationSpeedAppliesOneCoherentProfileAndRestoresCustomSettings()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("speed.ini")));
        LiveLocalizationSettings custom;
        custom.updateIntervalMs = 115;
        custom.heatmapGridColumns = 84;
        custom.heatmapGridRows = 51;
        custom.locatorId = QStringLiteral("obsolete-locator");
        settings.saveLiveLocalization(custom);
        LiveLocalizationView view;
        LiveLocalizationPage page(&settings, &view);
        auto *speed = page.findChild<QSlider *>(QStringLiteral("localizationSpeedSlider"));
        auto *name = page.findChild<QLabel *>(QStringLiteral("localizationSpeedName"));
        auto *gridWidth = page.findChild<QSpinBox *>(QStringLiteral("liveHeatmapGridColumnsSpin"));
        QVERIFY(speed && name && gridWidth);
        QVERIFY(!page.findChild<QComboBox *>(QStringLiteral("liveLocalizationLocatorCombo")));
        QCOMPARE(name->text(), QStringLiteral("自定义"));
        QCOMPARE(gridWidth->value(), 84);
        page.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        QSignalSpy configure(&page, &LiveLocalizationPage::configureWorkerRequested);
        QSignalSpy grids(&page, &LiveLocalizationPage::spatialGridRequested);
        int previousInterval = 1001;
        int previousArea = 640 * 360;
        int previousWindow = 8192;
        for (int level = speed->minimum(); level <= speed->maximum(); ++level) {
            speed->setValue(level);
            QCOMPARE(configure.count(), 1);
            QCOMPARE(grids.count(), 1);
            const auto actual = configure.takeFirst().at(0).value<LiveLocalizationSettings>();
            const auto grid = grids.takeFirst().at(0).value<SpatialResponseGrid>();
            QCOMPARE(actual.locatorId, LiveLocalizationSettings{}.locatorId);
            QCOMPARE(grid.columns, actual.heatmapGridColumns);
            QCOMPARE(grid.rows, actual.heatmapGridRows);
            QCOMPARE(grid.columns * grid.rows, grid.directions.size());
            QVERIFY(actual.updateIntervalMs < previousInterval);
            QVERIFY(grid.directions.size() < previousArea);
            QVERIFY(actual.windowSamples <= previousWindow);
            QCOMPARE(settings.liveLocalization().updateIntervalMs, actual.updateIntervalMs);
            QVERIFY(name->text() != QStringLiteral("自定义"));
            previousInterval = actual.updateIntervalMs;
            previousArea = grid.columns * grid.rows;
            previousWindow = actual.windowSamples;
        }
        auto *details = page.findChild<QLabel *>(QStringLiteral("localizationSpeedDetails"));
        QVERIFY(details);
        page.setActive(true);
        const QByteArray audio(AudioFrameDecoder::FramePayloadBytes, 0);
        for (int frame = 0; frame < 3; ++frame) {
            page.submitAdjustedAudioFrame(audio, 0, frame * 4167);
        }
        QTRY_VERIFY_WITH_TIMEOUT(details->text().contains(QStringLiteral("计算")), 3000);
        QVERIFY(details->text().contains(QStringLiteral("32 × 18")));
        page.setActive(false);
        QVERIFY(details->text().contains(QStringLiteral("目标 40 ms")));
        gridWidth->setValue(85);
        QCOMPARE(name->text(), QStringLiteral("自定义"));
        QCOMPARE(settings.liveLocalization().heatmapGridColumns, 85);
        LiveLocalizationView secondView;
        LiveLocalizationPage reopened(&settings, &secondView);
        QCOMPARE(reopened.findChild<QLabel *>(QStringLiteral("localizationSpeedName"))->text(), QStringLiteral("自定义"));
        QCOMPARE(reopened.findChild<QSpinBox *>(QStringLiteral("liveHeatmapGridColumnsSpin"))->value(), 85);
    }

    void localizationSpeedSurfaceTracksTheNoisePageTheme()
    {
        const auto previousPalette = QApplication::palette();
        const auto previousStyle = qApp->styleSheet();
        const auto restoreTheme = qScopeGuard([&] {
            QApplication::setPalette(previousPalette);
            qApp->setStyleSheet(previousStyle);
        });
        NoiseReductionPage workspace(nullptr);
        workspace.resize(820, 520);
        workspace.show();
        auto *tabs = workspace.functionTabs();
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        auto *speed = workspace.findChild<QLabel *>(QStringLiteral("localizationSpeedName"));
        QVERIFY(loc && speed);
        for (auto theme : {UiTheme::Dark, UiTheme::Light}) {
            const auto palette = paletteForUiTheme(theme);
            QApplication::setPalette(palette);
            qApp->setStyleSheet(styleSheetForUiTheme(theme));
            tabs->setCurrentIndex(1);
            auto *noise = qobject_cast<QScrollArea *>(tabs->currentWidget());
            QVERIFY(noise);
            QApplication::processEvents();
            const QColor reference = noise->widget()->grab(QRect(2, 2, 1, 1)).toImage().pixelColor(0, 0);
            tabs->setCurrentWidget(loc);
            QApplication::processEvents();
            auto *panel = speed->parentWidget();
            const QPoint corner = panel->mapTo(loc, QPoint(0, panel->height() - 1));
            QCOMPARE(loc->grab(QRect(corner, QSize(1, 1))).toImage().pixelColor(0, 0), reference);
            QCOMPARE(speed->palette().color(speed->foregroundRole()), palette.color(QPalette::WindowText));
        }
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
        workspace.setMonitorPaused(true);
        for (auto source : {NoiseSignalSource::EnhancedA, NoiseSignalSource::SuppressionB1,
                            NoiseSignalSource::SuppressionB2, NoiseSignalSource::Denoised}) {
            monitor->setCurrentIndex(monitor->findData(static_cast<int>(source)));
            QVERIFY(spectrum->spectrum().isEmpty());
            QTRY_COMPARE_WITH_TIMEOUT(spectrum->sourceName(), noiseSignalSourceName(source), 1000);
            QVERIFY(!spectrum->spectrum().isEmpty());
        }
        workspace.setMonitorPaused(false);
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
