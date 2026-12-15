#include "analysis/directionprojection.h"
#include "app/appsettings.h"
#include "media/audioframedecoder.h"
#include "media/externalreferenceinput.h"
#include "ui/arraylevelwidget.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/noisereductionpage.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/powerspectrumwidget.h"
#include "ui/uitheme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHash>
#include <QLabel>
#include <QLayout>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStyleOptionSlider>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtEndian>
#include <QtMath>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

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
        auto *voice = workspace.findChild<QSlider *>(QStringLiteral("vowelRecoverySlider"));
        auto *enabled = workspace.findChild<QCheckBox *>(QStringLiteral("liveLocalizationEnabledCheck"));
        auto *speed = workspace.findChild<QLabel *>(QStringLiteral("localizationGridValue"));
        QVERIFY(tabs && loc && advanced && voice && enabled && speed);
        for (int index : {1, 2}) {
            tabs->setCurrentIndex(index);
            for (int inner = 0; inner < (index == 2 ? advanced->count() : 1); ++inner) {
                if (index == 2) {
                    advanced->setCurrentIndex(inner);
                }
                auto *panel = qobject_cast<QScrollArea *>(index == 2 ? advanced->currentWidget() : tabs->currentWidget());
                QVERIFY(panel);
                QCoreApplication::processEvents();
                if (index == 2) {
                    const QRect switchRect(enabled->mapTo(loc, QPoint()), enabled->size());
                    const QRect speedRect(speed->mapTo(loc, QPoint()), speed->size());
                    QVERIFY(loc->rect().contains(switchRect) && loc->rect().contains(speedRect));
                    QVERIFY(!switchRect.intersects(speedRect));
                }
                QVERIFY2(panel->horizontalScrollBar()->maximum() == 0,
                         qPrintable(QStringLiteral("tab %1/%2 overflows horizontally by %3 px")
                                    .arg(index).arg(inner).arg(panel->horizontalScrollBar()->maximum())));
                if (index == 1) {
                    QVERIFY(voice->isVisible());
                    panel->ensureWidgetVisible(voice, 0, 0);
                    const QRect area(voice->mapTo(panel->viewport(), QPoint()), voice->size());
                    QVERIFY(panel->viewport()->rect().contains(area));
                }
            }
        }
        QCOMPARE(workspace.size(), QSize(820, 520));
        tabs->setFixedHeight(tabs->minimumHeight());
        for (int index = 0; index < advanced->count(); ++index) {
            advanced->setCurrentIndex(index);
            auto *panel = qobject_cast<QScrollArea *>(advanced->currentWidget());
            auto *last = index == 0
                ? static_cast<QWidget *>(loc->findChild<QDoubleSpinBox *>(QStringLiteral("liveLocalizationNeuralPeakEnhancementStrengthSpin")))
                : static_cast<QWidget *>(loc->findChild<QPushButton *>(QStringLiteral("importVideoCalibrationButton")));
            QVERIFY(last && panel);
            QCoreApplication::processEvents();
            QVERIFY(panel->widget()->isAncestorOf(enabled));
            const QPoint center = last->mapTo(panel->widget(), last->rect().center());
            panel->ensureVisible(center.x(), center.y(), 0, last->height() / 2 + 1);
            QVERIFY(panel->viewport()->rect().contains(QRect(last->mapTo(panel->viewport(), QPoint()), last->size())));
            panel->ensureWidgetVisible(enabled, 0, 0);
            QVERIFY(panel->viewport()->rect().contains(QRect(enabled->mapTo(panel->viewport(), QPoint()), enabled->size())));
        }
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

    void videoShowsProjectedBeamOutlines_data()
    {
        QTest::addColumn<bool>("pinhole");
        QTest::newRow("calibrated") << true;
        QTest::newRow("angular") << false;
    }

    void videoShowsProjectedBeamOutlines()
    {
        QFETCH(bool, pinhole);
        NoiseReductionVideoWidget view;
        view.resize(720, 540);
        QImage frame(640, 360, QImage::Format_RGB32);
        frame.fill(Qt::black);
        view.setFrame(frame);
        view.setProjectionMode(pinhole ? NoiseDirectionProjectionMode::CalibratedPinhole
                                      : NoiseDirectionProjectionMode::AngularWideAngle);
        CameraViewSettings camera;
        view.setCameraView(camera);
        view.setDirectionTargets({0, 0}, {-36, 0}, {36, 0});
        const auto render = [&view] {
            QImage image(view.size(), QImage::Format_RGB32);
            view.render(&image);
            return image;
        };
        const auto pixel = [&](double azimuth, double elevation) {
            const SoundSourceDirection direction{azimuth, elevation};
            const auto p = pinhole ? projectDirection(direction, camera) : projectDirectionAngular(direction, camera);
            const QRectF rect = view.videoRect();
            return QPointF(rect.left() + p.normalizedPoint.x() * rect.width(),
                           rect.top() + p.normalizedPoint.y() * rect.height()).toPoint();
        };
        const auto traceNear = [](const QImage &image, QPoint p, QColor expected) {
            const QRect area = QRect(p - QPoint(5, 5), QSize(11, 11)).intersected(image.rect());
            for (int y = area.top(); y <= area.bottom(); ++y) {
                for (int x = area.left(); x <= area.right(); ++x) {
                    const QColor color = image.pixelColor(x, y);
                    if (qAbs(color.red() - expected.red()) < 38 && qAbs(color.green() - expected.green()) < 38
                        && qAbs(color.blue() - expected.blue()) < 38) {
                        return true;
                    }
                }
            }
            return false;
        };
        const QColor green(70, 225, 125), orange(255, 165, 55), magenta(225, 75, 205);
        const auto initial = render();
        // At ±36° steering the inner horizontal half-power crossing is at ±23.36°.
        QVERIFY(traceNear(initial, pixel(11.02, 0), green));
        QVERIFY(traceNear(initial, pixel(0, -14.85), green));
        QVERIFY(traceNear(initial, pixel(-23.36, 0), orange));
        QVERIFY(traceNear(initial, pixel(23.36, 0), magenta));
        QVERIFY(!traceNear(initial, pixel(6, 0), green));

        QSignalSpy picked(&view, &NoiseReductionVideoWidget::videoPointClicked);
        QSignalSpy grabbed(&view, &NoiseReductionVideoWidget::directionDragStarted);
        QTest::mouseClick(&view, Qt::LeftButton, {}, pixel(11.02, 0));
        QCOMPARE(picked.size(), 1);
        QCOMPARE(grabbed.size(), 0);

        view.setCurrentSelection(NoiseDirectionSelection::SuppressionB2);
        view.setB2MarkerVisible(false);
        const auto external = render();
        QVERIFY(!traceNear(external, pixel(36, 0), magenta));
        QVERIFY(!traceNear(external, pixel(23.36, 0), magenta));
        QVERIFY(traceNear(external, pixel(11.02, 0), green));
        QVERIFY(traceNear(external, pixel(-23.36, 0), orange));
        QTest::mouseClick(&view, Qt::LeftButton, {}, pixel(36, 0));
        QCOMPARE(picked.size(), 2);
        QVERIFY(grabbed.isEmpty());
        QSignalSpy finished(&view, &NoiseReductionVideoWidget::directionDragFinished);
        QTest::keyClick(&view, Qt::Key_Home);
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.takeFirst().first().value<NoiseDirectionSelection>(), NoiseDirectionSelection::EnhancedA);
        view.setB2MarkerVisible(true);
        QVERIFY(traceNear(render(), pixel(23.36, 0), magenta));

        camera.rollDegrees = 28;
        camera.horizontalFovDegrees = 75;
        view.setCameraView(camera);
        view.resize(840, 600);
        view.setDirectionTargets({0, 0}, {-36, 0}, {15, 0});
        const auto rotated = render();
        QVERIFY(traceNear(rotated, pixel(11.02, 0), green));
        QVERIFY(traceNear(rotated, pixel(0, -14.85), green));
        QVERIFY(traceNear(rotated, pixel(26.76, 0), magenta));
        // Scale the direction-cosine offset before applying camera roll and perspective.
        view.setBeamOutlineScalePercent(200);
        const auto expanded = render();
        QVERIFY(traceNear(expanded, pixel(22.48, 0), green));
        QVERIFY(!traceNear(expanded, pixel(11.02, 0), green));
        view.setBeamOutlineScalePercent(50);
        QVERIFY(traceNear(render(), pixel(5.49, 0), green));
        view.setBeamOutlineScalePercent(100);
        QVERIFY(traceNear(render(), pixel(11.02, 0), green));
        view.setCalibrationMode(true);
        QVERIFY(!traceNear(render(), pixel(11.02, 0), green));
        view.setCalibrationMode(false);
        view.setMarkersVisible(false);
        QVERIFY(!traceNear(render(), pixel(0, -14.85), green));

        camera.rollDegrees = 0;
        view.setCameraView(camera);
        view.setDirectionTargets({0, 29}, {-36, 0}, {36, 0});
        const auto plain = render();
        view.setMarkersVisible(true);
        const auto edge = render();
        const QRect letterbox(0, 0, view.width(), qFloor(view.videoRect().top()));
        QVERIFY(!letterbox.isEmpty());
        QCOMPARE(edge.copy(letterbox), plain.copy(letterbox));
        QVERIFY(traceNear(edge, pixel(0, 13.19), green));
        view.setDirectionTargets({0, 0}, {0, 0}, {0, 0});
        QVERIFY(traceNear(render(), pixel(11.02, 0), green));
        view.setCurrentSelection(NoiseDirectionSelection::SuppressionB1);
        QVERIFY(traceNear(render(), pixel(11.02, 0), orange));

        QImage narrowFrame(2, 360, QImage::Format_RGB32);
        narrowFrame.fill(Qt::black);
        view.setFrame(narrowFrame);
        view.setMarkersVisible(false);
        const auto narrowPlain = render();
        view.setMarkersVisible(true);
        const QRect sideBar(0, 0, qFloor(view.videoRect().left()), view.height());
        QCOMPARE(render().copy(sideBar), narrowPlain.copy(sideBar));
    }

    void compactSpectrumKeepsWaitingMessageClearOfGridLines()
    {
        PowerSpectrumWidget spectrum;
        spectrum.setFixedSize(166, 68);
        const auto render = [&] {
            QImage image(spectrum.size(), QImage::Format_RGB32);
            spectrum.render(&image);
            return image;
        };
        const auto empty = render();
        const QRect topTicks(6, 4, spectrum.width() - 12, 14);
        const QColor background = empty.pixelColor(6, 5);
        for (int y = topTicks.top(); y <= topTicks.bottom(); ++y) {
            for (int x = topTicks.left(); x <= topTicks.right(); ++x) {
                QCOMPARE(empty.pixelColor(x, y), background);
            }
        }
        spectrum.setSpectrum(QStringLiteral("B1"), {-60.0f, -30.0f, -12.0f}, 48000);
        QVERIFY(render().copy(topTicks) != empty.copy(topTicks));
        spectrum.clear();
        QCOMPARE(render(), empty);
    }

    void calibrationEdgeKeepsNumberAndPredictionInsideVideo()
    {
        LiveLocalizationView view;
        view.resize(480, 360);
        QImage frame(480, 240, QImage::Format_RGB32);
        frame.fill(QColor(38, 46, 53));
        view.setFrame(frame);
        view.show();
        const auto render = [&] {
            QImage image(view.size(), QImage::Format_RGB32);
            view.render(&image);
            return image;
        };
        const auto plain = render();
        VideoCalibrationSample sample;
        sample.normalizedVideoPoint = {1.0, 0.0};
        view.setCalibrationSamples({sample}, {{0.7, -0.3}});
        const auto marked = render();
        const auto video = view.videoRect();
        const QRect above(0, 0, view.width(), qFloor(video.top()));
        QCOMPARE(marked.copy(above), plain.copy(above));
        // At the top-right corner the number must appear below and to the left of the point.
        const QRect numberArea(qFloor(video.right()) - 48, qCeil(video.top()) + 7, 38, view.fontMetrics().height() + 8);
        QVERIFY(marked.copy(numberArea) != plain.copy(numberArea));
    }

    void liveSideDragPreviewsLatestPointAndRestoresOnCancel_data()
    {
        QTest::addColumn<bool>("developer");
        QTest::newRow("operator") << false;
        QTest::newRow("developer") << true;
    }

    void liveSideDragPreviewsLatestPointAndRestoresOnCancel()
    {
        QFETCH(bool, developer);
        NoiseReductionPage page(nullptr);
        page.setDeveloperMode(developer);
        auto *view = page.findChild<NoiseReductionVideoWidget *>();
        QVERIFY(view);
        QCOMPARE(page.currentSettings().spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
        const auto initial = page.currentSettings();
        QSignalSpy configured(&page, &NoiseReductionPage::configureWorkerRequested);
        for (auto side : {NoiseDirectionSelection::SuppressionB1, NoiseDirectionSelection::SuppressionB2}) {
            configured.clear();
            emit view->directionDragged(side, {.23, .67});
            emit view->directionDragged(side, {.71, .45});
            QTRY_VERIFY(!configured.isEmpty());
            const auto preview = configured.last().at(0).value<NoiseReductionSettings>();
            const auto direction = view->unprojectVideoPointForCurrentMode({.71, .45});
            const auto point = side == NoiseDirectionSelection::SuppressionB1 ? preview.suppressionB1 : preview.suppressionB2;
            QCOMPARE(point.azimuthDegrees, direction.azimuthDegrees);
            QCOMPARE(point.elevationDegrees, direction.elevationDegrees);
            QCOMPARE(preview.enhancedA, initial.enhancedA);
            QCOMPARE(page.currentSettings().suppressionB1, initial.suppressionB1);
            QCOMPARE(page.currentSettings().suppressionB2, initial.suppressionB2);
            emit view->directionDragged(side, {.25, .5});
            emit view->directionDragCanceled();
            QTest::qWait(90);
            const auto restored = configured.last().at(0).value<NoiseReductionSettings>();
            QCOMPARE(restored.suppressionB1, initial.suppressionB1);
            QCOMPARE(restored.suppressionB2, initial.suppressionB2);
        }
        emit view->directionDragged(NoiseDirectionSelection::SuppressionB1, {.7,.3});
        emit view->directionDragFinished(NoiseDirectionSelection::SuppressionB1, {.35,.54});
        const auto committed = page.currentSettings().suppressionB1;
        QTest::qWait(90);
        QCOMPARE(configured.last().at(0).value<NoiseReductionSettings>().suppressionB1, committed);
        QVERIFY(committed != initial.suppressionB1);
    }

    void interruptedMarkerDragRestoresSavedDirection()
    {
        NoiseReductionPage workspace(nullptr);
        workspace.resize(820, 520);
        workspace.show();
        workspace.activateWindow();
        QCoreApplication::processEvents();
        workspace.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
        auto *markerChoice = workspace.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
        QVERIFY(view && markerChoice);
        const auto original = workspace.currentSettings().enhancedA;
        QSignalSpy configured(&workspace, &NoiseReductionPage::configureWorkerRequested);
        QSignalSpy finished(view, &NoiseReductionVideoWidget::directionDragFinished);
        const QPoint center = view->videoRect().center().toPoint();
        QSignalSpy moved(view, &NoiseReductionVideoWidget::directionDragged);
        for (bool pressEscape : {true, false}) {
            moved.clear();
            configured.clear();
            view->setFocus();
            QTest::mousePress(view, Qt::LeftButton, {}, center);
            QTest::mouseMove(view, center + QPoint(48, 10));
            QVERIFY(!moved.isEmpty());
            QCOMPARE(moved.last().at(0).value<NoiseDirectionSelection>(), NoiseDirectionSelection::EnhancedA);
            // A is a visual preview until release. Moving it must not reset the speech filter.
            QVERIFY(configured.isEmpty());
            QCOMPARE(workspace.currentSettings().enhancedA, original);
            if (pressEscape) {
                QTest::keyClick(view, Qt::Key_Escape);
            } else {
                markerChoice->setFocus();
            }
            QTest::mouseRelease(view, Qt::LeftButton, {}, center + QPoint(48, 10));
            QVERIFY2(finished.isEmpty(), pressEscape ? "Escape committed the drag" : "Focus loss committed the drag");
            QVERIFY(!configured.isEmpty());
            QCOMPARE(configured.last().at(0).value<NoiseReductionSettings>().enhancedA, original);
            QCOMPARE(workspace.currentSettings().enhancedA, original);
        }
        // Closing while still dragging must not call back into a partially destroyed page.
        view->setFocus();
        QTest::mousePress(view, Qt::LeftButton, {}, center);
        QTest::mouseMove(view, center + QPoint(48, 10));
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
        QSignalSpy moved(view, &NoiseReductionVideoWidget::directionDragged);
        QSignalSpy canceled(view, &NoiseReductionVideoWidget::directionDragCanceled);
        QTest::mousePress(view, Qt::LeftButton, {}, center);
        QTest::mouseMove(view, center + QPoint(48, 10));
        QVERIFY(!moved.isEmpty());
        QVERIFY(configured.isEmpty());
        tabs->setCurrentWidget(loc);
        QCOMPARE(canceled.count(), 1);
        QVERIFY(!configured.isEmpty());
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

    void developerVoiceControlsAreLiveAndPersistAcrossPermissions()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("voice.ini"));
        AppSettings settings(path);
        {
            NoiseReductionPage page(&settings);
            page.resize(980, 720);
            page.show();
            auto *treble = page.findChild<QSlider *>(QStringLiteral("trebleSofteningSlider"));
            auto *vowels = page.findChild<QSlider *>(QStringLiteral("vowelRecoverySlider"));
            auto *buffer = page.findChild<QSpinBox *>(QStringLiteral("monitorBufferSpin"));
            QVERIFY(treble && vowels && buffer);
            QVERIFY(!buffer->isVisible());
            for (auto *slider : {treble, vowels}) {
                QVERIFY(!slider->isVisible());
                QCOMPARE(slider->orientation(), Qt::Horizontal);
                QCOMPARE(slider->minimum(), 0);
                QCOMPARE(slider->maximum(), 100);
                QCOMPARE(slider->value(), 100);
            }
            page.setDeveloperMode(true);
            QVERIFY(treble->isVisible() && vowels->isVisible() && buffer->isVisible());
            QSignalSpy configured(&page, &NoiseReductionPage::configureWorkerRequested);
            treble->setValue(0);
            QCOMPARE(page.currentSettings().trebleSofteningPercent, 0);
            QCOMPARE(page.currentSettings().vowelRecoveryPercent, 100);
            QCOMPARE(settings.noiseReduction().trebleSofteningPercent, 0);
            treble->setValue(43);
            vowels->setValue(71);
            QTRY_VERIFY(!configured.isEmpty());
            const auto applied = configured.last().at(0).value<NoiseReductionSettings>();
            QCOMPARE(applied.trebleSofteningPercent, 43);
            QCOMPARE(applied.vowelRecoveryPercent, 71);
            QCOMPARE(applied.spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
            QCOMPARE(settings.noiseReduction().trebleSofteningPercent, 43);
            QCOMPARE(settings.noiseReduction().vowelRecoveryPercent, 71);
            page.setDeveloperMode(false);
            QVERIFY(!treble->isVisible() && !vowels->isVisible() && !buffer->isVisible());
            QCOMPARE(page.currentSettings().trebleSofteningPercent, 43);
            QCOMPARE(page.currentSettings().vowelRecoveryPercent, 71);
        }
        AppSettings reopened(path);
        NoiseReductionPage restored(&reopened);
        restored.setDeveloperMode(true);
        auto *treble = restored.findChild<QSlider *>(QStringLiteral("trebleSofteningSlider"));
        auto *vowels = restored.findChild<QSlider *>(QStringLiteral("vowelRecoverySlider"));
        QVERIFY(treble && vowels);
        QCOMPARE(treble->value(), 43);
        QCOMPARE(vowels->value(), 71);
        QCOMPARE(restored.currentSettings().spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
    }

    void migratesLegacyModesAndChangesCoefficients()
    {
        QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path);
        NoiseReductionSettings legacy;
        legacy.algorithm = NoiseReductionAlgorithm::AdaptiveWiener;
        legacy.monitorEnabled = false;
        settings.saveNoiseReduction(legacy);
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(QStringLiteral("noiseReduction/dualB1SuppressionCoefficient"), 27.5);
            raw.setValue(QStringLiteral("noiseReduction/dualB2SuppressionCoefficient"), 3.75);
        }
        NoiseReductionPage workspace(&settings);
        QCOMPARE(workspace.currentSettings().spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
        QCOMPARE(workspace.currentSettings().mode, NoiseReductionMode::TwoPoint);
        QCOMPARE(workspace.currentSettings().algorithm, NoiseReductionAlgorithm::FixedParameterWiener);
        QCOMPARE(workspace.currentSettings().inputMode, NoiseReductionInputMode::Raw48SoftwareBeamforming);
        QVERIFY(workspace.currentSettings().reuseLocalizationVideoCalibration);
        QVERIFY(workspace.currentSettings().enabled);
        auto *pad = workspace.findChild<CoefficientPad *>();
        QVERIFY(pad);
        auto *b1 = pad->findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        auto *b2 = pad->findChild<QSlider *>(QStringLiteral("b2SuppressionSlider"));
        QVERIFY(b1 && b2);
        QCOMPARE(pad->coefficients(), QPointF(10.0, 3.75));
        QTest::keyClick(b1, Qt::Key_Home);
        QCOMPARE(settings.noiseReduction().dualB1SuppressionCoefficient, 0.0);
        QCOMPARE(settings.noiseReduction().dualB2SuppressionCoefficient, 3.75);
        QTest::keyClick(b2, Qt::Key_End);
        QCOMPARE(workspace.currentSettings().dualB1SuppressionCoefficient, 0.0);
        QCOMPARE(workspace.currentSettings().dualB2SuppressionCoefficient, 10.0);
        QTest::keyClick(b2, Qt::Key_Home);
        QCOMPARE(settings.noiseReduction().dualB2SuppressionCoefficient, 0.0);
        QTest::keyClick(b1, Qt::Key_End);
        NoiseReductionPage reopened(&settings);
        auto *restored = reopened.findChild<CoefficientPad *>();
        QVERIFY(restored);
        QCOMPARE(restored->coefficients(), QPointF(10.0, 0.0));
    }

    void suppressionEditorAlignsWithTheMarkerAcrossSidebarSizes()
    {
        NoiseReductionPage workspace(nullptr);
        workspace.resize(1280, 600);
        workspace.show();
        auto *columns = workspace.findChild<QSplitter *>(QStringLiteral("workspaceColumns"));
        auto *pad = workspace.findChild<CoefficientPad *>();
        auto *marker = workspace.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
        auto *external = workspace.findChild<QCheckBox *>(QStringLiteral("externalReferenceEnabled"));
        auto *treble = workspace.findChild<QSlider *>(QStringLiteral("trebleSofteningSlider"));
        auto *vowels = workspace.findChild<QSlider *>(QStringLiteral("vowelRecoverySlider"));
        auto *outline = workspace.findChild<QSlider *>(QStringLiteral("beamOutlineScaleSlider"));
        auto *outlineValue = workspace.findChild<QLabel *>(QStringLiteral("beamOutlineScaleValue"));
        auto *input = workspace.findChild<QComboBox *>(QStringLiteral("externalReferenceDevice"));
        auto *gain = workspace.findChild<QSlider *>(QStringLiteral("externalReferenceGain"));
        auto *gainValue = workspace.findChild<QLabel *>(QStringLiteral("externalReferenceGainValue"));
        auto *panel = qobject_cast<QScrollArea *>(workspace.functionTabs()->widget(1));
        QVERIFY(columns && pad && marker && external && panel);
        QVERIFY(treble && vowels && outline && outlineValue && input && gain && gainValue);
        QWidget *content = panel->widget();
        const auto fieldRect = [content](const QWidget *field) {
            return QRect(field->mapTo(content, QPoint()), field->size());
        };
        const int sourceMargin = workspace.sourcePage()->layout()->contentsMargins().right();
        QVERIFY(external->accessibleName().contains(QStringLiteral("B3")));
        QHash<QWidget *, QLabel *> labels;
        QVERIFY(!workspace.findChild<QLabel *>(QStringLiteral("noiseReductionCoefficientValues")));
        for (auto *label : panel->findChildren<QLabel *>()) {
            QVERIFY(!label->text().contains(QStringLiteral("点击视频放置标记")));
            if (label->buddy()) {
                labels.insert(label->buddy(), label);
            }
        }
        const QList<QWidget *> developerFields{outline, input, gain, treble, vowels};
        auto *b1 = pad->findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        auto *b2 = pad->findChild<QSlider *>(QStringLiteral("b2SuppressionSlider"));
        QVERIFY(labels.contains(marker) && labels.contains(external));
        QVERIFY(b1 && b2 && labels.contains(b1) && labels.contains(b2));
        for (auto *field : developerFields) {
            QVERIFY(labels.contains(field));
        }
        QVERIFY(!labels.value(input)->text().isEmpty());
        for (bool developer : {false, true}) {
            workspace.setDeveloperMode(developer);
            int previousWidth = 0;
            for (int width : {248, 440, 660}) {
                columns->setSizes({width, workspace.width() - width});
                QCoreApplication::processEvents();
                const QRect selector = fieldRect(marker);
                QCOMPARE(content->rect().right() - selector.right(), sourceMargin);
                QVERIFY(selector.width() > previousWidth);
                previousWidth = selector.width();
                const int labelLeft = fieldRect(labels.value(marker)).left();
                for (auto *slider : {b1, b2}) {
                    QVERIFY(slider->isVisible());
                    QCOMPARE(fieldRect(slider).left(), labelLeft);
                    QCOMPARE(fieldRect(slider).right(), selector.right());
                    QCOMPARE(fieldRect(labels.value(slider)).left(), labelLeft);
                    QVERIFY(fieldRect(labels.value(slider)).bottom() < fieldRect(slider).top());
                }
                QVERIFY(fieldRect(b1).bottom() < fieldRect(labels.value(b2)).top());
                QVERIFY(fieldRect(b2).bottom() < selector.top());
                const QPoint checkOrigin = external->mapTo(content, QPoint());
                QVERIFY(checkOrigin.y() > selector.bottom());
                QCOMPARE(checkOrigin.x(), selector.x());
                QCOMPARE(fieldRect(labels.value(external)).left(), labelLeft);
                for (auto *field : developerFields) {
                    QCOMPARE(field->isVisible(), developer);
                    QCOMPARE(labels.value(field)->isVisible(), developer);
                    if (developer) {
                        QCOMPARE(fieldRect(field).left(), selector.left());
                        QCOMPARE(fieldRect(labels.value(field)).left(), labelLeft);
                    }
                }
                if (developer) {
                    QVERIFY(!fieldRect(treble).intersects(fieldRect(vowels)));
                    QVERIFY(!fieldRect(gain).intersects(fieldRect(vowels)));
                    QCOMPARE(fieldRect(input).right(), selector.right());
                    QCOMPARE(fieldRect(gain).right(), fieldRect(outline).right());
                    QCOMPARE(fieldRect(outlineValue).right(), selector.right());
                    QCOMPARE(fieldRect(gainValue).right(), selector.right());
                }
                QCOMPARE(panel->horizontalScrollBar()->maximum(), 0);
            }
            panel->ensureWidgetVisible(external, 0, 0);
            const QRect checkRect(external->mapTo(panel->viewport(), QPoint()), external->size());
            QVERIFY(panel->viewport()->rect().contains(checkRect));
            const QRect markerRect(marker->mapTo(panel->viewport(), QPoint()), marker->size());
            QVERIFY(panel->viewport()->rect().contains(markerRect));
        }
        workspace.setDeveloperMode(false);
        QCoreApplication::processEvents();
        QVERIFY(pad->isVisible() && marker->isVisible());
        QCOMPARE(content->rect().right() - fieldRect(marker).right(), sourceMargin);
    }

    void suppressionSlidersHaveIndependentReadoutsAndResets()
    {
        CoefficientPad pad;
        auto *b1 = pad.findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        auto *b2 = pad.findChild<QSlider *>(QStringLiteral("b2SuppressionSlider"));
        auto *value1 = pad.findChild<QLabel *>(QStringLiteral("b1SuppressionValue"));
        auto *value2 = pad.findChild<QLabel *>(QStringLiteral("b2SuppressionValue"));
        QVERIFY(b1 && b2 && value1 && value2);
        for (auto *slider : {b1, b2}) {
            QCOMPARE(slider->orientation(), Qt::Horizontal);
            QCOMPARE(slider->minimum(), 0);
            QCOMPARE(slider->maximum(), 1000);
        }
        QSignalSpy changed(&pad, &CoefficientPad::coefficientsChanged);
        QSignalSpy finished(&pad, &CoefficientPad::editingFinished);
        pad.setCoefficients(2.25, 7.75);
        QCOMPARE(value1->text(), QStringLiteral("2.25"));
        QCOMPARE(value2->text(), QStringLiteral("7.75"));
        QWheelEvent wheel(QPointF(), QPointF(), {}, QPoint(0, -120), {}, {}, Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(b2, &wheel);
        QVERIFY(changed.isEmpty() && finished.isEmpty());
        QTest::keyClick(b1, Qt::Key_Right);
        QCOMPARE(value1->text(), QStringLiteral("2.35"));
        QCOMPARE(value2->text(), QStringLiteral("7.75"));
        QTest::keyClick(b2, Qt::Key_PageUp);
        QCOMPARE(pad.coefficients(), QPointF(2.35, 8.75));
        QTest::keyClick(b1, Qt::Key_Home, Qt::ControlModifier);
        QCOMPARE(pad.coefficients(), QPointF(5.0, 8.75));
        QTest::mouseDClick(b2, Qt::LeftButton);
        QCOMPARE(pad.coefficients(), QPointF(5.0, 5.0));
        QCOMPARE(changed.size(), 4);
        QCOMPARE(finished.size(), 4);
    }

    void suppressionDragPreviewsAndFlushesLastValue()
    {
        QTemporaryDir temp;
        AppSettings settings(temp.filePath(QStringLiteral("sliders.ini")));
        NoiseReductionPage page(&settings);
        auto *b1 = page.findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        QVERIFY(b1);
        QSignalSpy configured(&page, &NoiseReductionPage::configureWorkerRequested);
        b1->setSliderDown(true);
        for (int position = 501; position <= 625; ++position) {
            b1->setSliderPosition(position);
        }
        QCOMPARE(page.currentSettings().dualB1SuppressionCoefficient, 6.25);
        QCOMPARE(settings.noiseReduction().dualB1SuppressionCoefficient, 5.0);
        QVERIFY(configured.isEmpty());
        QTRY_COMPARE(configured.size(), 1);
        b1->setSliderPosition(750);
        b1->setSliderDown(false);
        QCOMPARE(configured.size(), 2);
        QCOMPARE(settings.noiseReduction().dualB1SuppressionCoefficient, 7.5);
        QCOMPARE(settings.noiseReduction().dualB2SuppressionCoefficient, 5.0);
    }

    void builtInVoiceProcessingIsReadyWithoutModeSelection()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("live.ini")));
        NoiseReductionPage page(&settings);
        page.resize(980, 720);
        page.show();
        auto *status = page.findChild<QLabel *>(QStringLiteral("spatialSpeechStatus"));
        auto *coverage = page.findChild<QLabel *>(QStringLiteral("directionSuppressionStatus"));
        auto *monitor = page.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        QVERIFY(status && coverage && monitor);
        QCOMPARE(page.currentSettings().monitorSource, NoiseSignalSource::Denoised);
        QCOMPARE(monitor->currentData().toInt(), int(NoiseSignalSource::Denoised));
        for (bool developer : {false, true, false}) {
            page.setDeveloperMode(developer);
            QCoreApplication::processEvents();
            const auto current = page.currentSettings();
            QCOMPARE(current.spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
            QCOMPARE(current.inputMode, NoiseReductionInputMode::Raw48SoftwareBeamforming);
            QVERIFY(current.enabled);
            QVERIFY(!status->isVisible());
            QCOMPARE(coverage->isVisible(), developer);
            if (developer) {
                QVERIFY(coverage->text().contains(QStringLiteral("B1")));
                QVERIFY(coverage->text().contains(QStringLiteral("B2")));
                QVERIFY(coverage->text().contains(QStringLiteral("B3")));
            }
            for (auto name : {"spatialSpeechEnabled", "spatialSpeechBrowse", "spatialSpeechLive",
                              "spatialSpeechClean", "spatialSpeechManual", "spatialSpeechClarity",
                              "spatialSpeechFile", "processingNodeSelector", "editProcessingOrderButton",
                              "noiseReductionProcessingNodeList", "noiseReductionBandPassEnabledCheck",
                              "noiseReductionLogMmseEnabledCheck", "noiseReductionAgcEnabledCheck"}) {
                QVERIFY2(!page.findChild<QObject *>(QString::fromLatin1(name)), name);
            }
        }
        monitor->setCurrentIndex(monitor->findData(int(NoiseSignalSource::EnhancedA)));
        QVERIFY(coverage->isVisible());
        QVERIFY(coverage->text().contains(QStringLiteral("降噪输出")));
        QVERIFY(!coverage->text().contains(QStringLiteral("覆盖")));
        monitor->setCurrentIndex(monitor->findData(int(NoiseSignalSource::Denoised)));
        QVERIFY(!coverage->isVisible());
    }

    void legacyVoiceProfilesMigrateWhenEdited_data()
    {
        QTest::addColumn<QString>("profile");
        QTest::newRow("standard") << QString{};
        QTest::newRow("direction") << SpatialSpeechProfile::liveKey();
        QTest::newRow("speech") << SpatialSpeechProfile::speechKey();
        QTest::newRow("manual") << SpatialSpeechProfile::manualKey();
        QTest::newRow("missing file") << QStringLiteral("missing.mspf");
    }

    void legacyVoiceProfilesMigrateWhenEdited()
    {
        QFETCH(QString, profile);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("migration.ini"));
        AppSettings settings(path);
        NoiseReductionSettings saved;
        saved.spatialSpeechProfilePath = profile;
        saved.monitorSource = NoiseSignalSource::FirstElement;
        saved.rawMonitorChannel = 17;
        saved.monitorGainDb = 24.75;
        saved.monitorEnabled = false;
        saved.enhancedA = {10, -20};
        saved.suppressionB1 = {-40, 10};
        saved.suppressionB2 = {55, 25};
        saved.bandPass.enabled = true;
        saved.logMmse.enabled = true;
        saved.automaticGainControl.enabled = true;
        settings.saveNoiseReduction(saved);
        settings.saveSpatialSpeechMonitorGainDb(6.12);
        const auto storedProfile = [&path] {
            return QSettings(path, QSettings::IniFormat)
                .value(QStringLiteral("noiseReduction/spatialSpeechProfilePath")).toString();
        };
        QCOMPARE(storedProfile(), profile);

        NoiseReductionPage page(&settings);
        auto *status = page.findChild<QLabel *>(QStringLiteral("spatialSpeechStatus"));
        auto *monitor = page.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        auto *gain = page.findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
        QVERIFY(status && monitor && gain);
        QCoreApplication::processEvents();
        const auto current = page.currentSettings();
        QCOMPARE(current.spatialSpeechProfilePath, SpatialSpeechProfile::clarityKey());
        QCOMPARE(current.inputMode, NoiseReductionInputMode::Raw48SoftwareBeamforming);
        QVERIFY(current.enabled && !current.monitorEnabled);
        QCOMPARE(current.monitorSource, NoiseSignalSource::FirstElement);
        QCOMPARE(current.rawMonitorChannel, 17);
        QVERIFY(!current.bandPass.enabled && !current.logMmse.enabled && !current.automaticGainControl.enabled);
        QCOMPARE(current.enhancedA, saved.enhancedA);
        QCOMPARE(current.suppressionB1, saved.suppressionB1);
        QCOMPARE(current.suppressionB2, saved.suppressionB2);
        QCOMPARE(gain->value(), 2475);
        QVERIFY(status->isHidden());
        QCOMPARE(storedProfile(), profile);

        monitor->setCurrentIndex(monitor->findData(int(NoiseSignalSource::Denoised)));
        QCOMPARE(gain->value(), 612);
        QCOMPARE(storedProfile(), SpatialSpeechProfile::clarityKey());
        QCOMPARE(settings.noiseReduction().monitorSource, NoiseSignalSource::Denoised);
        QCOMPARE(settings.noiseReduction().monitorGainDb, 24.75);
        QCOMPARE(settings.spatialSpeechMonitorGainDb(), 6.12);
        monitor->setCurrentIndex(monitor->findData(int(NoiseSignalSource::FirstElement)));
        QCOMPARE(gain->value(), 2475);
    }

    void manualConflictIdentifiesTheMarkerOnA()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("conflict.ini")));
        auto saved = settings.noiseReduction();
        saved.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
        saved.monitorSource = NoiseSignalSource::Denoised;
        saved.enhancedA = {10, -20};
        saved.suppressionB1 = {10.5, -20};
        saved.suppressionB2 = {-40, -20};
        saved.dualB1SuppressionCoefficient = 5;
        settings.saveNoiseReduction(saved);
        NoiseReductionPage page(&settings);
        auto *status = page.findChild<QLabel *>(QStringLiteral("directionSuppressionStatus"));
        QVERIFY(status);
        QTRY_VERIFY(status->text().contains(QStringLiteral("B1 与 A")));
        QVERIFY(status->text().contains(QStringLiteral("抑制优先")));
        QVERIFY(!status->isHidden());
        QVERIFY(!status->text().contains(QStringLiteral("覆盖")));
        auto *b1 = page.findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        QVERIFY(b1);
        QTest::keyClick(b1, Qt::Key_Home);
        QTRY_VERIFY(status->isHidden());
        page.setDeveloperMode(true);
        QVERIFY(!status->isHidden());
        QVERIFY(!status->text().contains(QStringLiteral("B1 与 A")));
    }

    void playbackReferenceShowsProvenanceAndKeepsLiveSetting()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("playback.ini")));
        auto saved = settings.noiseReduction();
        saved.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
        saved.externalReferenceEnabled = false;
        saved.monitorEnabled = false;
        saved.monitorSource = NoiseSignalSource::Denoised;
        settings.saveNoiseReduction(saved);
        NoiseReductionPage page(&settings);
        auto *external = page.findChild<QCheckBox *>(QStringLiteral("externalReferenceEnabled"));
        auto *status = page.findChild<QLabel *>(QStringLiteral("externalReferenceStatus"));
        auto *device = page.findChild<QComboBox *>(QStringLiteral("externalReferenceDevice"));
        QVERIFY(external && status && device);
        page.setSessionPlayback(true, false, false);
        QVERIFY(!external->isEnabled() && !external->isChecked());
        QVERIFY(status->text().contains(QStringLiteral("没有 B3")));
        QVERIFY(!status->isHidden());
        page.setSessionPlayback(true, true, true);
        QVERIFY(external->isEnabled() && external->isChecked());
        QVERIFY(device->isHidden());
        QVERIFY(status->text().contains(QStringLiteral("模拟")));
        external->setChecked(false);
        page.setSessionPlayback(true, true, false);
        QVERIFY(!external->isChecked());
        QVERIFY(status->text().contains(QStringLiteral("实录")));
        external->setChecked(true);
        QVERIFY(!settings.noiseReduction().externalReferenceEnabled);
        page.setDeveloperMode(true);
        QVERIFY(device->isHidden());
        page.setActive(true);
        const QByteArray raw(AudioFrameDecoder::FramePayloadBytes, '\0');
        const QByteArray reference(2 * AudioFrameDecoder::SamplesPerFrame, '\x11');
        // The B3 meter publishes every 200 ms. Do not fill the playback queue.
        for (int batch = 0; batch < 3; ++batch) {
            for (int i = 0; i < 24; ++i) {
                page.submitRawAudioFrame(raw, 1, (batch * 24 + i) * 4167, reference);
            }
            QTRY_COMPARE(page.pendingAudioFrames(), 0);
        }
        QTRY_VERIFY(status->text().contains(QStringLiteral("dBFS")));
        page.setDeveloperMode(false);
        QVERIFY(!status->text().contains(QStringLiteral("dBFS")));
        QVERIFY(status->text().contains(QStringLiteral("实录")));
        page.setActive(false);
        page.setSessionPlayback(false, false, false);
        QVERIFY(!external->isChecked());
        QVERIFY(external->isEnabled());
    }

    void independentReferenceOnlyUsesTheSelectedEndpoint()
    {
        const QStringList names{"Local", "Receiver", "Receiver"};
        const QList<QByteArray> ids{"local", "first", "second"};
        QCOMPARE(externalReferenceDeviceIndex(names, {}, ids, {}, true), -1);
        QCOMPARE(externalReferenceDeviceIndex(names, "Receiver", ids, {}, true), -1);
        QCOMPARE(externalReferenceDeviceIndex(names, "Receiver", ids, "second", true), 2);
        QCOMPARE(externalReferenceDeviceIndex(names, "Receiver", ids, "unplugged", true), -1);
        QCOMPARE(externalReferenceDeviceIndex({"Local", "Receiver"}, "Receiver", {"local", "first"}, {}, true), 1);
        QCOMPARE(externalReferenceDeviceIndex({"Local", "Receiver"}, "Receiver", {"local", "first"}, "second", true), -1);
        QCOMPARE(externalReferenceDeviceIndex({"Receiver", "Local"}, {}, {"second", "local"}, "second", true), 0);
        QCOMPARE(externalReferenceDeviceIndex(names, "unplugged", ids, {}, false), 0);
    }

    void independentReferencePinsSameNameInputsAndRemainsOfflineWhenMissing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        AppSettings settings(directory.filePath(QStringLiteral("usb.ini")));
        auto saved = settings.noiseReduction();
        saved.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
        saved.monitorSource = NoiseSignalSource::Denoised;
        saved.externalReferenceEnabled = true;
        settings.saveNoiseReduction(saved);
        NoiseReductionPage page(&settings);
        auto *device = page.findChild<QComboBox *>(QStringLiteral("externalReferenceDevice"));
        auto *status = page.findChild<QLabel *>(QStringLiteral("externalReferenceStatus"));
        auto *mode = page.findChild<QLabel *>(QStringLiteral("spatialSpeechStatus"));
        auto *external = page.findChild<QCheckBox *>(QStringLiteral("externalReferenceEnabled"));
        QVERIFY(device && status && mode && external);
        QCoreApplication::processEvents();
        QVERIFY(mode->isHidden());
        QCOMPARE(device->currentIndex(), -1);
        QVERIFY(status->text().contains(QStringLiteral("请选择")));

        // The page is inactive. Drive only the selection signal with fake IDs.
        device->clear();
        for (const auto &id : {QByteArray("fake-receiver-a"), QByteArray("fake-receiver-b")}) {
            device->addItem(QStringLiteral("Receiver"), id);
            const int index = device->count() - 1;
            device->setItemData(index, QStringLiteral("Receiver"), Qt::UserRole + 1);
            device->setCurrentIndex(index);
            device->activated(index);
            QCOMPARE(page.currentSettings().externalReferenceDeviceId, id);
            QCOMPARE(settings.noiseReduction().externalReferenceDeviceId, id);
        }
        external->setChecked(false);
        external->setChecked(true);
        QCOMPARE(device->currentIndex(), -1);
        QVERIFY(status->text().contains(QStringLiteral("未连接")));
        QCOMPARE(settings.noiseReduction().externalReferenceDeviceId, QByteArray("fake-receiver-b"));
        QCOMPARE(page.currentSettings().monitorSource, NoiseSignalSource::Denoised);
    }

    void independentReferenceLeavesBothMarkersAndRemembersInputSettings()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("reference.ini")));
        auto saved = settings.noiseReduction();
        saved.externalReferenceDeviceName = QStringLiteral("Saved USB microphone");
        saved.externalReferenceGainDb = -6.5;
        settings.saveNoiseReduction(saved);
        const auto b2 = static_cast<int>(NoiseDirectionSelection::SuppressionB2);
        const auto monitorB2 = static_cast<int>(NoiseSignalSource::SuppressionB2);
        {
            NoiseReductionPage page(&settings);
            page.resize(980, 720);
            page.show();
            auto *enable = page.findChild<QCheckBox *>(QStringLiteral("externalReferenceEnabled"));
            auto *gain = page.findChild<QSlider *>(QStringLiteral("externalReferenceGain"));
            auto *device = page.findChild<QComboBox *>(QStringLiteral("externalReferenceDevice"));
            auto *marker = page.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
            auto *monitor = page.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
            QVERIFY(enable && gain && device && marker && monitor);
            QVERIFY(enable->isVisible() && !gain->isVisible() && !device->isVisible());
            QVERIFY(!enable->isChecked());
            marker->setCurrentIndex(marker->findData(b2));
            monitor->setCurrentIndex(monitor->findData(monitorB2));
            const auto savedDirection = page.currentSettings().suppressionB2;
            enable->click();
            QVERIFY(marker->findData(b2) >= 0);
            QCOMPARE(marker->currentData().toInt(), b2);
            QCOMPARE(monitor->currentData().toInt(), monitorB2);
            QCOMPARE(monitor->currentText(), QStringLiteral("抑制方向 B2"));
            QVERIFY(device->isVisible() && !gain->isVisible());
            QCOMPARE(page.currentSettings().suppressionB2, savedDirection);
            page.setDeveloperMode(true);
            QVERIFY(gain->isVisible() && device->isVisible());
            QCOMPARE(settings.noiseReduction().externalReferenceDeviceName, saved.externalReferenceDeviceName);
            QCOMPARE(gain->value(), -650);
            QSignalSpy gainChanges(&page, &NoiseReductionPage::externalReferenceGainChanged);
            QSignalSpy configurations(&page, &NoiseReductionPage::configureWorkerRequested);
            gain->setValue(375);
            QCOMPARE(gainChanges.count(), 1);
            QVERIFY(configurations.isEmpty());
            QCOMPARE(settings.noiseReduction().externalReferenceGainDb, 3.75);
            SliderDefaults defaults;
            defaults.externalReferenceGainDb = -2.5;
            page.setSliderDefaults(defaults);
            QTest::mouseDClick(gain, Qt::LeftButton);
            QCOMPARE(settings.noiseReduction().externalReferenceGainDb, -2.5);
            page.setDeveloperMode(false);
            enable->click();
            QVERIFY(!device->isVisible() && !gain->isVisible());
            QVERIFY(marker->findData(b2) >= 0);
            QCOMPARE(monitor->currentText(), QStringLiteral("抑制方向 B2"));
            QCOMPARE(page.currentSettings().suppressionB2, savedDirection);
            enable->click();
        }
        NoiseReductionPage reopened(&settings);
        QVERIFY(reopened.currentSettings().externalReferenceEnabled);
        QCOMPARE(reopened.currentSettings().externalReferenceDeviceName, saved.externalReferenceDeviceName);
        QCOMPARE(reopened.currentSettings().externalReferenceGainDb, -2.5);
        auto *marker = reopened.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
        QVERIFY(marker && marker->findData(b2) >= 0);
    }

    void suppressionSlidersAndMarkerPersistAcrossPermissionChanges()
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
        auto *b1 = pad->findChild<QSlider *>(QStringLiteral("b1SuppressionSlider"));
        auto *b2 = pad->findChild<QSlider *>(QStringLiteral("b2SuppressionSlider"));
        QVERIFY(b1 && b2);
        auto *tabs = workspace.functionTabs();
        auto *treble = workspace.findChild<QSlider *>(QStringLiteral("trebleSofteningSlider"));
        auto *marker = workspace.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
        auto *video = workspace.findChild<NoiseReductionVideoWidget *>();
        QVERIFY(treble && marker && video);
        QCOMPARE(tabs->count(), 3);
        QWidget *noise = tabs->currentWidget();
        QVERIFY(noise->isAncestorOf(treble) && noise->isAncestorOf(pad));
        QVERIFY(pad->isVisible() && marker->isVisible());
        QVERIFY(!treble->isVisible());
        marker->setCurrentIndex(marker->findData(static_cast<int>(NoiseDirectionSelection::SuppressionB2)));
        QTest::keyClick(b1, Qt::Key_Right);
        workspace.setDeveloperMode(true);
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(tabs->currentWidget(), noise);
        QVERIFY(treble->isVisible() && pad->isVisible());
        QVERIFY(marker->isVisible() && video->markersVisible());
        QTest::keyClick(b2, Qt::Key_Up);
        QCOMPARE(pad->coefficients(), QPointF(5.1, 5.1));
        treble->setValue(60);
        workspace.setDeveloperMode(false);
        QCOMPARE(tabs->currentWidget(), noise);
        QVERIFY(!treble->isVisible() && pad->isVisible());
        QVERIFY(marker->isVisible() && video->markersVisible());
        QCOMPARE(marker->currentData().toInt(), static_cast<int>(NoiseDirectionSelection::SuppressionB2));
        QCOMPARE(pad->coefficients(), QPointF(5.1, 5.1));
        QTest::keyClick(b2, Qt::Key_Down);
        workspace.setDeveloperMode(true);
        QVERIFY(treble->isVisible() && pad->isVisible());
        QCOMPARE(treble->value(), 60);
        QCOMPARE(pad->coefficients(), QPointF(5.1, 5.0));
        const auto saved = AppSettings(ini).noiseReduction();
        QCOMPARE(saved.dualB1SuppressionCoefficient, 5.1);
        QCOMPARE(saved.dualB2SuppressionCoefficient, 5.0);
    }

    void developerBeamSliderPreviewsAllThreeOutlinesAndRestoresTheDisplay()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("beam.ini"));
        const auto savedPercent = [&path] {
            return QSettings(path, QSettings::IniFormat)
                .value(QStringLiteral("noiseReduction/beamOutlineScalePercent"), 100).toInt();
        };
        QImage frame(640, 360, QImage::Format_RGB32);
        frame.fill(Qt::black);
        const auto outlineDepths = [](NoiseReductionVideoWidget *view) {
            QImage image(view->size(), QImage::Format_RGB32);
            view->render(&image);
            const QRect area = view->videoRect().toAlignedRect().intersected(image.rect());
            const std::array<QColor, 3> colors {QColor(70, 225, 125), QColor(255, 165, 55), QColor(225, 75, 205)};
            std::array<int, 3> depths {};
            // Sample below the marker handles, from the outside toward each dashed arc.
            for (int y = area.bottom(); y > area.center().y() + 16; --y) {
                for (int x = area.left(); x <= area.right(); ++x) {
                    const QColor pixel = image.pixelColor(x, y);
                    for (size_t i = 0; i < colors.size(); ++i) {
                        if (depths[i] == 0 && qAbs(pixel.red() - colors[i].red()) < 38
                            && qAbs(pixel.green() - colors[i].green()) < 38
                            && qAbs(pixel.blue() - colors[i].blue()) < 38) {
                            depths[i] = qRound(1000.0 * (y - area.center().y()) / area.height());
                        }
                    }
                }
                if (depths[0] && depths[1] && depths[2]) {
                    break;
                }
            }
            return depths;
        };
        std::array<int, 3> savedDepths;
        {
            AppSettings settings(path);
            NoiseReductionPage workspace(&settings);
            workspace.resize(1100, 720);
            workspace.show();
            workspace.setVideoFrame(frame, 0, 0);
            auto *slider = workspace.findChild<QSlider *>(QStringLiteral("beamOutlineScaleSlider"));
            auto *label = workspace.findChild<QLabel *>(QStringLiteral("beamOutlineScaleValue"));
            auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
            auto *localization = workspace.findChild<LiveLocalizationPage *>();
            QVERIFY(slider && label && view && localization);
            QVERIFY(!slider->isVisible() && !label->isVisible());
            workspace.setDeveloperMode(true);
            QCoreApplication::processEvents();
            QVERIFY(slider->isVisible() && label->isVisible());
            QCOMPARE(slider->orientation(), Qt::Horizontal);
            QCOMPARE(slider->minimum(), 50);
            QCOMPARE(slider->maximum(), 200);
            QCOMPARE(slider->value(), 100);
            QVERIFY(label->text().contains(QStringLiteral("100%")));
            const auto baseline = outlineDepths(view);
            QSignalSpy noiseConfiguration(&workspace, &NoiseReductionPage::configureWorkerRequested);
            QSignalSpy locationConfiguration(localization, &LiveLocalizationPage::configureWorkerRequested);

            QStyleOptionSlider option;
            option.initFrom(slider);
            option.orientation = Qt::Horizontal;
            option.minimum = slider->minimum();
            option.maximum = slider->maximum();
            option.sliderValue = option.sliderPosition = slider->value();
            const QPoint start = slider->style()->subControlRect(
                QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, slider).center();
            const QPoint end((start.x() + slider->width()) / 2, start.y());
            QTest::mousePress(slider, Qt::LeftButton, {}, start);
            QVERIFY(slider->isSliderDown());
            QTest::mouseMove(slider, end);
            QTRY_VERIFY(slider->value() > 125);
            const int preview = slider->value();
            QVERIFY(label->text().contains(QString::number(preview) + QLatin1Char('%')));
            const auto enlarged = outlineDepths(view);
            for (size_t i = 0; i < baseline.size(); ++i) {
                QVERIFY(baseline[i] > 0 && enlarged[i] > baseline[i] + 10);
            }
            QCOMPARE(savedPercent(), 100);
            QTest::mouseRelease(slider, Qt::LeftButton, {}, end);
            QCOMPARE(savedPercent(), preview);
            QTest::keyClick(slider, Qt::Key_End);
            QCOMPARE(slider->value(), 200);
            QTest::keyClick(slider, Qt::Key_Home);
            QCOMPARE(slider->value(), 50);
            QTest::keyClick(slider, Qt::Key_Right);
            QCOMPARE(slider->value(), 55);
            QTest::keyClick(slider, Qt::Key_PageUp);
            QCOMPARE(slider->value(), 80);
            QWheelEvent wheel(QPointF(), QPointF(), {}, QPoint(0, -120), {}, {}, Qt::ScrollUpdate, false);
            QApplication::sendEvent(slider, &wheel);
            QCOMPARE(slider->value(), 80);
            QCOMPARE(savedPercent(), 80);
            QTest::keyClick(slider, Qt::Key_Home);
            QCOMPARE(savedPercent(), 50);
            const auto reduced = outlineDepths(view);
            for (size_t i = 0; i < baseline.size(); ++i) {
                QVERIFY(reduced[i] > 0 && reduced[i] < baseline[i] - 5);
            }
            QVERIFY(noiseConfiguration.isEmpty() && locationConfiguration.isEmpty());
            workspace.setDeveloperMode(false);
            QVERIFY(!slider->isVisible() && !label->isVisible());
            QCoreApplication::processEvents();
            savedDepths = outlineDepths(view);
            for (size_t i = 0; i < reduced.size(); ++i) {
                QVERIFY(qAbs(savedDepths[i] - reduced[i]) <= 4);
            }
        }
        AppSettings reopened(path);
        NoiseReductionPage workspace(&reopened);
        workspace.resize(1100, 720);
        workspace.show();
        workspace.setVideoFrame(frame, 0, 0);
        QCoreApplication::processEvents();
        auto *view = workspace.findChild<NoiseReductionVideoWidget *>();
        auto *slider = workspace.findChild<QSlider *>(QStringLiteral("beamOutlineScaleSlider"));
        QVERIFY(view && slider && !slider->isVisible());
        QCOMPARE(slider->value(), 50);
        const auto restored = outlineDepths(view);
        for (size_t i = 0; i < restored.size(); ++i) {
            QVERIFY(qAbs(restored[i] - savedDepths[i]) <= 4);
        }
        workspace.setDeveloperMode(true);
        auto *label = workspace.findChild<QLabel *>(QStringLiteral("beamOutlineScaleValue"));
        QVERIFY(label && label->isVisible() && label->text().contains(QStringLiteral("50%")));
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
        QCOMPARE(settings.liveLocalization().updateIntervalMs, LiveLocalizationSettings{}.updateIntervalMs);
        QCOMPARE(settings.liveLocalization().heatmapGridColumns, 16);
        QCOMPARE(settings.liveLocalization().windowSamples, LiveLocalizationSettings{}.windowSamples);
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

    void localizationSliderChangesOnlyGridAndReachesBothLimits()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("speed.ini")));
        LiveLocalizationSettings custom;
        custom.updateIntervalMs = 115;
        custom.heatmapGridColumns = 84;
        custom.heatmapGridRows = 51;
        custom.windowSamples = 4096;
        custom.locatorId = QStringLiteral("obsolete-locator");
        settings.saveLiveLocalization(custom);
        LiveLocalizationView view;
        LiveLocalizationPage page(&settings, &view);
        auto *speed = page.findChild<QSlider *>(QStringLiteral("localizationSpeedSlider"));
        auto *name = page.findChild<QLabel *>(QStringLiteral("localizationGridValue"));
        auto *gridWidth = page.findChild<QSpinBox *>(QStringLiteral("liveHeatmapGridColumnsSpin"));
        auto *gridHeight = page.findChild<QSpinBox *>(QStringLiteral("liveHeatmapGridRowsSpin"));
        QVERIFY(speed && name && gridWidth && gridHeight);
        QVERIFY(!page.findChild<QComboBox *>(QStringLiteral("liveLocalizationLocatorCombo")));
        QVERIFY(!page.findChild<QLabel *>(QStringLiteral("localizationSpeedDetails")));
        for (auto *label : page.findChildren<QLabel *>()) {
            QVERIFY(label->text() != QStringLiteral("处理速度"));
        }
        QCOMPARE(name->text(), QStringLiteral("84 × 51"));
        QCOMPARE(gridWidth->value(), 84);
        page.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        QSignalSpy configure(&page, &LiveLocalizationPage::configureWorkerRequested);
        QSignalSpy grids(&page, &LiveLocalizationPage::spatialGridRequested);
        auto expected = settings.liveLocalization();
        QWheelEvent scrollOverGrid(QPointF(), QPointF(), {}, QPoint(0, 120), {}, {}, Qt::ScrollUpdate, false);
        QApplication::sendEvent(speed, &scrollOverGrid);
        QCOMPARE(settings.liveLocalization(), expected);
        QVERIFY(grids.isEmpty());
        QCOMPARE(speed->maximum() - speed->minimum() + 1, 40);
        const int customPosition = speed->value();
        speed->setSliderDown(true);
        speed->setSliderPosition(speed->minimum());
        speed->setSliderPosition(customPosition);
        speed->setSliderDown(false);
        QCOMPARE(name->text(), QStringLiteral("84 × 51"));
        QCOMPARE(grids.count(), 0);
        speed->setSliderDown(true);
        speed->setSliderPosition(speed->minimum());
        QCOMPARE(name->text(), QStringLiteral("640 × 360"));
        QCOMPARE(grids.count(), 0);
        QCOMPARE(settings.liveLocalization(), expected);
        speed->setSliderDown(false);
        for (int level = speed->minimum(); level <= speed->maximum(); ++level) {
            speed->setValue(level);
            QCOMPARE(configure.count(), 0);
            QCOMPARE(grids.count(), 1);
            const auto grid = grids.takeFirst().at(0).value<SpatialResponseGrid>();
            const int scale = speed->maximum() - level + 1;
            expected.heatmapGridColumns = 16 * scale;
            expected.heatmapGridRows = 9 * scale;
            QCOMPARE(settings.liveLocalization(), expected);
            QCOMPARE(grid.columns, gridWidth->value());
            QCOMPARE(grid.rows, gridHeight->value());
            QCOMPARE(grid.columns, expected.heatmapGridColumns);
            QCOMPARE(grid.rows, expected.heatmapGridRows);
            QCOMPARE(grid.columns * grid.rows, grid.directions.size());
        }
        QCOMPARE(name->text(), QStringLiteral("16 × 9"));
        gridWidth->setValue(gridWidth->maximum() - 1);
        gridHeight->setValue(gridHeight->maximum());
        QTest::keyClick(speed, Qt::Key_Home);
        QCOMPARE(gridWidth->value(), gridWidth->maximum());
        QCOMPARE(gridHeight->value(), gridHeight->maximum());
        gridWidth->setValue(85);
        QCOMPARE(name->text(), QStringLiteral("85 × 360"));
        LiveLocalizationView secondView;
        LiveLocalizationPage reopened(&settings, &secondView);
        QCOMPARE(reopened.findChild<QLabel *>(QStringLiteral("localizationGridValue"))->text(), name->text());
        QCOMPARE(reopened.findChild<QSpinBox *>(QStringLiteral("liveHeatmapGridColumnsSpin"))->value(), 85);
    }

    void localizationDoubleClickRestoresExactDefaultGrid()
    {
        QTemporaryDir directory;
        AppSettings settings(directory.filePath(QStringLiteral("grid-default.ini")));
        auto current = settings.liveLocalization();
        current.updateIntervalMs = 115;
        current.windowSamples = 4096;
        current.heatmapGridColumns = 84;
        current.heatmapGridRows = 51;
        settings.saveLiveLocalization(current);
        auto defaults = settings.sliderDefaults();
        defaults.localizationGrid = QSize(83, 52);
        settings.saveSliderDefaults(defaults);

        LiveLocalizationView view;
        LiveLocalizationPage page(&settings, &view);
        page.show();
        page.setVideoFrame(QImage(160, 90, QImage::Format_RGB32), 0, 0);
        auto *slider = page.findChild<QSlider *>(QStringLiteral("localizationSpeedSlider"));
        auto *value = page.findChild<QLabel *>(QStringLiteral("localizationGridValue"));
        QVERIFY(slider && value);
        QVERIFY(slider->toolTip().contains(QStringLiteral("83 × 52")));
        QCOMPARE(value->text(), QStringLiteral("84 × 51"));
        QSignalSpy grids(&page, &LiveLocalizationPage::spatialGridRequested);
        QSignalSpy configure(&page, &LiveLocalizationPage::configureWorkerRequested);

        // Both custom rectangles correspond to the same slider position.
        const int position = slider->value();
        QTest::mouseDClick(slider, Qt::LeftButton);
        QCOMPARE(slider->value(), position);
        QCOMPARE(value->text(), QStringLiteral("83 × 52"));
        current.heatmapGridColumns = 83;
        current.heatmapGridRows = 52;
        QCOMPARE(settings.liveLocalization(), current);
        QCOMPARE(grids.count(), 1);
        const auto grid = grids.takeFirst().first().value<SpatialResponseGrid>();
        QCOMPARE(QSize(grid.columns, grid.rows), defaults.localizationGrid);

        page.setDefaultGrid(QSize(127, 73));
        QVERIFY(slider->toolTip().contains(QStringLiteral("127 × 73")));
        QCOMPARE(settings.liveLocalization(), current);
        QVERIFY(grids.isEmpty());
        QTest::mouseDClick(slider, Qt::LeftButton);
        QCOMPARE(value->text(), QStringLiteral("127 × 73"));
        current.heatmapGridColumns = 127;
        current.heatmapGridRows = 73;
        QCOMPARE(settings.liveLocalization(), current);
        QCOMPARE(grids.count(), 1);
        QVERIFY(configure.isEmpty());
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
        auto *speed = workspace.findChild<QLabel *>(QStringLiteral("localizationGridValue"));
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

    void localizationSwitchDoesNotInterruptDenoisedAudio()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = temp.filePath(QStringLiteral("processing.ini"));
        AppSettings settings(path);
        NoiseReductionSettings legacy;
        legacy.enabled = false;
        legacy.monitorEnabled = false;
        legacy.monitorSource = NoiseSignalSource::Denoised;
        settings.saveNoiseReduction(legacy);
        LiveLocalizationSettings saved;
        saved.enabled = false;
        settings.saveLiveLocalization(saved);
        {
            NoiseReductionPage workspace(&settings);
            workspace.show();
            auto *loc = workspace.findChild<LiveLocalizationPage *>();
            auto *toggle = workspace.findChild<QCheckBox *>(QStringLiteral("liveLocalizationEnabledCheck"));
            auto *spectrum = workspace.findChild<PowerSpectrumWidget *>();
            auto *tabs = workspace.functionTabs();
            QVERIFY(loc && toggle && spectrum);
            tabs->setCurrentWidget(loc);
            QVERIFY(toggle->isVisible() && !toggle->isChecked());
            QVERIFY(workspace.currentSettings().enabled);
            QSignalSpy noiseState(&workspace, &NoiseReductionPage::workerActiveRequested);
            QSignalSpy noiseFrames(&workspace, &NoiseReductionPage::rawAudioFrameRequested);
            QSignalSpy locationFrames(loc, &LiveLocalizationPage::audioFrameRequested);
            workspace.setActive(true);
            const QByteArray raw(AudioFrameDecoder::FramePayloadBytes, '\0');
            // The first spatial output needs a full 4096-sample analysis window.
            constexpr int warmupFrames = 24;
            for (int i = 0; i < warmupFrames; ++i) {
                workspace.submitRawAudioFrame(raw, 1, i * 4167);
            }
            QCOMPARE(noiseFrames.size(), warmupFrames);
            QVERIFY(locationFrames.isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(!spectrum->spectrum().isEmpty(), 5000);
            QCOMPARE(spectrum->sourceName(), noiseSignalSourceName(NoiseSignalSource::Denoised));
            QTRY_COMPARE_WITH_TIMEOUT(workspace.pendingAudioFrames(), 0, 5000);

            toggle->setFocus();
            QTest::keyClick(toggle, Qt::Key_Space);
            QVERIFY(settings.liveLocalization().enabled);
            for (int tab = 0; tab < tabs->count(); ++tab) {
                tabs->setCurrentIndex(tab);
                workspace.submitRawAudioFrame(raw, 2, tab * 4167);
            }
            QCOMPARE(locationFrames.size(), tabs->count());
            QCOMPARE(noiseFrames.size(), warmupFrames + tabs->count());
            QTRY_COMPARE_WITH_TIMEOUT(workspace.pendingAudioFrames(), 0, 5000);

            // Fill only the localization input queue before its queued acknowledgements arrive.
            for (int i = 0; i < 32; ++i) {
                loc->submitAdjustedAudioFrame(raw, 3, i * 4167);
            }
            const int localized = locationFrames.size();
            QVERIFY(workspace.canAcceptAudioFrame());
            workspace.submitRawAudioFrame(raw, 3, 150000);
            QCOMPARE(locationFrames.size(), localized);
            QCOMPARE(noiseFrames.size(), warmupFrames + 1 + tabs->count());
            tabs->setCurrentWidget(loc);
            toggle->click();
            QVERIFY(!settings.liveLocalization().enabled);
            QVERIFY(workspace.canAcceptAudioFrame());
            workspace.submitRawAudioFrame(raw, 4, 0);
            QCOMPARE(locationFrames.size(), localized);
            QCOMPARE(noiseFrames.size(), warmupFrames + 2 + tabs->count());
            QVERIFY(!spectrum->spectrum().isEmpty());
            QCOMPARE(noiseState.size(), 1);
            QCOMPARE(noiseState.first().first().toBool(), true);
            workspace.setActive(false);
            QVERIFY(!workspace.canAcceptAudioFrame());
        }
        AppSettings reopened(path);
        NoiseReductionPage workspace(&reopened);
        auto *toggle = workspace.findChild<QCheckBox *>(QStringLiteral("liveLocalizationEnabledCheck"));
        QVERIFY(toggle && !toggle->isChecked());
        QVERIFY(workspace.currentSettings().enabled);
        auto *loc = workspace.findChild<LiveLocalizationPage *>();
        QVERIFY(loc);
        QSignalSpy frames(loc, &LiveLocalizationPage::audioFrameRequested);
        toggle->click();
        QVERIFY(reopened.liveLocalization().enabled);
        const QByteArray raw(AudioFrameDecoder::FramePayloadBytes, '\0');
        workspace.submitRawAudioFrame(raw, 10, 0);
        QVERIFY(frames.isEmpty());
        workspace.setActive(true);
        workspace.submitRawAudioFrame(raw, 11, 0);
        QCOMPARE(frames.size(), 1);
    }

    void disablingLocalizationClearsHeatmapAndCancelsCalibration()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        AppSettings settings(temp.filePath(QStringLiteral("localization.ini")));
        LiveLocalizationView view;
        view.resize(320, 180);
        LiveLocalizationPage page(&settings, &view);
        auto *toggle = page.findChild<QCheckBox *>(QStringLiteral("liveLocalizationEnabledCheck"));
        auto *start = page.findChild<QPushButton *>(QStringLiteral("startFourPointCalibrationButton"));
        auto *cancel = page.findChild<QPushButton *>(QStringLiteral("cancelFourPointCalibrationButton"));
        QVERIFY(toggle && start && cancel);
        QVERIFY(toggle->isChecked());
        QSignalSpy grids(&page, &LiveLocalizationPage::spatialGridRequested);
        QImage video(view.size(), QImage::Format_RGB32);
        video.fill(Qt::darkGray);
        page.setDeveloperMode(true);
        page.setVideoFrame(video, 1, 0);
        page.setActive(true);
        view.show();
        QVERIFY(!grids.isEmpty());
        LiveSpatialResponse response;
        response.generation = grids.last().at(1).toULongLong();
        response.columns = response.rows = 1;
        response.normalizedValues = {1.0f};
        response.trustedDirection = true;
        const QRect sample(80, 60, 6, 6);
        const QImage plain = view.grab(sample).toImage();
        view.setSpatialResponse(response);
        QVERIFY(view.grab(sample).toImage() != plain);
        start->click();
        QVERIFY(cancel->isEnabled());

        toggle->click();
        QVERIFY(!cancel->isEnabled() && !start->isEnabled());
        view.setSpatialResponse(response);
        QCOMPARE(view.grab(sample).toImage(), plain);
        QCOMPARE(view.frame(), video);
        toggle->click();
        QVERIFY(start->isEnabled());
        QVERIFY(grids.last().at(1).toULongLong() > response.generation);
        view.setSpatialResponse(response);
        QCOMPARE(view.grab(sample).toImage(), plain);
        response.generation = grids.last().at(1).toULongLong();
        view.setSpatialResponse(response);
        QVERIFY(view.grab(sample).toImage() != plain);
    }

    void selectingAnElementRoutesItsOriginalAudioAndKeepsPlaybackMuted()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("array.ini"));
        AppSettings store(path);
        NoiseReductionSettings initial;
        initial.monitorSource = NoiseSignalSource::EnhancedA;
        initial.monitorEnabled = false;
        store.saveNoiseReduction(initial);
        NoiseReductionPage page(&store);
        page.resize(820, 520);
        page.show();
        QCoreApplication::processEvents();
        auto *meter = page.findChild<ArrayLevelWidget *>();
        auto *spectrum = page.findChild<PowerSpectrumWidget *>();
        auto *source = page.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        QVERIFY(meter && spectrum && source);
        QCOMPARE(meter->selectedChannel(), 0);
        QVERIFY(meter->mapTo(&page, QPoint()).x() >= spectrum->mapTo(&page, QPoint()).x() + spectrum->width());
        const auto capture = [meter] {
            QImage image(meter->size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            meter->render(&image);
            return image;
        };
        const auto idle = capture();
        page.setActive(true);
        constexpr int fftSize = 2048;
        for (int frame = 0; frame < 12; ++frame) {
            QByteArray payload(AudioFrameDecoder::FramePayloadBytes, '\0');
            for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame; ++sample) {
                const double phase = 2.0 * std::numbers::pi * (frame * AudioFrameDecoder::SamplesPerFrame + sample) / fftSize;
                char *row = payload.data() + sample * AudioFrameDecoder::BytesPerSamplePoint;
                qToLittleEndian<qint32>(qRound(12000 * std::sin(40 * phase)) * 256, row);
                qToLittleEndian<qint32>(qRound(12000 * std::sin(160 * phase)) * 256, row + 47 * AudioFrameDecoder::BytesPerChannel);
            }
            page.submitRawAudioFrame(payload, 1, frame * 4167);
        }
        QTRY_COMPARE(page.pendingAudioFrames(), 0);
        QTRY_VERIFY(capture() != idle);
        page.setMonitorPaused(true);
        const auto peakBin = [spectrum] {
            const auto bins = spectrum->spectrum();
            return bins.isEmpty() ? -1 : int(std::max_element(bins.cbegin(), bins.cend()) - bins.cbegin());
        };
        QTest::keyClick(meter, Qt::Key_Space);
        QCOMPARE(page.currentSettings().monitorSource, NoiseSignalSource::FirstElement);
        QTRY_COMPARE(peakBin(), 40);
        QTest::keyClick(meter, Qt::Key_End);
        QCOMPARE(page.currentSettings().rawMonitorChannel, 47);
        QCOMPARE(source->currentData().toInt(), int(NoiseSignalSource::FirstElement));
        QVERIFY(!page.currentSettings().monitorEnabled);
        QTRY_COMPARE(peakBin(), 160);
        source->setCurrentIndex(source->findData(int(NoiseSignalSource::EnhancedA)));
        QTest::keyClick(meter, Qt::Key_Return);
        QCOMPARE(page.currentSettings().monitorSource, NoiseSignalSource::FirstElement);
        QTRY_COMPARE(peakBin(), 160);
        page.setActive(false);
        QVERIFY(spectrum->spectrum().isEmpty());
        const auto disconnected = capture();
        meter->clearLevels();
        QCOMPARE(capture(), disconnected);
        AppSettings reopened(path);
        NoiseReductionPage restored(&reopened);
        auto *restoredMeter = restored.findChild<ArrayLevelWidget *>();
        QVERIFY(restoredMeter);
        QCOMPARE(restoredMeter->selectedChannel(), 47);
        QCOMPARE(restored.currentSettings().monitorSource, NoiseSignalSource::FirstElement);
        QVERIFY(!restored.currentSettings().monitorEnabled);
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
        constexpr int warmupFrames = 24;
        for (int i = 0; i < warmupFrames; ++i) {
            workspace.submitRawAudioFrame(raw, 1, i * 4167);
        }
        QCOMPARE(localizationFrames.size(), warmupFrames);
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
