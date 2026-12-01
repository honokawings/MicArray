#include "diagnostics/diagnosticexporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTemporaryDir>
#ifdef Q_OS_WIN
#include <QThread>
#endif

namespace MicArray {
namespace {

bool writeFile(const QString &path, const QByteArray &contents, QString *errorMessage)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit()) {
        if (errorMessage != nullptr) {
            *errorMessage = QStringLiteral("无法写入 %1（%2）").arg(QFileInfo(path).fileName(), file.errorString());
        }
        return false;
    }
    return true;
}

bool publishDirectory(QDir &base, const QString &source, const QString &name)
{
    if (base.rename(source, name)) {
        return true;
    }
#ifdef Q_OS_WIN
    // Scanners can briefly hold a just-written file without delete sharing.
    for (unsigned long delay : {10UL, 20UL, 40UL, 80UL}) {
        if (base.exists(name)) {
            break;
        }
        QThread::msleep(delay);
        if (base.rename(source, name)) {
            return true;
        }
    }
#endif
    return false;
}

QJsonObject sessionObject(const SessionMetrics &metrics)
{
    QJsonObject object;
    object.insert(QStringLiteral("startedAt"), metrics.startedAt.toString(Qt::ISODateWithMs));
    object.insert(QStringLiteral("endedAt"), metrics.endedAt.toString(Qt::ISODateWithMs));
    object.insert(QStringLiteral("durationSeconds"), metrics.startedAt.isValid() && metrics.endedAt.isValid()
                      ? metrics.startedAt.msecsTo(metrics.endedAt) / 1000.0
                      : 0.0);
    object.insert(QStringLiteral("totalBytes"), static_cast<qint64>(metrics.totalBytes));
    object.insert(QStringLiteral("totalFrames"), static_cast<qint64>(metrics.totalFrames));
    object.insert(QStringLiteral("parseErrors"), static_cast<qint64>(metrics.parseErrors));
    object.insert(QStringLiteral("reconnectCount"), static_cast<qint64>(metrics.reconnectCount));
    object.insert(QStringLiteral("audioDroppedFrames"), static_cast<qint64>(metrics.audioDroppedFrames));
    object.insert(QStringLiteral("videoDroppedFrames"), static_cast<qint64>(metrics.videoDroppedFrames));
    object.insert(QStringLiteral("averageReceiveMbps"), metrics.averageReceiveMbps);
    object.insert(QStringLiteral("peakReceiveMbps"), metrics.peakReceiveMbps);
    return object;
}

} // namespace

QString DiagnosticExporter::exportBundle(const QString &baseDirectory,
                                          const DiagnosticBundle &bundle,
                                          const QStringList &logFiles,
                                          QString *errorMessage)
{
    if (errorMessage != nullptr) {
        errorMessage->clear();
    }
    const auto fail = [errorMessage](const QString &message) {
        if (errorMessage != nullptr) {
            *errorMessage = message;
        }
        return QString();
    };
    QDir base(baseDirectory);
    if (baseDirectory.isEmpty() || !QDir().mkpath(base.absolutePath())) {
        return fail(QStringLiteral("无法创建诊断导出目录 %1").arg(baseDirectory));
    }
    QTemporaryDir staging(base.absoluteFilePath(QStringLiteral(".micarray-export-XXXXXX")));
    if (!staging.isValid()) {
        return fail(QStringLiteral("无法在 %1 创建临时目录（%2）").arg(base.absolutePath(), staging.errorString()));
    }

    QDir output(staging.path());
    if (!writeFile(output.filePath(QStringLiteral("session.json")),
                   QJsonDocument(sessionObject(bundle.session)).toJson(QJsonDocument::Indented),
                   errorMessage)
        || !writeFile(output.filePath(QStringLiteral("settings.json")),
                      QJsonDocument(QJsonObject::fromVariantMap(bundle.settings)).toJson(QJsonDocument::Indented),
                      errorMessage)
        || !writeFile(output.filePath(QStringLiteral("events.txt")),
                      (bundle.events.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(),
                      errorMessage)) {
        return {};
    }

    if (!output.mkdir(QStringLiteral("logs"))) {
        return fail(QStringLiteral("无法创建诊断包的日志目录"));
    }
    const QDir logs(output.filePath(QStringLiteral("logs")));
    for (const QString &source : logFiles) {
        const QFileInfo info(source);
        if (!info.isFile()) {
            return fail(QStringLiteral("日志文件不存在或不可读取：%1").arg(source));
        }
        QString target = logs.filePath(info.fileName());
        const QString extension = info.suffix().isEmpty() ? QString() : QLatin1Char('.') + info.suffix();
        for (int suffix = 1; QFileInfo::exists(target); ++suffix) {
            target = logs.filePath(QStringLiteral("%1-%2%3").arg(info.completeBaseName()).arg(suffix).arg(extension));
        }
        QFile input(source);
        if (!input.copy(target)) {
            return fail(QStringLiteral("无法复制日志 %1（%2）").arg(source, input.errorString()));
        }
    }

    const QString stem = QStringLiteral("MicArray-diagnostics-%1")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    for (int suffix = 0; ; ++suffix) {
        const QString name = suffix == 0 ? stem : QStringLiteral("%1-%2").arg(stem).arg(suffix, 3, 10, QLatin1Char('0'));
        if (!base.exists(name) && publishDirectory(base, staging.path(), name)) {
            staging.setAutoRemove(false);
            return base.absoluteFilePath(name);
        }
        if (!base.exists(name)) {
            return fail(QStringLiteral("无法保存诊断包 %1").arg(base.absoluteFilePath(name)));
        }
    }
}

} // namespace MicArray
