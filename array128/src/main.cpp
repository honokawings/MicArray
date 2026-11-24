#include "mainwindow.h"
#include "fusionpackagecheck.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <memory>

int main(int argc, char *argv[])
{
    Q_INIT_RESOURCE(reference);
    const bool packageCheck = argc == 3
        && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--verify-fusion-package");
    std::unique_ptr<QCoreApplication> app;
    if (packageCheck)
        app = std::make_unique<QCoreApplication>(argc, argv);
    else
        app = std::make_unique<QApplication>(argc, argv);
    QApplication::setApplicationName("MicArray128");
    QApplication::setOrganizationName("MicArray");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("128 阵列上位机；M128 音频、独立 MVID 开发视频、SYS3 串口及本机相机兼容输入"));
    parser.addHelpOption();
    parser.addOption({"receive", QStringLiteral("启动时开始接收")});
    parser.addOption({"serial-port", QStringLiteral("打开指定 SYS3 串口，只接收，不自动发送命令"), "COMn"});
    parser.addOption({"diagnose-seconds", QStringLiteral("接收指定秒数后导出报告并退出（真实联调）"), "seconds"});
    parser.addOption({"report", QStringLiteral("诊断 JSON 输出路径"), "path"});
    parser.addOption({"capture-array", QStringLiteral("配合定时诊断，录制 128 个独立原始音轨及 UDP 证据到新的子目录"), "directory"});
    parser.addOption({"smoke-seconds", QStringLiteral("仅启动界面，指定秒数后退出；不自动接收或打开摄像头"), "seconds"});
    parser.addOption({"screenshot", QStringLiteral("定时退出前保存界面快照"), "path"});
    parser.addOption({"mvid-loopback-port", QStringLiteral("仅开发联调：监听 127.0.0.1 指定视频端口，需配合来源端口、smoke-seconds 和新 report 路径；不接音频/串口"), "port"});
    parser.addOption({"mvid-loopback-source-port", QStringLiteral("仅接受 127.0.0.1 的指定 MVID 发送方源端口"), "port"});
    parser.addOption({"verify-fusion-package", QStringLiteral("仅校验包内模型/运行库/几何并执行合成输入推理；不启动硬件或修改设置"), "report.json"});
    parser.process(*app);
    if (parser.isSet("smoke-seconds") && qEnvironmentVariableIsSet("M128_FONT")) {
        const int fontId = QFontDatabase::addApplicationFont(qEnvironmentVariable("M128_FONT"));
        const auto families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) QApplication::setFont(QFont(families.first(), 10));
    }
    if (parser.isSet("verify-fusion-package"))
    {
        if (parser.optionNames().size() != 1)
        {
            qCritical() << "Package verification must run by itself";
            return 2;
        }
        const auto path = parser.value("verify-fusion-package");
        if (QFileInfo::exists(path))
        {
            qCritical() << "Refusing to overwrite verification report";
            return 2;
        }
        const auto report = MicArray::Array128::verifyFusionPackage(QCoreApplication::applicationDirPath());
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return 2;
        const auto bytes = QJsonDocument(report).toJson();
        if (file.write(bytes) != bytes.size() || !file.commit()) return 2;
        return report["passed"].toBool() ? 0 : 2;
    }
    const bool videoLoopback = parser.isSet("mvid-loopback-port");
    quint16 videoListenPort = 0, videoSourcePort = 0;
    std::unique_ptr<QTemporaryDir> videoTestSettings;
    if (videoLoopback || parser.isSet("mvid-loopback-source-port")) {
        bool listenOk = false, sourceOk = false, durationOk = false;
        videoListenPort = parser.value("mvid-loopback-port").toUShort(&listenOk);
        videoSourcePort = parser.value("mvid-loopback-source-port").toUShort(&sourceOk);
        const int duration = parser.value("smoke-seconds").toInt(&durationOk);
        if (!videoLoopback || !listenOk || !sourceOk || !videoListenPort || !videoSourcePort
            || !durationOk || duration < 1 || duration > 3600 || !parser.isSet("report") || parser.value("report").trimmed().isEmpty()
            || parser.isSet("receive") || parser.isSet("diagnose-seconds") || parser.isSet("serial-port") || parser.isSet("capture-array")
            || QFileInfo::exists(parser.value("report"))) {
            qCritical() << "MVID loopback requires explicit valid ports, --smoke-seconds 1..3600 and a new --report path; audio/serial/diagnostic capture flags are incompatible";
            return 2;
        }
        videoTestSettings = std::make_unique<QTemporaryDir>(QCoreApplication::applicationDirPath() + "/mvid-loopback-settings-XXXXXX");
        if (!videoTestSettings->isValid()) { qCritical() << "Cannot create isolated loopback settings"; return 2; }
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, videoTestSettings->path());
    }
    // Smoke runs may select virtual ports. Keep those preferences isolated
    // from the operator's production profile, just like the Qt UI tests.
    if (parser.isSet("smoke-seconds")) QCoreApplication::setApplicationName("MicArray128SmokeTests");
    if (parser.isSet("capture-array") && !parser.isSet("diagnose-seconds")) {
        qCritical() << "--capture-array requires --diagnose-seconds";
        return 2;
    }
    MicArray::Array128::MainWindow window;
    window.show();
    if (videoLoopback) {
        QString error;
        if (!window.startMvidLoopback(videoListenPort, videoSourcePort, &error)) { qCritical() << error; return 2; }
    }
    if (parser.isSet("serial-port")) window.openSerial(parser.value("serial-port"));
    // Starting a new receiver closes any previous recording session. Start the
    // bounded capture afterwards so it is not immediately stopped by start().
    if (parser.isSet("receive") || parser.isSet("diagnose-seconds")) window.startReceiving();
    if (parser.isSet("capture-array")) {
        MicArray::Array128::RecordingSettings recording;
        recording.directory = parser.value("capture-array");
        recording.tracks.clear();
        for (int ch = 0; ch < MicArray::Array128::Channels; ++ch) recording.tracks.append(ch);
        recording.metadata = {{"purpose", "bounded digital-chain capture; raw 128 channels, no acoustic processing"}};
        if (!window.pipeline().recorder().begin(recording)) return 2;
    }
    if (parser.isSet("diagnose-seconds") || parser.isSet("smoke-seconds")) {
        const QString duration = parser.isSet("diagnose-seconds") ? "diagnose-seconds" : "smoke-seconds";
        const int seconds = std::clamp(parser.value(duration).toInt(), 1, 3600);
        QTimer::singleShot(seconds * 1000, &window, [&] {
            if (parser.isSet("diagnose-seconds")) window.pipeline().stop();
            if (parser.isSet("diagnose-seconds") || parser.isSet("report"))
                window.saveDiagnosticReport(parser.value("report").isEmpty() ? "m128-diagnostics.json" : parser.value("report"));
            if (parser.isSet("screenshot")) window.grab().save(parser.value("screenshot"));
            app->quit();
        });
    }
    return app->exec();
}
