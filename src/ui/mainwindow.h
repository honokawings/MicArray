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
class QSpinBox;
class QStackedWidget;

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

private:
    void buildConnectionPanel();
    void buildSourcePanel();
    void buildDiagnostics();
    void connectSignals();
    void applyTheme(UiTheme theme);
    void updateConnection(DeviceState state);
    void connectOrDisconnect();
    void updateSource();
    void updateTransport();
    void toggleRecording();
    void finishRecording();
    void openSession(const QString &path);
    void togglePlayback();
    void processFrame(const HostFrame &frame);
    void decodeVideo(const HostFrame &frame);
    void resetProcessing();
    void refreshIndicators();
    void exportDiagnostics();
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
    QPushButton *m_connect = nullptr;
    QComboBox *m_source = nullptr;
    QStackedWidget *m_sourceActions = nullptr;
    QPushButton *m_record = nullptr;
    QPushButton *m_recordIndicator = nullptr;
    QLabel *m_recordMessage = nullptr;
    QPushButton *m_reviewRecording = nullptr;
    QPushButton *m_play = nullptr;
    QLabel *m_offlineFile = nullptr;
    QLabel *m_playTime = nullptr;
    QLabel *m_playError = nullptr;
    QWidget *m_diagnostics = nullptr;
    QLabel *m_metrics = nullptr;
    QPlainTextEdit *m_logView = nullptr;

    QString m_recordPath;
    QString m_lastRecording;
    QString m_playPath;
    QDateTime m_connectedAt;
    QElapsedTimer m_connectionTimer;
    QFutureWatcher<QImage> m_videoDecode;
    bool m_decoding = false;
    quint64 m_generation = 0;
    quint64 m_decodeGeneration = 0;
    quint32 m_videoSeconds = 0;
    quint32 m_videoMicros = 0;
    std::optional<HostFrame> m_nextVideo;
    quint64 m_droppedVideoFrames = 0;
    quint64 m_previousBytes = 0;
    qint64 m_previousSampleMs = 0;
    double m_peakMbps = 0.0;
};

} // namespace MicArray
