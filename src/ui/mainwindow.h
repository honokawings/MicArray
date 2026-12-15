#pragma once

#include "app/appsettings.h"
#include "app/logger.h"
#include "device/deviceclient.h"
#include "media/avsession.h"
#include "ui/uitheme.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QImage>
#include <QMainWindow>

#include <optional>

class QAction;
class QCheckBox;
class QCloseEvent;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QSpinBox;

namespace MicArray {

class DeveloperAccess;
class NoiseReductionPage;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildConnectionPanel();
    void buildSourcePanel();
    void buildDiagnostics();
    void editSliderDefaults();
    void editArrayLevelRange();
    void connectSignals();
    void applyTheme(UiTheme theme);
    void updateConnection(DeviceState state);
    void connectOrDisconnect();
    void updateAddressFeedback();
    void updateSource();
    void updateTransport();
    void toggleRecording();
    void finishRecording();
    void recordingSaved(const QString &error);
    void flushRecording();
    void openSession(const QString &path, bool resumeOnFailure = false);
    void togglePlayback();
    void seekPlayback();
    qint64 timelinePositionMs() const;
    void processFrame(const HostFrame &frame);
    void decodeVideo(const HostFrame &frame);
    void resetProcessing();
    void refreshIndicators();
    void exportDiagnostics(const QString &directory);
    bool offline() const;

    AppSettings m_settings;
    Logger m_logger;
    DeviceClient m_client;
    AvSessionRecorder m_recorder;
    AvSessionPlayer m_player;
    NoiseReductionPage *m_workspace = nullptr;
    DeveloperAccess *m_access = nullptr;
    QAction *m_darkMode = nullptr;
    QComboBox *m_host = nullptr;
    QSpinBox *m_port = nullptr;
    QCheckBox *m_autoReconnect = nullptr;
    QLabel *m_connectionState = nullptr;
    QLabel *m_connectionFeedback = nullptr;
    QPushButton *m_connect = nullptr;
    QComboBox *m_source = nullptr;
    QWidget *m_liveActions = nullptr;
    QWidget *m_offlineActions = nullptr;
    QPushButton *m_record = nullptr;
    QCheckBox *m_recordReference = nullptr;
    QLabel *m_playReference = nullptr;
    quint64 m_referenceToken = 0;
    int m_recordedReferenceFrames = 0;
    int m_recordedArrayFrames = 0;
    QByteArray m_referenceQueue;
    bool m_referencePrimed = false;
    void stopReferenceRecording();
    QPushButton *m_recordIndicator = nullptr;
    QLabel *m_savedNotice = nullptr;
    QLabel *m_recordMessage = nullptr;
    QPushButton *m_reviewRecording = nullptr;
    QPushButton *m_play = nullptr;
    QPushButton *m_open = nullptr;
    bool m_resumeOnOpenFailure = false;
    QWidget *m_transport = nullptr;
    QSlider *m_timeline = nullptr;
    QLabel *m_offlineFile = nullptr;
    QLabel *m_playTime = nullptr;
    QLabel *m_playError = nullptr;
    QWidget *m_diagnostics = nullptr;
    QLabel *m_metrics = nullptr;
    QPlainTextEdit *m_logView = nullptr;
    QPushButton *m_export = nullptr;

    QString m_recordPath;
    QString m_lastRecording;
    QString m_playPath;
    QDateTime m_connectedAt;
    QDateTime m_disconnectedAt;
    QElapsedTimer m_connectionTimer;
    QFutureWatcher<QImage> m_videoDecode;
    bool m_decoding = false;
    quint64 m_generation = 0;
    quint64 m_decodeGeneration = 0;
    quint32 m_videoSeconds = 0;
    quint32 m_videoMicros = 0;
    std::optional<HostFrame> m_nextVideo;
    quint64 m_droppedVideoFrames = 0;
    quint64 m_audioDropsAtConnect = 0;
    quint64 m_previousBytes = 0;
    qint64 m_previousSampleMs = 0;
    double m_peakMbps = 0.0;
};

} // namespace MicArray
