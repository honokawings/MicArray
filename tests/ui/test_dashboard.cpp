#include "analysis/calibrationprofile.h"
#include "analysis/directionprojection.h"
#include "media/audioframedecoder.h"
#include "ui/livelocalizationview.h"
#include "ui/livelocalizationpage.h"
#include "ui/developeraccess.h"
#include "ui/displayformat.h"
#include "ui/uitheme.h"
#include "ui/videopreviewwidget.h"
#include "ui/mainwindow.h"
#include "ui/monitoroutputpanel.h"
#include "ui/noisereductionpage.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/powerspectrumwidget.h"

#include <QAbstractItemView>
#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStyleOptionSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QtTest>
#include <QtEndian>

#include <limits>
#include <algorithm>

using namespace MicArray;

class DashboardTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_settingsDirectory;

private slots:
    void initTestCase();
    void operatorWorkspaceStartsLockedAndRetainsTheme();
    void workspacePanelsKeepNamesWithoutVisibleHeadings();
    void adjustablePanelsSupportDragKeyboardRestoreAndRestart();
    void monitorControlsShareOnePanelInBothModes();
    void monitorGainPreviewsDragAndPersistsCompletedEdits();
    void recordsFromDeviceAndReprocessesTheSavedFile();
    void validatesAddressesAndRecoversFromRefusedConnection();
    void scrollingPastConnectionAndSourceControlsPreservesTheirValues();
    void offlineTransportSurvivesTabSwitchesAndFileErrors();
    void sourcePopupShowsAllChoices();
    void videoDoubleClickRequestsFullScreen();
    void videoPreviewReportsActualVideoRectangle();
    void liveLocalizationViewAcceptsOnlyVideoClicks();
    void liveHeatmapRendersRefinedPeakAtSubgridCenter();
    void liveHeatmapMutesUntrustedRelativePeak();
    void liveHeatmapFocusExponentSuppressesShoulders();
    void liveHeatmapFocusSuppressesRefinedPeakShoulders();
    void liveHeatmapRejectsStaleGeneration();
    void liveHeatmapRejectsResponseWhileInactive();
    void liveHeatmapProjectsAngularAxesWithCameraRoll();
    void liveHeatmapRendersCorrelatedHessianShape();
    void liveHeatmapCachesUnchangedResponse();
    void liveCalibrationTableAdaptsToStyleChanges();
    void liveLocalizationTrustThresholdIsAdjustable();
    void liveLocalizationConfigurationStartsNewGeneration();
    void liveLocalizationPageLoadsCalibrationProfile();
    void uiThemeProvidesDistinctPalettes();
    void themeSwitchKeepsWorkspaceTypographyAndGeometry();
    void horizontalSliderHandlesRemainRoundAndInsideTheWidget();
    void formatsAdaptiveByteUnits();
    void powerSpectrumWidgetStoresRealtimeSeries();
    void noiseReductionVideoAcceptsOnlyVisibleVideoClicks();
    void noiseReductionVideoDragsMarkerAndFinishesOnce();
    void noiseReductionVideoDefaultsToAngularWideAngleProjection();
    void noiseReductionVideoUsesPinholeProjectionAndUnprojection();
    void developerSliderDefaultsApplyOnDoubleClickAndSurviveRestart();
};

void DashboardTest::initTestCase()
{
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("MicArrayTests"));
    QCoreApplication::setApplicationName(QStringLiteral("MicArrayDashboardTests"));
    QVERIFY(m_settingsDirectory.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDirectory.path());
}

void DashboardTest::operatorWorkspaceStartsLockedAndRetainsTheme()
{
    {
        MainWindow window;
        window.resize(1024, 650);
        window.show();
        auto *workspace = window.findChild<NoiseReductionPage *>();
        auto *toggle = window.findChild<QAction *>(QStringLiteral("darkModeAction"));
        QVERIFY(workspace && toggle);
        auto *tabs = workspace->functionTabs();
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("降噪处理"));
        QCOMPARE(window.findChildren<VideoPreviewWidget *>().size(), 1);
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("audioAnalysisPage")));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("arrayHeatmapWidget")));
        QVERIFY(workspace->connectionSlot()->isVisible());
        auto *diagnostics = window.findChild<QWidget *>(QStringLiteral("developerDiagnostics"));
        QVERIFY(diagnostics && !diagnostics->isVisible());
        QVERIFY(tabs->indexOf(diagnostics) < 0);
        auto *access = window.findChild<DeveloperAccess *>();
        QVERIFY(access && !access->changePasswordAction()->isVisible());
        access->action()->trigger();
        auto *login = window.findChild<QDialog *>(QStringLiteral("developerLoginDialog"));
        QVERIFY(login && login->isVisible());
        QTest::keyClick(login, Qt::Key_Escape);
        QVERIFY(!access->isUnlocked());
        QVERIFY(tabs->indexOf(diagnostics) < 0);
        for (QSize size : {QSize(820, 520), QSize(1024, 650), QSize(1280, 760)}) {
            window.resize(size);
            QCoreApplication::processEvents();
            QCOMPARE(window.size(), size);
            const QRect visibleArea = window.centralWidget()->rect();
            for (QWidget *part : {workspace->connectionSlot(), static_cast<QWidget *>(tabs),
                             static_cast<QWidget *>(window.findChild<VideoPreviewWidget *>())}) {
                QVERIFY(visibleArea.contains(QRect(part->mapTo(window.centralWidget(), QPoint()), part->size())));
            }
        }
        if (!toggle->isChecked()) {
            toggle->trigger();
        }
    }
    MainWindow reopened;
    auto *toggle = reopened.findChild<QAction *>(QStringLiteral("darkModeAction"));
    QVERIFY(toggle && toggle->isChecked());
    toggle->trigger();
}

void DashboardTest::workspacePanelsKeepNamesWithoutVisibleHeadings()
{
    MainWindow window;
    window.resize(820, 520);
    window.show();
    QCoreApplication::processEvents();

    const QStringList captions{QStringLiteral("设备连接"), QStringLiteral("监听输出"),
                               QStringLiteral("监听频谱"), QStringLiteral("同步录制")};
    for (const auto *label : window.findChildren<QLabel *>()) {
        QVERIFY2(!captions.contains(label->text()), qPrintable(label->text()));
    }
    for (const auto *group : window.findChildren<QGroupBox *>()) {
        QVERIFY2(group->title().isEmpty(), qPrintable(group->title()));
        QVERIFY(!group->accessibleName().isEmpty());
    }

    const auto *monitor = window.findChild<MonitorOutputPanel *>();
    auto *host = window.findChild<QComboBox *>(QStringLiteral("deviceHost"));
    auto *source = window.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
    auto *state = window.findChild<QLabel *>(QStringLiteral("connectionState"));
    auto *listen = window.findChild<QCheckBox *>(QStringLiteral("monitorEnabledCheck"));
    QVERIFY(monitor && host && source && state && listen);
    QCOMPARE(host->parentWidget()->accessibleName(), QStringLiteral("设备连接"));
    QCOMPARE(monitor->accessibleName(), QStringLiteral("监听输出"));
    const auto checkInline = [&](QWidget *input, QWidget *control) {
        const auto labels = input->parentWidget()->findChildren<QLabel *>();
        const auto it = std::find_if(labels.cbegin(), labels.cend(),
                                     [input](auto *label) { return label->buddy() == input; });
        QVERIFY(it != labels.cend());
        QVERIFY(control->isVisible() && !(*it)->text().isEmpty());
        const auto labelRect = (*it)->geometry();
        const auto controlRect = control->geometry();
        QVERIFY(labelRect.right() < controlRect.left());
        QVERIFY(labelRect.top() <= controlRect.center().y() && labelRect.bottom() >= controlRect.center().y());
    };
    checkInline(host, state);
    checkInline(source, listen);
}

void DashboardTest::adjustablePanelsSupportDragKeyboardRestoreAndRestart()
{
    QList<int> draggedWidths;
    QList<int> changedHeights;
    QList<int> monitorWidths;
    {
        MainWindow window;
        window.resize(1080, 700);
        window.show();
        QCoreApplication::processEvents();
        auto *columns = window.findChild<QSplitter *>(QStringLiteral("workspaceColumns"));
        auto *right = window.findChild<QSplitter *>(QStringLiteral("displayPanes"));
        auto *monitor = window.findChild<QSplitter *>(QStringLiteral("monitorPanes"));
        QVERIFY(columns && right && monitor);
        QCOMPARE(columns->count(), 2);
        QCOMPARE(right->count(), 2);
        QCOMPARE(monitor->count(), 2);
        QCOMPARE(monitor->orientation(), Qt::Horizontal);
        auto *grip = columns->handle(1);
        QVERIFY(grip->focusPolicy() & Qt::TabFocus);
        QVERIFY(!grip->accessibleName().isEmpty());
        const int oldWidth = columns->sizes().first();
        const QPoint center = grip->rect().center();
        QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(grip, center + QPoint(70, 0));
        QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(columns->sizes().first() >= oldWidth + 60);
        draggedWidths = columns->sizes();

        const int videoHeight = right->sizes().first();
        QTest::keyClick(right->handle(1), Qt::Key_Up, Qt::ShiftModifier);
        QVERIFY(right->sizes().first() < videoHeight);
        QTest::mouseDClick(right->handle(1), Qt::LeftButton);
        QCOMPARE(right->sizes().first(), videoHeight);
        QTest::keyClick(right->handle(1), Qt::Key_Up, Qt::ShiftModifier);
        changedHeights = right->sizes();
        const int initialArrayWidth = monitor->sizes().last();
        QTest::keyClick(monitor->handle(1), Qt::Key_Left, Qt::ShiftModifier);
        monitorWidths = monitor->sizes();
        QVERIFY(monitorWidths.last() > initialArrayWidth);
    }
    MainWindow reopened;
    reopened.resize(1080, 700);
    reopened.show();
    QCoreApplication::processEvents();
    auto *columns = reopened.findChild<QSplitter *>(QStringLiteral("workspaceColumns"));
    auto *right = reopened.findChild<QSplitter *>(QStringLiteral("displayPanes"));
    auto *monitor = reopened.findChild<QSplitter *>(QStringLiteral("monitorPanes"));
    QCOMPARE(columns->sizes(), draggedWidths);
    QCOMPARE(right->sizes(), changedHeights);
    QCOMPARE(monitor->sizes(), monitorWidths);
    reopened.resize(820, 520);
    QCoreApplication::processEvents();
    for (auto *split : reopened.findChildren<QSplitter *>()) {
        for (int size : split->sizes()) {
            QVERIFY(size > 0);
        }
    }
    auto *restore = reopened.findChild<QAction *>(QStringLiteral("resetWorkspaceLayout"));
    QVERIFY(restore);
    restore->trigger();
    reopened.resize(1080, 700);
    QCoreApplication::processEvents();
    QVERIFY(columns->sizes().first() < draggedWidths.first());
    QVERIFY(right->sizes().first() > changedHeights.first());
    QVERIFY(AppSettings{}.workspacePaneSizes(QStringLiteral("monitorPanes")).isEmpty());
}

void DashboardTest::monitorControlsShareOnePanelInBothModes()
{
    MainWindow window;
    window.resize(820, 520);
    window.show();
    QCoreApplication::processEvents();
    auto *workspace = window.findChild<NoiseReductionPage *>();
    auto *panel = window.findChild<MonitorOutputPanel *>();
    auto *spectrum = window.findChild<PowerSpectrumWidget *>();
    QVERIFY(workspace && panel && spectrum);
    auto *source = panel->findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
    auto *enabled = panel->findChild<QCheckBox *>(QStringLiteral("monitorEnabledCheck"));
    auto *gain = panel->findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
    auto *value = panel->findChild<QLabel *>(QStringLiteral("monitorGainValue"));
    auto *buffer = panel->findChild<QSpinBox *>(QStringLiteral("monitorBufferSpin"));
    QVERIFY(source && enabled && gain && value && buffer);
    QVERIFY(!panel->findChild<QToolButton *>(QStringLiteral("monitorParametersButton")));
    QCOMPARE(window.size(), QSize(820, 520));
    const auto bounds = [&window](QWidget *widget) {
        return QRect(widget->mapTo(&window, QPoint()), widget->size());
    };
    QVERIFY(bounds(panel).top() > bounds(workspace->connectionSlot()).bottom());
    QVERIFY(bounds(panel).right() < bounds(spectrum).left());
    const int standardHeight = panel->height();
    const int connectionHeight = workspace->connectionSlot()->height();
    for (bool developer : {false, true, false}) {
        workspace->setDeveloperMode(developer);
        QCoreApplication::processEvents();
        QCOMPARE(buffer->isVisible(), developer);
        if (developer) {
            QTRY_VERIFY(panel->height() > standardHeight);
        } else {
            QTRY_COMPARE(panel->height(), standardHeight);
        }
        QList<QWidget *> controls{source, enabled, gain, value};
        if (developer) {
            controls.append(buffer);
        }
        for (QWidget *control : controls) {
            QVERIFY(control->isVisible());
            QVERIFY2(bounds(panel).contains(bounds(control)), qPrintable(control->objectName()));
        }
        const QRect sourceRect = bounds(source);
        const QRect gainRect = bounds(gain);
        QVERIFY(sourceRect.bottom() < bounds(value).top());
        QVERIFY(bounds(value).bottom() < gainRect.top());
        QCOMPARE(sourceRect.left(), gainRect.left());
        QCOMPARE(sourceRect.right(), gainRect.right());
        QVERIFY(gain->width() > gain->style()->pixelMetric(QStyle::PM_SliderLength, nullptr, gain));
        const int monitorHeight = panel->height();
        const int tabHeight = workspace->functionTabs()->height();
        window.resize(1080, 820);
        QCoreApplication::processEvents();
        QCOMPARE(panel->height(), monitorHeight);
        QCOMPARE(workspace->connectionSlot()->height(), connectionHeight);
        QVERIFY(workspace->functionTabs()->height() > tabHeight);
        window.resize(820, 520);
        QCoreApplication::processEvents();
        QCOMPARE(panel->height(), monitorHeight);
        QCOMPARE(workspace->connectionSlot()->height(), connectionHeight);
    }
    auto *host = window.findChild<QComboBox *>(QStringLiteral("deviceHost"));
    auto *feedback = window.findChild<QLabel *>(QStringLiteral("connectionFeedback"));
    const QString validHost = host->currentText();
    host->setEditText(QStringLiteral("invalid:port"));
    QTRY_VERIFY(workspace->connectionSlot()->height() > connectionHeight);
    QVERIFY(feedback->isVisible() && bounds(workspace->connectionSlot()).contains(bounds(feedback)));
    QVERIFY(feedback->height() >= feedback->heightForWidth(feedback->width()));
    host->setEditText(validHost);
    QTRY_COMPARE(workspace->connectionSlot()->height(), connectionHeight);
}

void DashboardTest::monitorGainPreviewsDragAndPersistsCompletedEdits()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("monitor.ini"));
    AppSettings store(path);
    NoiseReductionSettings legacy;
    legacy.monitorGainDb = -6.37;
    legacy.monitorBufferMilliseconds = 275;
    store.saveNoiseReduction(legacy);
    double savedGain = 0;
    {
        NoiseReductionPage workspace(&store);
        workspace.resize(1024, 650);
        workspace.show();
        QCoreApplication::processEvents();
        auto *panel = workspace.findChild<MonitorOutputPanel *>();
        QVERIFY(panel);
        auto *gain = panel->findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
        auto *value = panel->findChild<QLabel *>(QStringLiteral("monitorGainValue"));
        auto *source = panel->findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        auto *buffer = panel->findChild<QSpinBox *>(QStringLiteral("monitorBufferSpin"));
        QVERIFY(gain && value && source && buffer);
        QCOMPARE(gain->minimum(), -6000);
        QCOMPARE(gain->maximum(), 4800);
        QCOMPARE(gain->singleStep(), 50);
        QCOMPARE(gain->pageStep(), 300);
        QCOMPARE(gain->value(), -637);
        QCOMPARE(value->text(), QStringLiteral("-6.37 dB"));
        QCOMPARE(buffer->value(), 275);
        QVERIFY(!buffer->isVisible());
        source->setCurrentIndex(source->findData(int(NoiseSignalSource::EnhancedA)));
        QCOMPARE(workspace.currentSettings().firstPlotSource, NoiseSignalSource::EnhancedA);
        QCOMPARE(store.noiseReduction().monitorGainDb, legacy.monitorGainDb);
        QCOMPARE(store.noiseReduction().monitorBufferMilliseconds, 275);

        QStyleOptionSlider option;
        option.initFrom(gain);
        option.orientation = Qt::Horizontal;
        option.minimum = gain->minimum();
        option.maximum = gain->maximum();
        option.sliderValue = option.sliderPosition = gain->value();
        const QRect handle = gain->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, gain);
        const QPoint start = handle.center();
        const QPoint target((start.x() + gain->width() - handle.width() / 2) / 2, start.y());
        QSignalSpy preview(panel, &MonitorOutputPanel::gainChanged);
        QSignalSpy reconfigured(&workspace, &NoiseReductionPage::configureWorkerRequested);
        QTest::mousePress(gain, Qt::LeftButton, {}, start);
        QVERIFY(gain->isSliderDown());
        QTest::mouseMove(gain, target);
        QTRY_VERIFY(!preview.isEmpty());
        const double duringDrag = gain->value() / 100.0;
        QVERIFY(duringDrag > legacy.monitorGainDb);
        QCOMPARE(preview.last().first().toDouble(), duringDrag);
        QCOMPARE(value->text().section(QLatin1Char(' '), 0, 0).toDouble(), duringDrag);
        QCOMPARE(workspace.currentSettings().monitorGainDb, duringDrag);
        QCOMPARE(store.noiseReduction().monitorGainDb, legacy.monitorGainDb);
        QTest::mouseRelease(gain, Qt::LeftButton, {}, target);
        QCOMPARE(store.noiseReduction().monitorGainDb, duringDrag);

        source->setFocus();
        QTest::keyClick(source, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), gain);
        QTest::keyClick(gain, Qt::Key_Right);
        QCOMPARE(store.noiseReduction().monitorGainDb, duringDrag + 0.5);
        QTest::keyClick(gain, Qt::Key_PageUp);
        QCOMPARE(store.noiseReduction().monitorGainDb, duringDrag + 3.5);
        QTest::keyClick(gain, Qt::Key_Home);
        QCOMPARE(store.noiseReduction().monitorGainDb, -60.0);
        QTest::keyClick(gain, Qt::Key_End);
        QCOMPARE(store.noiseReduction().monitorGainDb, 48.0);
        QTest::keyClick(gain, Qt::Key_Left);
        savedGain = store.noiseReduction().monitorGainDb;
        QCOMPARE(savedGain, 47.5);
        QCOMPARE(value->text(), QStringLiteral("47.5 dB"));
        QVERIFY(reconfigured.isEmpty());
        workspace.setDeveloperMode(true);
        QVERIFY(buffer->isVisible());
        QCOMPARE(buffer->value(), 275);
        QTest::keyClick(gain, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), buffer);
        buffer->setValue(350);
        QCOMPARE(store.noiseReduction().monitorBufferMilliseconds, 350);
        workspace.setDeveloperMode(false);
        QVERIFY(!buffer->isVisible() && gain->isVisible());
        QCOMPARE(QApplication::focusWidget(), gain);
        source->setCurrentIndex(source->findData(int(NoiseSignalSource::Denoised)));
        QCOMPARE(store.noiseReduction().monitorBufferMilliseconds, 350);
        QCOMPARE(store.noiseReduction().monitorGainDb, savedGain);
    }
    AppSettings reopened(path);
    NoiseReductionPage workspace(&reopened);
    auto *gain = workspace.findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
    auto *buffer = workspace.findChild<QSpinBox *>(QStringLiteral("monitorBufferSpin"));
    auto *source = workspace.findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
    QVERIFY(gain && buffer && source);
    QCOMPARE(workspace.currentSettings().monitorSource, NoiseSignalSource::Denoised);
    QCOMPARE(gain->value(), 0);
    source->setCurrentIndex(source->findData(int(NoiseSignalSource::EnhancedA)));
    QCOMPARE(gain->value(), qRound(savedGain * 100));
    QCOMPARE(buffer->value(), 350);
}

void DashboardTest::recordsFromDeviceAndReprocessesTheSavedFile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("session.mav"));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    MainWindow window;
    window.show();
    auto *workspace = window.findChild<NoiseReductionPage *>();
    auto *host = window.findChild<QComboBox *>(QStringLiteral("deviceHost"));
    auto *port = window.findChild<QSpinBox *>(QStringLiteral("devicePort"));
    auto *connect = window.findChild<QPushButton *>(QStringLiteral("connectButton"));
    auto *record = window.findChild<QPushButton *>(QStringLiteral("recordButton"));
    auto *review = window.findChild<QPushButton *>(QStringLiteral("reviewRecording"));
    auto *source = window.findChild<QComboBox *>(QStringLiteral("sourceCombo"));
    auto *video = window.findChild<VideoPreviewWidget *>();
    QVERIFY(workspace && host && port && connect && record && review && source && video);
    workspace->functionTabs()->setCurrentIndex(0);
    QVERIFY(!record->isEnabled());
    host->setEditText(QStringLiteral("127.0.0.1"));
    port->setValue(server.serverPort());
    // This fixture sends one audio/video pair and then intentionally goes silent.
    // A watchdog reconnect would invalidate the pending decode during a slow file dialog.
    auto *reconnect = window.findChild<QCheckBox *>(QStringLiteral("autoReconnect"));
    QVERIFY(reconnect);
    reconnect->setChecked(false);
    connect->click();
    QTRY_VERIFY(record->isEnabled() && server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    // Drain control/heartbeat traffic like the PS. Closing a socket with unread
    // data can reset the peer on Windows and discard the last media pair.
    QObject::connect(peer, &QTcpSocket::readyRead, peer, [peer] { peer->readAll(); });
    peer->readAll();
    record->click();
    auto *save = window.findChild<QFileDialog *>();
    QVERIFY(save && save->isVisible());
    save->selectFile(path);
    static_cast<QDialog *>(save)->accept();
    QVERIFY(!source->isEnabled());

    const auto wireFrame = [](FrameType type, const QByteArray &payload, quint32 micros) {
        QByteArray bytes(ProtocolCodec::MediaHeaderSize, '\0');
        qToLittleEndian<quint16>(ProtocolCodec::HostHeader, bytes.data());
        qToLittleEndian<quint16>(quint16(type), bytes.data() + 2);
        qToLittleEndian<quint32>(quint32(payload.size()), bytes.data() + 4);
        qToLittleEndian<quint32>(42, bytes.data() + 8);
        qToLittleEndian<quint32>(micros, bytes.data() + 12);
        return bytes + payload + QByteArray::fromHex("0a0d");
    };
    QImage image(160, 90, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QByteArray jpeg;
    QBuffer sink(&jpeg);
    QVERIFY(sink.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&sink, "JPEG"));
    const QByteArray raw(AudioFrameDecoder::FramePayloadBytes, 'x');
    const QByteArray frames = wireFrame(FrameType::Audio, raw, 0)
        + wireFrame(FrameType::Video, jpeg, 20000);
    QSignalSpy audio(workspace, &NoiseReductionPage::rawAudioFrameRequested);
    auto *loc = workspace->findChild<LiveLocalizationPage *>();
    auto *locEnabled = workspace->findChild<QCheckBox *>(QStringLiteral("liveLocalizationEnabledCheck"));
    QVERIFY(loc && locEnabled && locEnabled->isChecked());
    QSignalSpy locationAudio(loc, &LiveLocalizationPage::audioFrameRequested);
    QCOMPARE(peer->write(frames), frames.size());
    peer->flush();
    QTRY_COMPARE(audio.size(), 1);
    QCOMPARE(locationAudio.size(), 1);
    QTRY_COMPARE(video->frame().size(), image.size());
    workspace->functionTabs()->setCurrentIndex(1);
    auto *stop = window.findChild<QPushButton *>(QStringLiteral("stopRecordingButton"));
    QVERIFY(stop && stop->isVisible());
    stop->click();
    QTRY_VERIFY(QFileInfo(path).size() > 0 && source->isEnabled());
    workspace->functionTabs()->setCurrentIndex(0);
    QVERIFY(review->isVisible());
    audio.clear();
    locEnabled->click();
    locationAudio.clear();
    review->click();
    QTRY_COMPARE(source->currentIndex(), 1);
    QTRY_COMPARE(audio.size(), 1);
    QCOMPARE(audio.first().at(0).toByteArray(), raw);
    QCOMPARE(audio.first().at(1).toUInt(), 42u);
    QVERIFY(locationAudio.isEmpty());
    QTRY_COMPARE(video->frame().size(), image.size());
    peer->write(frames);
    peer->flush();
    QTest::qWait(100);
    QCOMPARE(audio.size(), 1);
    source->setCurrentIndex(0);
    QVERIFY(video->frame().isNull());
    locEnabled->click();
    peer->write(frames);
    peer->flush();
    QTRY_COMPARE(audio.size(), 2);
    QCOMPARE(locationAudio.size(), 1);

    const QString finalPath = directory.filePath(QStringLiteral("disconnect.mav"));
    record->click();
    auto *lastSave = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    QVERIFY(lastSave);
    lastSave->selectFile(finalPath);
    static_cast<QDialog *>(lastSave)->accept();
    QVERIFY(!source->isEnabled());
    peer->readAll();
    QCOMPARE(peer->write(frames), qint64(frames.size()));
    peer->flush();
    peer->disconnectFromHost();
    QTRY_VERIFY(source->isEnabled() && QFileInfo(finalPath).size() > 0);
    AvSessionPlayer recorded;
    QString error;
    QVERIFY2(recorded.open(finalPath, &error), qPrintable(error));
    QSignalSpy contents(&recorded, &AvSessionPlayer::frameReady);
    recorded.play();
    QTRY_COMPARE(contents.size(), 2);
    QCOMPARE(contents.last().at(0).value<HostFrame>().payload, jpeg);
}

void DashboardTest::validatesAddressesAndRecoversFromRefusedConnection()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    const quint16 unusedPort = server.serverPort();
    server.close();
    MainWindow window;
    window.show();
    auto *host = window.findChild<QComboBox *>(QStringLiteral("deviceHost"));
    auto *port = window.findChild<QSpinBox *>(QStringLiteral("devicePort"));
    auto *reconnect = window.findChild<QCheckBox *>(QStringLiteral("autoReconnect"));
    auto *button = window.findChild<QPushButton *>(QStringLiteral("connectButton"));
    auto *feedback = window.findChild<QLabel *>(QStringLiteral("connectionFeedback"));
    QVERIFY(host && port && reconnect && button && feedback);
    for (const QString &invalid : {QString(), QStringLiteral("192.168.1.999"), QStringLiteral("tcp://array.local"),
                                  QStringLiteral("127.0.0.1:9000")}) {
        host->setEditText(invalid);
        QVERIFY(!button->isEnabled());
        QVERIFY(feedback->isVisible() && !feedback->text().isEmpty());
    }
    for (const QString &valid : {QStringLiteral("[::1]"), QStringLiteral("array.lab"), QStringLiteral("127.0.0.1")}) {
        host->setEditText(valid);
        QVERIFY(button->isEnabled());
        QVERIFY(!feedback->isVisible());
    }
    port->setValue(unusedPort);
    reconnect->setChecked(false);
    host->setFocus();
    QTest::keyClick(host->lineEdit(), Qt::Key_Return);
    QTRY_VERIFY(feedback->isVisible() && feedback->text().contains(QStringLiteral("拒绝")));
    QVERIFY(button->isEnabled() && host->isEnabled());
    QVERIFY(server.listen(QHostAddress::LocalHost));
    port->setValue(unusedPort == 1 ? 2 : 1);
    QVERIFY(!feedback->isVisible());
    port->findChild<QLineEdit *>()->clear();
    QVERIFY(!port->hasAcceptableInput());
    QTest::keyClick(port, Qt::Key_Return);
    QVERIFY(host->isEnabled());
    port->setValue(server.serverPort());
    port->setFocus();
    QTest::keyClick(port, Qt::Key_Return);
    QTRY_COMPARE(button->text(), QStringLiteral("断开连接"));
    QVERIFY(!host->isEnabled() && !feedback->isVisible());
    button->click();
    QTRY_COMPARE(button->text(), QStringLiteral("连接设备"));
}

void DashboardTest::scrollingPastConnectionAndSourceControlsPreservesTheirValues()
{
    MainWindow window;
    window.show();
    auto *workspace = window.findChild<NoiseReductionPage *>();
    workspace->functionTabs()->setCurrentIndex(0);
    auto *host = window.findChild<QComboBox *>(QStringLiteral("deviceHost"));
    auto *port = window.findChild<QSpinBox *>(QStringLiteral("devicePort"));
    auto *source = window.findChild<QComboBox *>(QStringLiteral("sourceCombo"));
    host->setCurrentIndex(0);
    const int originalPort = port->value();
    for (QWidget *field : QList<QWidget *>{host, port, source}) {
        const auto center = field->rect().center();
        QWheelEvent wheel(center, field->mapToGlobal(center), {}, {0, -120}, {}, {}, Qt::NoScrollPhase, false);
        QApplication::sendEvent(field, &wheel);
    }
    QCOMPARE(host->currentIndex(), 0);
    QCOMPARE(port->value(), originalPort);
    QCOMPARE(source->currentIndex(), 0);
    QTest::keyClick(source, Qt::Key_Down);
    QCOMPARE(source->currentIndex(), 1);
}

void DashboardTest::offlineTransportSurvivesTabSwitchesAndFileErrors()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("定位复核.mav"));
    const QString invalidPath = directory.filePath(QStringLiteral("invalid.mav"));
    QFile corrupt(invalidPath);
    QVERIFY(corrupt.open(QIODevice::WriteOnly));
    corrupt.write("broken");
    corrupt.close();
    AvSessionRecorder recorder;
    QString error;
    QVERIFY2(recorder.start(path, &error), qPrintable(error));
    HostFrame frame;
    frame.timestampSeconds = 1;
    frame.type = FrameType::Audio;
    frame.payload = QByteArray(AudioFrameDecoder::FramePayloadBytes, 0);
    recorder.append(frame);
    for (int i = 0; i < 3; ++i) {
        QImage image(160 + i * 10, 90, QImage::Format_RGB32);
        image.fill(i == 0 ? Qt::red : Qt::blue);
        frame.type = FrameType::Video;
        frame.timestampSeconds = 1 + i * 2;
        frame.payload.clear();
        QBuffer output(&frame.payload);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&output, "JPEG"));
        recorder.append(frame);
    }
    QVERIFY2(recorder.stop(&error), qPrintable(error));
    MainWindow window;
    window.resize(820, 540);
    window.show();
    auto *tabs = window.findChild<NoiseReductionPage *>()->functionTabs();
    auto *source = window.findChild<QComboBox *>(QStringLiteral("sourceCombo"));
    auto *open = window.findChild<QPushButton *>(QStringLiteral("openSessionButton"));
    auto *play = window.findChild<QPushButton *>(QStringLiteral("playButton"));
    auto *timeline = window.findChild<QSlider *>(QStringLiteral("sessionTimeline"));
    auto *feedback = window.findChild<QLabel *>(QStringLiteral("playbackFeedback"));
    auto *video = window.findChild<VideoPreviewWidget *>();
    QVERIFY(source && open && play && timeline && feedback && video);
    const auto choose = [&](const QString &file) {
        open->click();
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        if (file.isEmpty()) {
            dialog->reject();
        } else {
            dialog->selectFile(file);
            static_cast<QDialog *>(dialog)->accept();
        }
    };
    tabs->setCurrentIndex(0);
    source->setCurrentIndex(1);
    QVERIFY(!play->isVisible());
    QVERIFY(!feedback->isVisible());
    auto *sourceScroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
    QVERIFY(sourceScroll);
    QCoreApplication::processEvents();
    const int contentHeight = open->mapTo(sourceScroll->widget(), QPoint()).y() + open->height()
        + sourceScroll->widget()->layout()->contentsMargins().bottom();
    sourceScroll->setFixedHeight(contentHeight + 2 * sourceScroll->frameWidth());
    QTRY_COMPARE(sourceScroll->verticalScrollBar()->maximum(), 0);
    choose(path);
    QTRY_COMPARE(video->frame().width(), 160);
    QVERIFY(window.windowTitle().contains(QFileInfo(path).fileName()));
    tabs->setCurrentIndex(2);
    QVERIFY(play->isVisible() && timeline->isVisible());
    play->click();
    QCOMPARE(play->text(), QStringLiteral("继续播放"));
    QTest::mouseClick(timeline, Qt::LeftButton, Qt::NoModifier,
                      QPoint(timeline->width() * 3 / 4, timeline->height() / 2));
    QTRY_COMPARE(video->frame().width(), 170);
    const int position = timeline->value();
    QVERIFY(position > 2000 && position < 4000);
    QTest::qWait(300);
    QCOMPARE(timeline->value(), position);
    QTest::keyClick(timeline, Qt::Key_Right);
    QTRY_COMPARE(timeline->value(), position + timeline->singleStep());
    tabs->setCurrentIndex(0);
    choose(invalidPath);
    QTRY_VERIFY(!feedback->text().isEmpty());
    QVERIFY(feedback->isVisible());
    QVERIFY(window.windowTitle().contains(QFileInfo(path).fileName()));
    QCOMPARE(play->text(), QStringLiteral("继续播放"));
    play->click();
    choose(QString());
    QCOMPARE(play->text(), QStringLiteral("暂停回放"));
    QTRY_COMPARE_WITH_TIMEOUT(play->text(), QStringLiteral("重新播放"), 3000);
    QTRY_COMPARE(video->frame().width(), 180);
    play->click();
    QTRY_COMPARE(video->frame().width(), 160);
    source->setCurrentIndex(0);
    QVERIFY(!timeline->isVisible() && video->frame().isNull());
}

void DashboardTest::sourcePopupShowsAllChoices()
{
    MainWindow window;
    window.resize(820, 520);
    window.move(8, 8);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("functionTabs"));
    auto *source = window.findChild<QComboBox *>(QStringLiteral("sourceCombo"));
    auto *theme = window.findChild<QAction *>(QStringLiteral("darkModeAction"));
    QVERIFY(tabs && source && theme);
    tabs->setCurrentIndex(0);
    for (bool dark : {false, true}) {
        if (theme->isChecked() != dark) {
            theme->trigger();
        }
        for (int selected : {0, 1}) {
            source->setCurrentIndex(selected);
            QTest::mouseClick(source, Qt::LeftButton);
            auto *view = source->view();
            QVERIFY(QTest::qWaitForWindowExposed(view->window()));
            for (int row = 0; row < source->count(); ++row) {
                const QRect item = view->visualRect(source->model()->index(row, 0));
                QVERIFY(item.height() >= source->fontMetrics().height());
                QVERIFY(view->viewport()->rect().contains(item));
            }
            const int other = 1 - selected;
            QTest::keyClick(view, selected == 0 ? Qt::Key_Down : Qt::Key_Up);
            QTest::keyClick(view, Qt::Key_Return);
            QTRY_COMPARE(source->currentIndex(), other);
            QTRY_VERIFY(!view->isVisible());
        }
    }
}

void DashboardTest::videoDoubleClickRequestsFullScreen()
{
    VideoPreviewWidget widget;
    widget.resize(320, 180);
    widget.show();
    QSignalSpy spy(&widget, &VideoPreviewWidget::fullScreenRequested);
    QTest::mouseDClick(&widget, Qt::LeftButton, Qt::NoModifier, widget.rect().center());
    QCOMPARE(spy.count(), 1);
}

void DashboardTest::videoPreviewReportsActualVideoRectangle()
{
    VideoPreviewWidget widget;
    widget.resize(640, 480);
    widget.setFrame(QImage(1600, 900, QImage::Format_RGB32));
    const QRectF videoRect = widget.videoRect();
    QCOMPARE(qRound(videoRect.left()), 0);
    QCOMPARE(qRound(videoRect.top()), 60);
    QCOMPARE(qRound(videoRect.width()), 640);
    QCOMPARE(qRound(videoRect.height()), 360);
    const std::optional<QPointF> center =
        widget.normalizedVideoPoint(videoRect.center());
    QVERIFY(center.has_value());
    QVERIFY(QLineF(*center, QPointF(0.5, 0.5)).length() < 1.0e-6);
    QVERIFY(!widget.normalizedVideoPoint(QPointF(320, 20)).has_value());
}

void DashboardTest::liveLocalizationViewAcceptsOnlyVideoClicks()
{
    LiveLocalizationView widget;
    widget.resize(640, 480);
    widget.setFrame(QImage(1600, 900, QImage::Format_RGB32));
    widget.setCalibrationMode(true);
    widget.show();
    QSignalSpy clicked(&widget, &LiveLocalizationView::calibrationPointClicked);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(320, 240));
    QCOMPARE(clicked.count(), 1);
    const QPointF point = clicked.first().at(0).toPointF();
    QVERIFY(QLineF(point, QPointF(0.5, 0.5)).length() < 0.01);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(320, 20));
    QCOMPARE(clicked.count(), 1);
}

void DashboardTest::liveHeatmapRendersRefinedPeakAtSubgridCenter()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 4;
    response.rows = 3;
    response.normalizedValues.fill(0.0f, 12);
    response.normalizedValues[7] = 1.0f;
    response.reliability = 0.9;
    response.hasRefinedPeak = true;
    response.refinedPeak = {0.0, 0.0};
    response.azimuthStandardDeviationDegrees = 0.6;
    response.elevationStandardDeviationDegrees = 0.6;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();

    const QImage rendered = widget.grab().toImage();
    const QPoint imageCenter(
        rendered.width() / 2,
        rendered.height() / 2);
    const QColor center =
        rendered.pixelColor(imageCenter);
    QVERIFY2(center.red() > 200
                 && center.red() > center.blue() + 80,
             qPrintable(QStringLiteral(
                 "center color=(%1,%2,%3)")
                 .arg(center.red())
                 .arg(center.green())
                 .arg(center.blue())));

    response.hasRefinedPeak = false;
    widget.setSpatialResponse(response);
    QCoreApplication::processEvents();
    const QImage withoutRefinedPeakImage =
        widget.grab().toImage();
    const QColor withoutRefinedPeak =
        withoutRefinedPeakImage.pixelColor(
            withoutRefinedPeakImage.width() / 2,
            withoutRefinedPeakImage.height() / 2);
    QVERIFY(withoutRefinedPeak.blue()
                > withoutRefinedPeak.red() + 80);
}

void DashboardTest::liveHeatmapMutesUntrustedRelativePeak()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    widget.setHeatmapFocusExponent(0.5);

    LiveSpatialResponse response;
    response.columns = 1;
    response.rows = 1;
    response.normalizedValues = {1.0f};
    response.trustedDirection = false;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();

    const QColor untrusted =
        widget.grab().toImage().pixelColor(320, 180);
    QVERIFY2(untrusted.hsvHue() >= 140,
             qPrintable(QStringLiteral(
                 "untrusted color=(%1,%2,%3), hue=%4")
                            .arg(untrusted.red())
                            .arg(untrusted.green())
                            .arg(untrusted.blue())
                            .arg(untrusted.hsvHue())));

    response.trustedDirection = true;
    widget.setSpatialResponse(response);
    QCoreApplication::processEvents();
    const QColor trusted =
        widget.grab().toImage().pixelColor(320, 180);
    QVERIFY2(trusted.hsvHue() <= 10 || trusted.hsvHue() >= 350,
             qPrintable(QStringLiteral(
                 "trusted color=(%1,%2,%3), hue=%4")
                            .arg(trusted.red())
                            .arg(trusted.green())
                            .arg(trusted.blue())
                            .arg(trusted.hsvHue())));
}

void DashboardTest::liveHeatmapFocusExponentSuppressesShoulders()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 2;
    response.rows = 1;
    response.normalizedValues = {1.0f, 0.5f};
    widget.setSpatialResponse(response);
    widget.show();

    widget.setHeatmapFocusExponent(1.0);
    QCoreApplication::processEvents();
    const QImage neutral = widget.grab().toImage();
    const QColor neutralPeak = neutral.pixelColor(160, 180);
    const QColor neutralShoulder = neutral.pixelColor(480, 180);

    widget.setHeatmapFocusExponent(3.0);
    QCoreApplication::processEvents();
    const QImage focused = widget.grab().toImage();
    const QColor focusedPeak = focused.pixelColor(160, 180);
    const QColor focusedShoulder = focused.pixelColor(480, 180);

    QCOMPARE(focusedPeak, neutralPeak);
    QVERIFY2(
        focusedShoulder.hsvHue()
            > neutralShoulder.hsvHue() + 60,
        qPrintable(QStringLiteral(
            "neutral hue=%1, focused hue=%2")
                       .arg(neutralShoulder.hsvHue())
                       .arg(focusedShoulder.hsvHue())));
}

void DashboardTest::liveHeatmapFocusSuppressesRefinedPeakShoulders()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 4;
    response.rows = 1;
    response.normalizedValues = {
        1.0f, 0.0f, 0.0f, 0.0f,
    };
    response.reliability = 0.9;
    response.refinedPeak = {0.0, 0.0};
    response.azimuthStandardDeviationDegrees = 5.0;
    response.elevationStandardDeviationDegrees = 5.0;
    response.hasRefinedPeak = false;
    widget.setSpatialResponse(response);
    widget.show();

    widget.setHeatmapFocusExponent(1.0);
    QCoreApplication::processEvents();
    const QImage withoutRefinedPeakImage =
        widget.grab().toImage();

    response.hasRefinedPeak = true;
    widget.setSpatialResponse(response);
    QCoreApplication::processEvents();
    const QImage neutral = widget.grab().toImage();
    const auto logicalPixelColor = [](const QImage &image,
                                      double x,
                                      double y) {
        const double ratio = image.devicePixelRatio();
        return image.pixelColor(qRound(x * ratio),
                                qRound(y * ratio));
    };
    int shoulderX = -1;
    int closestShoulderHue = 241;
    for (int x = 240; x < 560; ++x) {
        const int baseHue =
            logicalPixelColor(withoutRefinedPeakImage,
                              x,
                              180).hsvHue();
        const int refinedHue =
            logicalPixelColor(neutral, x, 180).hsvHue();
        if (baseHue >= 230
            && refinedHue >= 40
            && refinedHue <= 180
            && std::abs(refinedHue - 110)
                < std::abs(closestShoulderHue - 110)) {
            shoulderX = x;
            closestShoulderHue = refinedHue;
        }
    }
    QVERIFY2(
        shoulderX >= 0,
        "refined peak did not create an isolated shoulder");
    const QColor neutralShoulder =
        logicalPixelColor(neutral, shoulderX, 180);

    widget.setHeatmapFocusExponent(3.0);
    QCoreApplication::processEvents();
    const QImage focused = widget.grab().toImage();
    const QColor focusedShoulder =
        logicalPixelColor(focused, shoulderX, 180);

    QVERIFY2(
        focusedShoulder.hsvHue()
            > neutralShoulder.hsvHue() + 40,
        qPrintable(QStringLiteral(
            "neutral refined hue=%1, focused refined hue=%2")
                       .arg(neutralShoulder.hsvHue())
                       .arg(focusedShoulder.hsvHue())));
}

void DashboardTest::liveHeatmapRejectsStaleGeneration()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    widget.setExpectedSpatialResponseGeneration(2);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 4;
    response.rows = 3;
    response.normalizedValues.fill(0.0f, 12);
    response.normalizedValues[5] = 1.0f;
    response.normalizedValues[6] = 1.0f;
    response.generation = 1;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();
    const QImage staleImage =
        widget.grab().toImage();
    const QColor staleCenter =
        staleImage.pixelColor(
            staleImage.width() / 2,
            staleImage.height() / 2);
    QVERIFY(staleCenter.red() < 40
            && staleCenter.green() < 40
            && staleCenter.blue() < 40);

    response.generation = 2;
    widget.setSpatialResponse(response);
    QCoreApplication::processEvents();
    const QImage currentImage =
        widget.grab().toImage();
    const QColor currentCenter =
        currentImage.pixelColor(
            currentImage.width() / 2,
            currentImage.height() / 2);
    QVERIFY(currentCenter.red() > 200);
}

void DashboardTest::liveHeatmapRejectsResponseWhileInactive()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    widget.setSpatialResponseActive(false);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 2;
    response.rows = 1;
    response.normalizedValues = {1.0f, 1.0f};
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();
    const QColor inactiveCenter =
        widget.grab().toImage().pixelColor(320, 180);
    QVERIFY(inactiveCenter.red() < 40
            && inactiveCenter.green() < 40
            && inactiveCenter.blue() < 40);

    widget.setSpatialResponseActive(true);
    widget.setSpatialResponse(response);
    QCoreApplication::processEvents();
    const QColor activeCenter =
        widget.grab().toImage().pixelColor(320, 180);
    QVERIFY(activeCenter.red() > 200);
}

void DashboardTest::liveHeatmapProjectsAngularAxesWithCameraRoll()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    CameraViewSettings camera;
    camera.horizontalFovDegrees = 90.0;
    camera.verticalFovDegrees = 60.0;
    camera.rollDegrees = 45.0;
    widget.setCameraView(camera);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 4;
    response.rows = 3;
    response.normalizedValues.fill(0.0f, 12);
    response.normalizedValues[0] = 1.0f;
    response.reliability = 0.9;
    response.hasRefinedPeak = true;
    response.refinedPeak = {0.0, 0.0};
    response.azimuthStandardDeviationDegrees = 6.0;
    response.elevationStandardDeviationDegrees = 1.5;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();

    SoundSourceDirection centerDirection;
    SoundSourceDirection azimuthOffsetDirection;
    azimuthOffsetDirection.azimuthDegrees = 6.0;
    const ProjectionResult center =
        projectDirection(centerDirection, camera);
    const ProjectionResult azimuthOffset =
        projectDirection(azimuthOffsetDirection, camera);
    QVERIFY(center.valid && center.inView);
    QVERIFY(azimuthOffset.valid && azimuthOffset.inView);
    const QPointF centerPixel(
        center.normalizedPoint.x() * widget.width(),
        center.normalizedPoint.y() * widget.height());
    const QPointF azimuthBasis(
        (azimuthOffset.normalizedPoint.x()
         - center.normalizedPoint.x()) * widget.width(),
        (azimuthOffset.normalizedPoint.y()
         - center.normalizedPoint.y()) * widget.height());
    const QPointF alongAzimuth =
        centerPixel + 0.8 * azimuthBasis;
    const QPointF perpendicular =
        centerPixel + 0.8 * QPointF(
            -azimuthBasis.y(), azimuthBasis.x());

    const QImage rendered = widget.grab().toImage();
    const double imageScaleX =
        rendered.width()
        / static_cast<double>(widget.width());
    const double imageScaleY =
        rendered.height()
        / static_cast<double>(widget.height());
    const QColor alongColor = rendered.pixelColor(
        qRound(alongAzimuth.x() * imageScaleX),
        qRound(alongAzimuth.y() * imageScaleY));
    const QColor perpendicularColor = rendered.pixelColor(
        qRound(perpendicular.x() * imageScaleX),
        qRound(perpendicular.y() * imageScaleY));
    QVERIFY2(alongColor.red() > perpendicularColor.red() + 80,
             qPrintable(QStringLiteral(
                 "along=(%1,%2,%3), perpendicular=(%4,%5,%6)")
                 .arg(alongColor.red())
                 .arg(alongColor.green())
                 .arg(alongColor.blue())
                 .arg(perpendicularColor.red())
                 .arg(perpendicularColor.green())
                 .arg(perpendicularColor.blue())));
}

void DashboardTest::liveHeatmapRendersCorrelatedHessianShape()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    CameraViewSettings camera;
    camera.horizontalFovDegrees = 90.0;
    camera.verticalFovDegrees = 60.0;
    widget.setCameraView(camera);

    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 4;
    response.rows = 3;
    response.normalizedValues.fill(0.0f, 12);
    response.normalizedValues[0] = 1.0f;
    response.reliability = 0.9;
    response.hasRefinedPeak = true;
    response.refinedPeak = {0.0, 0.0};
    response.azimuthStandardDeviationDegrees = 4.0;
    response.elevationStandardDeviationDegrees = 4.0;
    response.azimuthElevationCorrelation = 0.8;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();

    SoundSourceDirection centerDirection;
    SoundSourceDirection azimuthOffsetDirection;
    SoundSourceDirection elevationOffsetDirection;
    azimuthOffsetDirection.azimuthDegrees = 4.0;
    elevationOffsetDirection.elevationDegrees = 4.0;
    const ProjectionResult center =
        projectDirection(centerDirection, camera);
    const ProjectionResult azimuthOffset =
        projectDirection(azimuthOffsetDirection, camera);
    const ProjectionResult elevationOffset =
        projectDirection(elevationOffsetDirection, camera);
    QVERIFY(center.valid && azimuthOffset.valid
            && elevationOffset.valid);
    const QPointF centerPixel(
        center.normalizedPoint.x() * widget.width(),
        center.normalizedPoint.y() * widget.height());
    const QPointF azimuthBasis(
        (azimuthOffset.normalizedPoint.x()
         - center.normalizedPoint.x()) * widget.width(),
        (azimuthOffset.normalizedPoint.y()
         - center.normalizedPoint.y()) * widget.height());
    const QPointF elevationBasis(
        (elevationOffset.normalizedPoint.x()
         - center.normalizedPoint.x()) * widget.width(),
        (elevationOffset.normalizedPoint.y()
         - center.normalizedPoint.y()) * widget.height());
    const QPointF correlated =
        centerPixel + 0.7 * (
            azimuthBasis + elevationBasis);
    const QPointF antiCorrelated =
        centerPixel + 0.7 * (
            azimuthBasis - elevationBasis);

    const QImage rendered = widget.grab().toImage();
    const double imageScaleX =
        rendered.width()
        / static_cast<double>(widget.width());
    const double imageScaleY =
        rendered.height()
        / static_cast<double>(widget.height());
    const QColor correlatedColor = rendered.pixelColor(
        qRound(correlated.x() * imageScaleX),
        qRound(correlated.y() * imageScaleY));
    const QColor antiCorrelatedColor = rendered.pixelColor(
        qRound(antiCorrelated.x() * imageScaleX),
        qRound(antiCorrelated.y() * imageScaleY));
    QVERIFY2(correlatedColor.red()
                 > antiCorrelatedColor.red() + 80,
             qPrintable(QStringLiteral(
                 "correlated=(%1,%2,%3), anti=(%4,%5,%6)")
                 .arg(correlatedColor.red())
                 .arg(correlatedColor.green())
                 .arg(correlatedColor.blue())
                 .arg(antiCorrelatedColor.red())
                 .arg(antiCorrelatedColor.green())
                 .arg(antiCorrelatedColor.blue())));
}

void DashboardTest::liveHeatmapCachesUnchangedResponse()
{
    LiveLocalizationView widget;
    widget.resize(640, 360);
    QImage frame(640, 360, QImage::Format_RGB32);
    frame.fill(Qt::black);
    widget.setFrame(frame);
    widget.setDisplayMode(QStringLiteral("heatmap"));
    widget.setHeatmapOpacity(1.0);
    LiveSpatialResponse response;
    response.trustedDirection = true;
    response.columns = 64;
    response.rows = 36;
    response.normalizedValues.fill(0.2f, 64 * 36);
    response.normalizedValues[18 * 64 + 32] = 1.0f;
    response.reliability = 0.9;
    response.hasRefinedPeak = true;
    response.refinedPeak = {0.0, 0.0};
    response.azimuthStandardDeviationDegrees = 1.0;
    response.elevationStandardDeviationDegrees = 1.0;
    widget.setSpatialResponse(response);
    widget.show();
    QCoreApplication::processEvents();
    widget.grab();

    QElapsedTimer elapsed;
    elapsed.start();
    for (int iteration = 0; iteration < 30; ++iteration) {
        widget.grab();
    }
    const qint64 milliseconds = elapsed.elapsed();
    qInfo() << "30 cached 640x360 heatmap paints:"
            << milliseconds << "ms";
    QVERIFY2(milliseconds <= 250,
             qPrintable(QStringLiteral(
                 "cached heatmap paints took %1 ms")
                 .arg(milliseconds)));
}

void DashboardTest::powerSpectrumWidgetStoresRealtimeSeries()
{
    PowerSpectrumWidget widget;
    const QVector<float> spectrum {-120.0f, -30.0f, -6.0f};
    widget.setSpectrum(QStringLiteral("增强 A"), spectrum, 48000);
    QCOMPARE(widget.sourceName(), QStringLiteral("增强 A"));
    QCOMPARE(widget.spectrum(), spectrum);
    QCOMPARE(widget.sampleRate(), 48000);
}

void DashboardTest::noiseReductionVideoAcceptsOnlyVisibleVideoClicks()
{
    NoiseReductionVideoWidget widget;
    widget.resize(640, 480);
    widget.setFrame(QImage(1600, 900, QImage::Format_RGB32));
    QVERIFY(widget.markersVisible());
    widget.show();

    QSignalSpy clicked(&widget,
                       &NoiseReductionVideoWidget::videoPointClicked);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier,
                      QPoint(240, 195));
    QCOMPARE(clicked.count(), 1);
    const QPointF point = clicked.first().at(0).toPointF();
    QVERIFY(QLineF(point, QPointF(0.375, 0.375)).length() < 0.01);
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier,
                      QPoint(320, 20));
    QCOMPARE(clicked.count(), 1);
}

void DashboardTest::noiseReductionVideoDragsMarkerAndFinishesOnce()
{
    NoiseReductionVideoWidget widget;
    widget.resize(640, 480);
    widget.setFrame(QImage(1600, 900, QImage::Format_RGB32));
    widget.setCameraView({0.0, 0.0, 120.0, 90.0, 0.0});
    widget.setDirectionTargets({0.0, 0.0},
                               {30.0, 0.0},
                               {-30.0, 0.0});
    widget.setCurrentSelection(NoiseDirectionSelection::EnhancedA);
    widget.show();
    QCoreApplication::processEvents();

    QSignalSpy started(
        &widget, &NoiseReductionVideoWidget::directionDragStarted);
    QSignalSpy dragged(
        &widget, &NoiseReductionVideoWidget::directionDragged);
    QSignalSpy finished(
        &widget, &NoiseReductionVideoWidget::directionDragFinished);
    QSignalSpy clicked(
        &widget, &NoiseReductionVideoWidget::videoPointClicked);
    const QPoint start = widget.videoRect().center().toPoint();
    const QPoint end = start + QPoint(60, -20);
    QTest::mousePress(
        &widget, Qt::LeftButton, Qt::NoModifier, start);
    QCOMPARE(started.count(), 1);
    QCOMPARE(clicked.count(), 0);
    QTest::mouseMove(&widget, end);
    QVERIFY(dragged.count() >= 1);
    QCOMPARE(finished.count(), 0);
    QTest::mouseRelease(
        &widget, Qt::LeftButton, Qt::NoModifier, end);
    QCOMPARE(finished.count(), 1);
}

void DashboardTest::noiseReductionVideoDefaultsToAngularWideAngleProjection()
{
    NoiseReductionVideoWidget widget;
    widget.setCameraView({0.0, 0.0, 180.0, 90.0, 0.0});

    QCOMPARE(widget.projectionMode(),
             NoiseDirectionProjectionMode::AngularWideAngle);
    const ScanDirection left =
        widget.unprojectVideoPointForCurrentMode({0.0, 0.5});
    const ScanDirection center =
        widget.unprojectVideoPointForCurrentMode({0.5, 0.5});
    const ScanDirection right =
        widget.unprojectVideoPointForCurrentMode({1.0, 0.5});
    const ScanDirection threeQuarters =
        widget.unprojectVideoPointForCurrentMode({0.75, 0.5});
    QVERIFY(qAbs(left.azimuthDegrees + 90.0) < 0.01);
    QVERIFY(qAbs(center.azimuthDegrees) < 0.01);
    QVERIFY(qAbs(right.azimuthDegrees - 90.0) < 0.01);
    QVERIFY(qAbs(threeQuarters.azimuthDegrees - 45.0) < 0.01);
}

void DashboardTest::
    noiseReductionVideoUsesPinholeProjectionAndUnprojection()
{
    NoiseReductionVideoWidget widget;
    widget.resize(640, 480);
    widget.setFrame(QImage(1600, 900, QImage::Format_RGB32));
    const CameraViewSettings camera {18.0, -10.0, 100.0, 70.0, 22.0};
    const SoundSourceDirection direction {37.0, -2.0};
    const ProjectionResult projected = projectDirection(direction, camera);
    QVERIFY(projected.valid);
    QVERIFY(projected.inView);
    const DirectionControlMapping mapping;
    QVERIFY(mapping.isValid());
    widget.setControlMapping(mapping);
    widget.setCameraView(camera);
    widget.setDirectionTargets({direction.azimuthDegrees,
                                direction.elevationDegrees},
                               {-30.0, 0.0},
                               {30.0, 0.0});
    widget.setProjectionMode(
        NoiseDirectionProjectionMode::CalibratedPinhole);
    widget.show();
    QCoreApplication::processEvents();

    QCOMPARE(widget.projectionMode(),
             NoiseDirectionProjectionMode::CalibratedPinhole);
    const ScanDirection restored =
        widget.unprojectVideoPointForCurrentMode(projected.normalizedPoint);
    QVERIFY(qAbs(restored.azimuthDegrees - direction.azimuthDegrees) < 0.01);
    QVERIFY(qAbs(restored.elevationDegrees - direction.elevationDegrees) < 0.01);

    const QRectF video = widget.videoRect();
    QSignalSpy clicked(&widget,
                       &NoiseReductionVideoWidget::videoPointClicked);
    const QPoint click(
        qRound(video.left() + projected.normalizedPoint.x() * video.width()),
        qRound(video.top() + projected.normalizedPoint.y() * video.height()));
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, click);
    QCOMPARE(clicked.count(), 0);

    widget.setDirectionTargets({-70.0, 20.0},
                               {-30.0, 0.0},
                               {30.0, 0.0});
    QCoreApplication::processEvents();
    const QPoint freeClick = widget.videoRect().center().toPoint();
    QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, freeClick);
    QCOMPARE(clicked.count(), 1);
    const ScanDirection clickedDirection =
        widget.unprojectVideoPointForCurrentMode(
            clicked.first().at(0).toPointF());
    const ScanDirection expectedClickDirection =
        unprojectVideoPoint({0.5, 0.5}, camera);
    QVERIFY(qAbs(clickedDirection.azimuthDegrees
                 - expectedClickDirection.azimuthDegrees)
            < 0.01);
    QVERIFY(qAbs(clickedDirection.elevationDegrees
                 - expectedClickDirection.elevationDegrees)
            < 0.01);
}

void DashboardTest::liveCalibrationTableAdaptsToStyleChanges()
{
    AppSettings settings;
    LiveLocalizationView sharedView;
    LiveLocalizationPage page(&settings, &sharedView);
    page.setDeveloperMode(true);
    page.resize(1200, 560);
    page.show();

    auto *tabs = page.findChild<QTabWidget *>(
        QStringLiteral("localizationDeveloperTabs"));
    auto *calibrationTab = page.findChild<QWidget *>(
        QStringLiteral("liveLocalizationCalibrationTab"));
    auto *samples = page.findChild<QTableWidget *>(
        QStringLiteral("calibrationSamplesTable"));
    QVERIFY(tabs != nullptr);
    QVERIFY(calibrationTab != nullptr);
    QVERIFY(samples != nullptr);
    tabs->setCurrentWidget(calibrationTab);

    page.setStyleSheet(QStringLiteral(
        "QTableWidget { font-size: 24px; }"
        "QHeaderView::section { padding: 12px; }"));
    samples->resizeRowsToContents();
    QCoreApplication::processEvents();

    int requiredRowsHeight = 0;
    for (int row = 0; row < samples->rowCount(); ++row) {
        requiredRowsHeight += samples->rowHeight(row);
    }
    QVERIFY2(
        samples->viewport()->height()
            >= requiredRowsHeight,
        qPrintable(QStringLiteral(
            "viewport=%1, rows=%2, table=%3")
                       .arg(samples->viewport()->height())
                       .arg(requiredRowsHeight)
                       .arg(samples->height())));
    QCOMPARE(samples->verticalScrollBar()->maximum(), 0);
}

void DashboardTest::liveLocalizationTrustThresholdIsAdjustable()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(
        QStringLiteral("settings.ini"));
    AppSettings settings(path);
    LiveLocalizationView sharedView;
    LiveLocalizationPage page(&settings, &sharedView);
    page.setDeveloperMode(true);
    page.resize(1200, 700);
    page.show();
    QCoreApplication::processEvents();

    auto *threshold = page.findChild<QDoubleSpinBox *>(
        QStringLiteral("liveLocalizationConfidenceSpin"));
    auto *label = page.findChild<QLabel *>(
        QStringLiteral("liveLocalizationConfidenceLabel"));
    QVERIFY(threshold != nullptr);
    QVERIFY(label != nullptr);
    QCOMPARE(label->text(), QStringLiteral("可信判定阈值"));
    QCOMPARE(threshold->value(), 0.40);
    QCOMPARE(threshold->minimum(), 0.0);
    QCOMPARE(threshold->maximum(), 1.0);
    QCOMPARE(threshold->decimals(), 2);
    QCOMPARE(threshold->singleStep(), 0.02);
    QVERIFY(threshold->toolTip().contains(
        QStringLiteral("越低")));
    QVERIFY(threshold->toolTip().contains(
        QStringLiteral("误报")));

    threshold->setFocus();
    const QPointF local = threshold->rect().center();
    const QPointF global = threshold->mapToGlobal(
        threshold->rect().center());
    QWheelEvent wheel(local,
                      global,
                      QPoint(),
                      QPoint(0, 120),
                      Qt::NoButton,
                      Qt::NoModifier,
                      Qt::ScrollUpdate,
                      false);
    QCoreApplication::sendEvent(threshold, &wheel);
    QCOMPARE(threshold->value(), 0.40);

    QSignalSpy gridChanged(
        &page,
        &LiveLocalizationPage::spatialGridRequested);
    page.setVideoFrame(
        QImage(640, 360, QImage::Format_RGB32), 0, 0);
    QVERIFY(!gridChanged.isEmpty());
    const quint64 previousGeneration =
        gridChanged.last().at(1).toULongLong();
    gridChanged.clear();
    QSignalSpy reconfigured(
        &page,
        &LiveLocalizationPage::configureWorkerRequested);
    threshold->setValue(0.36);
    QCOMPARE(reconfigured.count(), 1);
    QCOMPARE(gridChanged.count(), 1);
    QVERIFY(gridChanged.first().at(1).toULongLong()
            > previousGeneration);
    QCOMPARE(settings.liveLocalization().confidenceThreshold,
             0.36);
    QSettings raw(path, QSettings::IniFormat);
    QCOMPARE(raw.value(QStringLiteral(
                 "liveLocalization/trustedSourceThreshold"))
                 .toDouble(),
             0.36);
}

void DashboardTest::
liveLocalizationConfigurationStartsNewGeneration()
{
    AppSettings settings;
    LiveLocalizationView sharedView;
    LiveLocalizationPage page(&settings, &sharedView);
    page.setDeveloperMode(true);
    QSignalSpy gridChanged(
        &page,
        &LiveLocalizationPage::spatialGridRequested);
    page.setVideoFrame(
        QImage(640, 360, QImage::Format_RGB32), 0, 0);
    QVERIFY(!gridChanged.isEmpty());
    const quint64 initialGeneration =
        gridChanged.last().at(1).toULongLong();

    auto *updateInterval = page.findChild<QSpinBox *>(
        QStringLiteral("liveLocalizationUpdateIntervalSpin"));
    auto *confidence = page.findChild<QDoubleSpinBox *>(
        QStringLiteral("liveLocalizationConfidenceSpin"));
    QVERIFY(updateInterval != nullptr);
    QVERIFY(confidence != nullptr);

    updateInterval->setValue(
        updateInterval->value() + 20);
    QVERIFY(gridChanged.last().at(1).toULongLong()
            > initialGeneration);
    const quint64 updateGeneration =
        gridChanged.last().at(1).toULongLong();

    confidence->setValue(
        std::min(1.0, confidence->value() + 0.1));
    QVERIFY(gridChanged.last().at(1).toULongLong()
            > updateGeneration);
    const quint64 confidenceGeneration =
        gridChanged.last().at(1).toULongLong();

    page.setActive(true);
    QVERIFY(gridChanged.last().at(1).toULongLong()
            > confidenceGeneration);
    const quint64 activeGeneration =
        gridChanged.last().at(1).toULongLong();
    page.setActive(false);
    QVERIFY(gridChanged.last().at(1).toULongLong()
            > activeGeneration);
}

void DashboardTest::liveLocalizationPageLoadsCalibrationProfile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AppSettings settings(directory.filePath(QStringLiteral("settings.ini")));
    LiveLocalizationView sharedView;
    LiveLocalizationPage page(&settings, &sharedView);
    page.setDeveloperMode(true);

    VideoCalibrationProfile profile;
    profile.camera.centerAzimuthDegrees = 12.0;
    profile.camera.centerElevationDegrees = -4.0;
    profile.camera.horizontalFovDegrees = 82.0;
    profile.camera.verticalFovDegrees = 56.0;
    profile.camera.rollDegrees = 3.0;
    profile.referenceVideoSize = {1920, 1080};
    profile.calibrationRmsPixels = 2.5;
    profile.savedAtUtc = QDateTime::currentDateTimeUtc();
    profile.samples = {
        {{-20.0, 10.0}, {0.1, 0.2}, 0.8, 1.2},
        {{20.0, 10.0}, {0.9, 0.2}, 0.82, 1.1},
        {{20.0, -10.0}, {0.9, 0.8}, 0.9, 1.0},
        {{-20.0, -10.0}, {0.1, 0.8}, 0.88, 1.3},
    };
    const QString path = directory.filePath(QStringLiteral("profile.json"));
    QString error;
    QVERIFY2(VideoCalibrationProfileStore::save(path, profile, &error),
             qPrintable(error));
    QVERIFY2(page.loadCalibrationProfile(path, &error), qPrintable(error));

    const LiveLocalizationSettings loaded = settings.liveLocalization();
    QCOMPARE(loaded.camera, profile.camera);
    QCOMPARE(loaded.calibrationSamples, profile.samples);
    QCOMPARE(loaded.calibrationReferenceVideoSize, profile.referenceVideoSize);
    auto *samples = page.findChild<QTableWidget *>(
        QStringLiteral("calibrationSamplesTable"));
    QVERIFY(samples != nullptr);
    QVERIFY(samples->item(0, 1) != nullptr);
    QVERIFY(samples->item(0, 1)->text() != QStringLiteral("--"));
}

void DashboardTest::uiThemeProvidesDistinctPalettes()
{
    QCOMPARE(uiThemeFromName(QStringLiteral("dark")), UiTheme::Dark);
    QCOMPARE(uiThemeFromName(QStringLiteral("invalid")), UiTheme::Light);
    QVERIFY(paletteForUiTheme(UiTheme::Light).color(QPalette::Window)
            != paletteForUiTheme(UiTheme::Dark).color(QPalette::Window));
    QVERIFY(!styleSheetForUiTheme(UiTheme::Dark).isEmpty());
    QVERIFY(!styleSheetForUiTheme(UiTheme::Light).contains(QStringLiteral("palette(disabled")));
    QVERIFY(!styleSheetForUiTheme(UiTheme::Dark).contains(QStringLiteral("palette(disabled")));
}

void DashboardTest::themeSwitchKeepsWorkspaceTypographyAndGeometry()
{
    const QFont original = QApplication::font();
    const auto restoreFont = qScopeGuard([&] { QApplication::setFont(original); });
    QFont systemFont = original;
    systemFont.setPointSizeF(9);
    QApplication::setFont(systemFont);
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    auto *marker = window.findChild<QComboBox *>(QStringLiteral("directionTargetCombo"));
    auto *toggle = window.findChild<QAction *>(QStringLiteral("darkModeAction"));
    QVERIFY(marker && toggle);
    const qreal pointSize = QApplication::font().pointSizeF();
    const QRect field = marker->geometry();
    for (int i = 0; i < 2; ++i) {
        QCOMPARE(marker->font().pointSizeF(), pointSize);
        toggle->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(marker->geometry(), field);
    }
}

void DashboardTest::horizontalSliderHandlesRemainRoundAndInsideTheWidget()
{
    const QPalette originalPalette = qApp->palette();
    const auto restorePalette = qScopeGuard([&] { qApp->setPalette(originalPalette); });
    for (UiTheme theme : {UiTheme::Light, UiTheme::Dark}) {
        const QPalette palette = paletteForUiTheme(theme);
        qApp->setPalette(palette);
        QSlider slider(Qt::Horizontal);
        slider.setStyleSheet(styleSheetForUiTheme(theme));
        slider.ensurePolished();
        slider.resize(180, slider.sizeHint().height());
        for (int value : {slider.minimum(), 50, slider.maximum()}) {
            slider.setValue(value);
            QStyleOptionSlider option;
            option.initFrom(&slider);
            option.orientation = slider.orientation();
            option.state |= QStyle::State_Horizontal;
            option.minimum = slider.minimum();
            option.maximum = slider.maximum();
            option.sliderValue = option.sliderPosition = value;
            const QRect handle = slider.style()->subControlRect(
                QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, &slider);
            QCOMPARE(handle.width(), handle.height());
            QVERIFY(slider.rect().adjusted(1, 1, -1, -1).contains(handle));

            for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
                QImage image(slider.size() * scale, QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(scale);
                image.fill(Qt::transparent);
                slider.render(&image);
                const int x = qRound(handle.center().x() * scale);
                const QColor accent = palette.color(QPalette::Highlight);
                const int top = qFloor((handle.top() + 1) * scale);
                const int bottom = qFloor(handle.bottom() * scale);
                QCOMPARE(image.pixelColor(x, top), accent);
                QCOMPARE(image.pixelColor(x, bottom), accent);
            }
        }
    }
}

void DashboardTest::formatsAdaptiveByteUnits()
{
    QCOMPARE(formatByteSize(0), QStringLiteral("0 B"));
    QCOMPARE(formatByteSize(1023), QStringLiteral("1023 B"));
    QCOMPARE(formatByteSize(1024), QStringLiteral("1 KiB"));
    QCOMPARE(formatByteSize(1536), QStringLiteral("1.5 KiB"));
    QCOMPARE(formatByteSize(1024 * 1024 - 1), QStringLiteral("1 MiB"));
    QCOMPARE(formatByteSize(5ULL * 1024 * 1024), QStringLiteral("5 MiB"));
    QCOMPARE(formatByteSize(3ULL * 1024 * 1024 * 1024), QStringLiteral("3 GiB"));
    QCOMPARE(formatByteRate(1536.0), QStringLiteral("1.5 KiB/s"));
    QCOMPARE(formatByteRate(-1.0), QStringLiteral("0 B/s"));
    QCOMPARE(formatByteRate(std::numeric_limits<double>::quiet_NaN()), QStringLiteral("0 B/s"));
    QCOMPARE(formatByteRate(std::numeric_limits<double>::infinity()), QStringLiteral("0 B/s"));
}

void DashboardTest::developerSliderDefaultsApplyOnDoubleClickAndSurviveRestart()
{
    AppSettings store;
    const SliderDefaults defaults{-10.45, {83, 51}, 135, 3.75};
    {
        MainWindow window;
        window.show();
        auto *access = window.findChild<DeveloperAccess *>();
        auto *action = window.findChild<QAction *>(QStringLiteral("sliderDefaultsAction"));
        auto *gain = window.findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
        auto *outline = window.findChild<QSlider *>(QStringLiteral("beamOutlineScaleSlider"));
        auto *workspace = window.findChild<NoiseReductionPage *>();
        QVERIFY(access && action && gain && outline && workspace);
        QVERIFY(!action->isVisible());
        // Exercise the workspace response to a successful login without relying on machine credentials.
        emit access->unlockedChanged(true);
        QVERIFY(action->isVisible());
        gain->setValue(-1850);
        outline->setValue(75);
        const auto currentGrid = store.liveLocalization();
        for (bool save : {false, true}) {
            action->trigger();
            auto *dialog = window.findChild<QDialog *>(QStringLiteral("sliderDefaultsDialog"));
            QVERIFY(dialog && dialog->isVisible());
            auto *gainInput = dialog->findChild<QDoubleSpinBox *>(QStringLiteral("defaultMonitorGain"));
            auto *referenceInput = dialog->findChild<QDoubleSpinBox *>(QStringLiteral("defaultExternalReferenceGain"));
            auto *columns = dialog->findChild<QSpinBox *>(QStringLiteral("defaultGridColumns"));
            auto *rows = dialog->findChild<QSpinBox *>(QStringLiteral("defaultGridRows"));
            auto *outlineInput = dialog->findChild<QSpinBox *>(QStringLiteral("defaultBeamOutline"));
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(gainInput && referenceInput && columns && rows && outlineInput && buttons);
            QCOMPARE(gainInput->value(), SliderDefaults{}.monitorGainDb);
            gainInput->setValue(defaults.monitorGainDb);
            QCOMPARE(referenceInput->value(), SliderDefaults{}.externalReferenceGainDb);
            referenceInput->setValue(defaults.externalReferenceGainDb);
            columns->setValue(defaults.localizationGrid.width());
            rows->setValue(defaults.localizationGrid.height());
            outlineInput->setValue(defaults.beamOutlineScalePercent);
            if (save) {
                QTest::keyClick(outlineInput, Qt::Key_Return);
            } else {
                QTest::keyClick(dialog, Qt::Key_Escape);
            }
            QTRY_VERIFY(!window.findChild<QDialog *>(QStringLiteral("sliderDefaultsDialog")));
            QCOMPARE(store.sliderDefaults(), save ? defaults : SliderDefaults{});
        }
        QCOMPARE(gain->value(), -1850);
        QCOMPARE(outline->value(), 75);
        QCOMPARE(store.liveLocalization(), currentGrid);
        workspace->functionTabs()->setCurrentIndex(1);
        QVERIFY(outline->isVisible());
        auto *reference = window.findChild<QSlider *>(QStringLiteral("externalReferenceGain"));
        QVERIFY(reference && reference->isVisible());
        QCOMPARE(reference->value(), 0);
        QTest::mouseDClick(reference, Qt::LeftButton);
        QCOMPARE(reference->value(), 375);
        QCOMPARE(store.noiseReduction().externalReferenceGainDb, defaults.externalReferenceGainDb);
        QTest::mouseDClick(outline, Qt::LeftButton);
        QCOMPARE(outline->value(), 135);
        QCOMPARE(store.noiseReduction().beamOutlineScalePercent, 135);
        emit access->unlockedChanged(false);
        QVERIFY(!action->isVisible());
        auto *source = workspace->findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
        QVERIFY(source);
        QCOMPARE(workspace->currentSettings().monitorSource, NoiseSignalSource::Denoised);
        QTest::mouseDClick(gain, Qt::LeftButton);
        QCOMPARE(gain->value(), 0);
        source->setCurrentIndex(source->findData(int(NoiseSignalSource::EnhancedA)));
        QTest::mouseDClick(gain, Qt::LeftButton);
        QCOMPARE(gain->value(), -1045);
        QCOMPARE(store.noiseReduction().monitorGainDb, defaults.monitorGainDb);
        gain->setValue(250);
    }
    MainWindow reopened;
    reopened.show();
    auto *gain = reopened.findChild<QSlider *>(QStringLiteral("monitorGainSlider"));
    QCOMPARE(gain->value(), 250);
    QTest::keyClick(gain, Qt::Key_Home);
    QCOMPARE(gain->value(), gain->minimum());
    QTest::keyClick(gain, Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(gain->value(), -1045);
    auto *tabs = reopened.findChild<QTabWidget *>(QStringLiteral("functionTabs"));
    tabs->setCurrentIndex(2);
    auto *grid = reopened.findChild<QSlider *>(QStringLiteral("localizationSpeedSlider"));
    QTest::keyClick(grid, Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(store.liveLocalization().heatmapGridColumns, 83);
    QCOMPARE(store.liveLocalization().heatmapGridRows, 51);
}

QTEST_MAIN(DashboardTest)
#include "test_dashboard.moc"
