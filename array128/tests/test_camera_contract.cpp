#include "cameraprofile.h"
#include "mainwindow.h"
#include "videosource.h"
#include "analysis/cameraviewcalibrator.h"
#include "analysis/directionprojection.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUdpSocket>
#include <QtEndian>
#include <limits>

using namespace MicArray;
using namespace MicArray::Array128;

namespace {
CameraProfile profileFor(const QByteArray &deviceId)
{
    CameraProfile profile;
    profile.camera = {0, 0, 90, 60, 0}; profile.referenceSize = {1280, 720};
    profile.sourceTransport = "qt_camera"; profile.sourceDeviceId = deviceId;
    for (const auto &direction : {ScanDirection {-25, -15}, ScanDirection {25, -15},
                                  ScanDirection {-25, 15}, ScanDirection {25, 15}}) {
        SoundSourceDirection source; source.azimuthDegrees = direction.azimuthDegrees; source.elevationDegrees = direction.elevationDegrees;
        profile.samples.append({direction, projectDirection(source, profile.camera).normalizedPoint, .8, 1.0});
    }
    return profile;
}

QByteArray videoDatagram(quint32 stream, quint32 frame, bool complete = true)
{
    QByteArray data(48, 0);
    data.replace(0, 8, QByteArray::fromHex(complete ? "4d56303101300103" : "4d56303101300101"));
    qToBigEndian<quint32>(stream, data.data() + 8); qToBigEndian<quint32>(frame, data.data() + 12);
    qToBigEndian<quint16>(2, data.data() + 24); qToBigEndian<quint16>(1, data.data() + 26);
    qToBigEndian<quint16>(4, data.data() + 28); qToBigEndian<quint16>(complete ? 4 : 2, data.data() + 30);
    qToBigEndian<quint32>(4, data.data() + 36);
    data.append(QByteArray::fromHex(complete ? "f80007e0" : "f800"));
    return data;
}
}

class CameraContractTest final : public QObject
{
    Q_OBJECT
private slots:
    void pendingDvpNeverOpensOrFuses()
    {
        VideoSourceContract source;
        QVERIFY(source.captureError().contains("M128"));
        QVERIFY(!source.fusionError(profileFor("unrelated-local-device")).isEmpty());
        source.transport = "unknown";
        QVERIFY(!source.captureError().isEmpty());
    }

    void bindingRequiresIdentityExactResolutionAndFourPoints()
    {
        VideoSourceContract source {"qt_camera", QByteArray("camera-A"), {1280, 720}};
        auto profile = profileFor("camera-A");
        QVERIFY(source.fusionError(profile).isEmpty());
        source.deviceId = "camera-B"; QVERIFY(!source.fusionError(profile).isEmpty());
        source.deviceId = "camera-A"; source.frameSize = {1920, 1080};
        QVERIFY(!source.fusionError(profile).isEmpty()); // same aspect ratio still rejects changed crop/mode
        source.frameSize = {1280, 720}; profile.samples.removeLast();
        QVERIFY(!source.fusionError(profile).isEmpty());
        profile = profileFor("camera-A"); profile.sourceDeviceId.clear();
        QVERIFY(!source.fusionError(profile).isEmpty());
        source.deviceId.clear(); QVERIFY(!source.captureError().isEmpty());
    }

    void configuredDvpNeedsCompleteFrameAndMatchingStreamIdentity()
    {
        VideoSourceContract source;
        source.bridgeConfigured = true;
        QVERIFY(source.captureError().isEmpty());
        auto profile = profileFor("udp://127.0.0.1:25002/7"); profile.sourceTransport = "fpga_dvp_bridge";
        QVERIFY(!source.fusionError(profile).isEmpty());
        source.deviceId = "udp://127.0.0.1:25002/7"; source.frameSize = {1280, 720};
        QVERIFY(source.fusionError(profile).isEmpty());
        source.deviceId = "udp://127.0.0.1:25002/8";
        QVERIFY(!source.fusionError(profile).isEmpty());
        CameraProfile restored; QString error;
        QVERIFY(CameraProfile::load(profile.json(), &restored, &error));
        QCOMPARE(restored.sourceTransport, QString("fpga_dvp_bridge"));
    }

    void v3RoundTripAndAtomicRejection()
    {
        const auto original = profileFor(QByteArray("camera-\0identity", 16));
        CameraProfile restored; QString error;
        QVERIFY(CameraProfile::load(original.json(), &restored, &error));
        QCOMPARE(restored.sourceDeviceId, original.sourceDeviceId);
        QCOMPARE(restored.sourceTransport, original.sourceTransport);
        QCOMPARE(restored.referenceSize, original.referenceSize);
        auto object = QJsonDocument::fromJson(original.json()).object();
        auto binding = object["source_binding"].toObject(); binding["device_id_base64"] = "%%%bad%%%";
        object["source_binding"] = binding;
        QVERIFY(!CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
        QCOMPARE(restored.sourceDeviceId, original.sourceDeviceId);
        object = QJsonDocument::fromJson(original.json()).object();
        binding = object["source_binding"].toObject(); binding["transport"] = "guessed_usb_bridge"; object["source_binding"] = binding;
        QVERIFY(!CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
        object = QJsonDocument::fromJson(original.json()).object(); object["samples"] = QJsonArray {};
        QVERIFY(!CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
        object = QJsonDocument::fromJson(original.json()).object(); object.remove("source_binding");
        QVERIFY(!CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
    }

    void legacyProfilesLoadWithoutGrantingLiveBinding()
    {
        auto object = QJsonDocument::fromJson(profileFor("camera-A").json()).object();
        object["format"] = "m128-camera-v2"; // even a spurious v3 field cannot promote legacy data
        CameraProfile restored; QString error;
        QVERIFY(CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
        QVERIFY(restored.sourceDeviceId.isEmpty());
        const VideoSourceContract source {"qt_camera", "camera-A", {1280, 720}};
        QVERIFY(!source.fusionError(restored).isEmpty());
        object["format"] = "m128-camera-v1";
        QVERIFY(CameraProfile::load(QJsonDocument(object).toJson(), &restored, &error));
        QVERIFY(!source.fusionError(restored).isEmpty());
    }

    void invalidFitEvidenceNeverGrantsBinding()
    {
        const auto good = profileFor("camera-A");
        const VideoSourceContract source {"qt_camera", "camera-A", {1280, 720}};
        QVERIFY(good.fitValidationError().isEmpty());
        QVERIFY(source.fusionError(good).isEmpty());
        QVector<CameraProfile> cases;
        auto changed = good; changed.samples.fill(good.samples.first()); cases.append(changed);
        changed = good; changed.samples[0].confidence = 0; cases.append(changed);
        changed = good; changed.samples[0].angularDeviationDegrees = 3.01; cases.append(changed);
        changed = good; changed.camera.horizontalFovDegrees = 20; cases.append(changed);
        changed = good; changed.camera.centerAzimuthDegrees = 30; cases.append(changed);
        changed = good; changed.samples[0].normalizedVideoPoint = {.95, .95}; cases.append(changed);
        for (const auto &invalid : cases) {
            QVERIFY2(!source.fusionError(invalid).isEmpty(), "Manually constructed invalid profile bypassed live gate");
            CameraProfile restored = good; QString error;
            QVERIFY(!CameraProfile::load(invalid.json(), &restored, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(restored.camera, good.camera);
            QCOMPARE(restored.sourceDeviceId, good.sourceDeviceId);
            QVERIFY(source.fusionError(restored).isEmpty()); // failed import is atomic
        }
        changed = good;
        changed.samples[0].confidence = std::numeric_limits<double>::quiet_NaN();
        QVERIFY(!source.fusionError(changed).isEmpty());
        changed = good; QVERIFY(source.fusionError(changed).isEmpty());
        changed.camera.verticalFovDegrees = 10;
        QVERIFY(!source.fusionError(changed).isEmpty()); // numerical mutation cannot reuse cached success
        changed = good; QVERIFY(source.fusionError(changed).isEmpty());
    }

    void acceptedFitRoundTripPreservesExistingErrorGates()
    {
        auto profile = profileFor("camera-A");
        profile.samples[0].normalizedVideoPoint += QPointF(.001, -.002);
        const auto fit = fitCameraView(profile.samples, profile.camera, profile.referenceSize);
        QVERIFY2(fit.valid, qPrintable(fit.error));
        profile.camera = fit.camera;
        QVERIFY2(profile.fitValidationError().isEmpty(), qPrintable(profile.fitValidationError()));
        CameraProfile restored; QString error;
        QVERIFY2(CameraProfile::load(profile.json(), &restored, &error), qPrintable(error));
        QCOMPARE(restored.camera, profile.camera);
        const VideoSourceContract source {"qt_camera", "camera-A", {1280, 720}};
        QVERIFY2(source.fusionError(restored).isEmpty(), qPrintable(source.fusionError(restored)));
    }

    void diagnosticsKeepUnmeasuredTimingAndDistortionUnknown()
    {
        const VideoSourceContract source {"qt_camera", "camera-A", {1280, 720}};
        const auto diagnostic = source.json(profileFor("camera-A"));
        QVERIFY(diagnostic["measured_clock_offset_ms"].isNull());
        QVERIFY(diagnostic["measured_video_latency_ms"].isNull());
        QCOMPARE(diagnostic["timestamp_basis"].toString(), QString("host_arrival_monotonic_approximation"));
        QVERIFY(!diagnostic["hardware_synchronized"].toBool());
        QVERIFY(!diagnostic["distortion_validated"].toBool());
    }

    void unregisteredImageDoesNotSteerAudioTargets()
    {
        FieldView view; view.resize(640, 360);
        QImage image(640, 360, QImage::Format_RGB888); image.fill(Qt::black); view.setImage(image);
        view.setTargets({{{0, 0}, {-30, 0}, {30, 0}}}, true, 0);
        QSignalSpy moved(&view, &FieldView::targetMoved);
        view.show(); QTest::qWait(20);
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(400, 180));
        QVERIFY(moved.isEmpty());
        view.setImageRegistration(true, "Synthetic test binding; not hardware calibration");
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(400, 180));
        QVERIFY(!moved.isEmpty());
        moved.clear(); view.setImageRegistration(false, "Reset after lens change");
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(400, 180));
        QVERIFY(moved.isEmpty());
    }

    void defaultUiDeclaresPendingBoardVideoAndProvidesReset()
    {
        QSettings(QSettings::IniFormat, QSettings::UserScope, "MicArray", "MicArray128Tests").clear();
        MainWindow window;
        const auto transport = window.findChild<QComboBox *>("videoTransport");
        const auto open = window.findChild<QPushButton *>("videoOpenButton");
        const auto reset = window.findChild<QPushButton *>("cameraBindingReset");
        const auto status = window.findChild<QLabel *>("videoSourceStatus");
        const auto cameras = window.findChild<QComboBox *>("videoDevice");
        const auto sourceHeader = window.findChild<QLabel *>("videoSourceHeader");
        QVERIFY(transport); QVERIFY(open); QVERIFY(reset); QVERIFY(status); QVERIFY(cameras); QVERIFY(sourceHeader);
        const auto selectedQtDevice = cameras->currentData();
        QCOMPARE(transport->currentData().toString(), QString("fpga_dvp_bridge"));
        QVERIFY(cameras->isHidden()); QVERIFY(!sourceHeader->isHidden());
        QVERIFY(sourceHeader->text().contains("FPGA / MVID"));
        QTRY_VERIFY(!open->isEnabled());
        QVERIFY(status->text().contains("M128"));
        transport->setCurrentIndex(1);
        QCOMPARE(transport->currentData().toString(), QString("qt_camera"));
        QVERIFY(!cameras->isHidden()); QVERIFY(sourceHeader->isHidden());
        QCOMPARE(cameras->currentData(), selectedQtDevice);
        reset->click();
        transport->setCurrentIndex(0);
        QVERIFY(cameras->isHidden()); QVERIFY(!sourceHeader->isHidden());
        QCOMPARE(cameras->currentData(), selectedQtDevice);
        QTRY_VERIFY(!open->isEnabled());
    }

    void loopbackReceiverFeedsOnlyCompleteFramesToUi()
    {
        QUdpSocket sender, reservation;
        QVERIFY(sender.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)));
        QVERIFY(reservation.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)));
        const auto listenPort = reservation.localPort(); reservation.close();
        MainWindow window; QString error;
        QVERIFY2(window.startMvidLoopback(listenPort, sender.localPort(), &error), qPrintable(error));
        const auto cameras = window.findChild<QComboBox *>("videoDevice");
        const auto sourceHeader = window.findChild<QLabel *>("videoSourceHeader");
        QVERIFY(cameras); QVERIFY(sourceHeader);
        QVERIFY(cameras->isHidden()); QVERIFY(!sourceHeader->isHidden());
        QVERIFY(sourceHeader->text().contains("FPGA / MVID"));
        QVERIFY(!window.pipeline().snapshot().listening); // video test must not start hardware audio
        QTemporaryDir reportDirectory(QDir::currentPath() + "/mvid-ui-report-XXXXXX");
        QVERIFY(reportDirectory.isValid());
        const auto reportPath = reportDirectory.filePath("diagnostics.json");
        const auto diagnostic = [&] {
            window.saveDiagnosticReport(reportPath);
            QFile report(reportPath); if (!report.open(QIODevice::ReadOnly)) return QJsonObject {};
            return QJsonDocument::fromJson(report.readAll()).object()["audiovisual_fusion"].toObject();
        };
        sender.writeDatagram(videoDatagram(7, 1), QHostAddress::LocalHost, listenPort);
        QTRY_COMPARE_WITH_TIMEOUT(diagnostic()["mvid_last_frame"].toObject()["frame_id"].toInt(), 1, 1500);
        auto source = diagnostic()["video_source"].toObject();
        QCOMPARE(QByteArray::fromBase64(source["device_id_base64"].toString().toLatin1()),
            QString("mvid://127.0.0.1:%1/stream/7").arg(sender.localPort()).toUtf8());
        QCOMPARE(source["frame_size"].toArray(), (QJsonArray {2, 1}));
        QTRY_VERIFY(sourceHeader->text().contains(QStringLiteral("流 7")));
        QVERIFY(sourceHeader->toolTip().contains(QString("mvid://127.0.0.1:%1/stream/7").arg(sender.localPort())));
        QVERIFY(cameras->isHidden());
        QVERIFY(!source["calibration_gate"].toString().isEmpty());
        sender.writeDatagram(videoDatagram(7, 2, false), QHostAddress::LocalHost, listenPort);
        QTest::qWait(60);
        QCOMPARE(diagnostic()["mvid_last_frame"].toObject()["frame_id"].toInt(), 1);
        sender.writeDatagram(videoDatagram(8, 1), QHostAddress::LocalHost, listenPort);
        QTRY_COMPARE_WITH_TIMEOUT(diagnostic()["mvid_last_frame"].toObject()["stream_id"].toInt(), 8, 1500);
        QTRY_VERIFY(sourceHeader->text().contains(QStringLiteral("流 8")));
        QVERIFY(!window.pipeline().snapshot().listening);
        window.findChild<QPushButton *>("videoOpenButton")->click();
        QTRY_VERIFY(!diagnostic()["mvid_receiver"].toObject()["active"].toBool());
        QTRY_VERIFY(sourceHeader->text().contains(QStringLiteral("已停止")));
        QVERIFY(cameras->isHidden());
    }
};

int main(int argc, char **argv)
{
    QApplication application(argc, argv);
    application.setApplicationName("MicArrayCameraContractTests");
    // CTest's working directory is the isolated D/E build directory.
    QTemporaryDir settings(QDir::currentPath() + "/camera-contract-settings-XXXXXX");
    if (!settings.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    CameraContractTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_camera_contract.moc"
