#include "app/appsettings.h"
#include "app/logger.h"
#include "diagnostics/diagnosticexporter.h"
#include "diagnostics/alertcoalescer.h"
#include "media/channelgainprocessor.h"
#include "media/noisereductiontypes.h"
#include "monitoring/healthmonitor.h"

#include <QSettings>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QtConcurrentRun>
#include <QtTest>

#include <cmath>
#include <functional>
#include <limits>

using namespace MicArray;

class AppTest : public QObject
{
    Q_OBJECT

private slots:
    void invalidSettingsFallBackToSafeDefaults();
    void persistsAndSanitizesAppearanceSettings();
    void persistsSliderDefaultsSeparatelyFromActiveValues();
    void invalidSliderDefaultsFallBackIndependently();
    void persistsNamedControlPresets();
    void migratesLegacyEightChannelControlPresets();
    void rejectsInvalidControlPresets();
    void gainConfigurationDefaultsToValidValues();
    void persistsGainConfigurationAcrossSettingsInstances();
    void persistsScientificNotationGainConfigurationAfterColdStart();
    void rejectsInvalidGainConfigurationWithoutReplacingStoredValue();
    void rejectsCorruptedGainConfigurationValueTypes();
    void loadsCanonicalIniStringGainConfigurationAfterColdStart();
    void rejectsNonCanonicalIniStringGainConfigurationAfterColdStart();
    void restoresGainConfigurationAfterSyncFailure();
    void persistsAudioAnalysisSettings();
    void invalidAudioAnalysisFieldsFallBackIndependently();
    void persistsLiveLocalizationSettings();
    void migratesLegacyLiveTrustThreshold();
    void invalidPreferredLiveTrustThresholdFallsBack();
    void persistsSpatialResolutionMode();
    void invalidLiveLocalizationFieldsFallBackIndependently();
    void invalidHeatmapFocusFallsBackIndependently();
    void usesNoiseReductionProcessingDefaults();
    void persistsVoiceBalanceAndRejectsInvalidPercentages();
    void retainsExplicitMonitorSourceFromExistingSettings();
    void persistsNoiseReductionInputSettings();
    void persistsNoiseReductionSettings();
    void migratesExplicitReferenceDeviceOnly();
    void persistsBeamOutlineScaleIndependently();
    void persistsOriginalMonitorChannel();
    void migratesLegacyNoiseDirectionCodesToContinuousAngles();
    void invalidNoiseReductionFieldsFallBackIndependently();
    void invalidMonitorBufferMillisecondsFallsBackIndependently();
    void healthMonitorClassifiesFreshnessAndCalculatesRates();
    void loggerRotatesAndRetainsBoundedFiles();
    void alertCoalescerSuppressesRepeatedEventsWithinOneSecond();
    void exportsDiagnosticBundleWithSessionSettingsEventsAndLogs();
    void failedDiagnosticExportCleansUp();
    void diagnosticExportPreservesSameNamedLogs();
    void concurrentDiagnosticExportsKeepSeparateBundles();
};

void AppTest::persistsSliderDefaultsSeparatelyFromActiveValues()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    const SliderDefaults custom{-10.45, QSize(85, 51), 145, -3.75};
    {
        AppSettings legacy(path);
        legacy.saveMonitorGainDb(-6.0);
        legacy.saveLiveLocalizationGrid({496, 279});
        legacy.saveBeamOutlineScalePercent(180);
    }
    {
        AppSettings upgraded(path);
        const SliderDefaults factory{0.0, QSize(64, 36), 100};
        QCOMPARE(upgraded.sliderDefaults(), factory);
        upgraded.saveSliderDefaults(custom);
        QCOMPARE(upgraded.noiseReduction().monitorGainDb, -6.0);
        QCOMPARE(upgraded.noiseReduction().beamOutlineScalePercent, 180);
        QCOMPARE(upgraded.liveLocalization().heatmapGridColumns, 496);
        QCOMPARE(upgraded.liveLocalization().heatmapGridRows, 279);
    }
    AppSettings reopened(path);
    QCOMPARE(reopened.sliderDefaults(), custom);
    reopened.saveNoiseReduction(NoiseReductionSettings{});
    reopened.saveLiveLocalization(LiveLocalizationSettings{});
    QCOMPARE(reopened.sliderDefaults(), custom);
}

void AppTest::invalidSliderDefaultsFallBackIndependently()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    const SliderDefaults custom{48.0, LiveLocalizationSettings::MaximumGridSize, 50};
    AppSettings(path).saveSliderDefaults(custom);
    QCOMPARE(AppSettings(path).sliderDefaults(), custom);
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("sliderDefaults/monitorGainDb"), QStringLiteral("invalid"));
        raw.setValue(QStringLiteral("sliderDefaults/localizationGrid"), QSize(641, 360));
    }
    QTest::ignoreMessage(QtWarningMsg, "Invalid sliderDefaults/monitorGainDb. Using the factory gain.");
    QTest::ignoreMessage(QtWarningMsg, "Invalid sliderDefaults/localizationGrid. Using the factory grid.");
    const SliderDefaults restored = AppSettings(path).sliderDefaults();
    QCOMPARE(restored.monitorGainDb, 0.0);
    QCOMPARE(restored.localizationGrid, LiveLocalizationSettings::DefaultGridSize);
    QCOMPARE(restored.beamOutlineScalePercent, custom.beamOutlineScalePercent);
}

void AppTest::invalidSettingsFallBackToSafeDefaults()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("schemaVersion"), -1);
        raw.setValue(QStringLiteral("connection/host"), QStringLiteral("   "));
        raw.setValue(QStringLiteral("connection/port"), 70000);
        raw.setValue(QStringLiteral("audio/sampleRate"), 1);
        raw.setValue(QStringLiteral("audio/channelCount"), 999);
        raw.setValue(QStringLiteral("audio/outputChannel"), 999);
        raw.setValue(QStringLiteral("audio/averageWindowFrames"), 0);
        raw.setValue(QStringLiteral("video/format"), QStringLiteral("GIF"));
    }

    AppSettings settings(path);
    const ConnectionSettings connection = settings.connection();
    const AudioSettings audio = settings.audio();
    const VideoSettings video = settings.video();

    QCOMPARE(connection.host, QStringLiteral("192.168.2.10"));
    QCOMPARE(connection.port, quint16(9968));
    QCOMPARE(audio.sampleRate, 48000);
    QCOMPARE(audio.channelCount, 48);
    QCOMPARE(audio.outputChannel, 0);
    QCOMPARE(audio.averageWindowFrames, 100);
    QCOMPARE(video.format, QStringLiteral("JPG"));
}

void AppTest::persistsAndSanitizesAppearanceSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));

    {
        AppSettings settings(path);
        QCOMPARE(settings.appearance().theme, QStringLiteral("light"));
        settings.saveAppearance({QStringLiteral("dark")});
    }
    QCOMPARE(AppSettings(path).appearance().theme, QStringLiteral("dark"));

    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("appearance/theme"), QStringLiteral("unknown"));
        raw.sync();
    }
    QCOMPARE(AppSettings(path).appearance().theme, QStringLiteral("light"));

    {
        AppSettings settings(path);
        settings.saveAppearance({QStringLiteral("dark")});
        settings.resetAll();
        QCOMPARE(settings.appearance().theme, QStringLiteral("light"));
    }
}

void AppTest::persistsNamedControlPresets()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    AppSettings settings(path);
    ControlPreset preset;
    preset.name = QStringLiteral("演示场景");
    preset.values = {1, 2, 3, 4, 5, 6};

    QVERIFY(settings.saveControlPreset(preset));
    QCOMPARE(settings.controlPresets().size(), 1);
    QCOMPARE(settings.controlPresets().first(), preset);

    preset.values[0] = 42;
    QVERIFY(settings.saveControlPreset(preset));
    QCOMPARE(settings.controlPresets().size(), 1);
    QCOMPARE(settings.controlPresets().first().values[0], qint16(42));
    QVERIFY(settings.removeControlPreset(QStringLiteral("演示场景")));
    QVERIFY(settings.controlPresets().isEmpty());
}

void AppTest::migratesLegacyEightChannelControlPresets()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.beginWriteArray(QStringLiteral("controlPresets"));
        raw.setArrayIndex(0);
        raw.setValue(QStringLiteral("name"), QStringLiteral("legacy"));
        raw.setValue(QStringLiteral("values"), QVariantList {1, 2, 3, 4, 5, 6, 7, 8});
        raw.setArrayIndex(1);
        raw.setValue(QStringLiteral("name"), QStringLiteral("invalid-five"));
        raw.setValue(QStringLiteral("values"), QVariantList {1, 2, 3, 4, 5});
        raw.setArrayIndex(2);
        raw.setValue(QStringLiteral("name"), QStringLiteral("invalid-seven"));
        raw.setValue(QStringLiteral("values"), QVariantList {1, 2, 3, 4, 5, 6, 7});
        raw.endArray();
    }

    AppSettings settings(path);
    const QList<ControlPreset> presets = settings.controlPresets();
    QCOMPARE(presets.size(), 1);
    QCOMPARE(presets.first().name, QStringLiteral("legacy"));
    QCOMPARE(presets.first().values, QVector<qint16>({1, 2, 3, 4, 5, 6}));
}

void AppTest::rejectsInvalidControlPresets()
{
    QTemporaryDir directory;
    AppSettings settings(directory.filePath(QStringLiteral("settings.ini")));
    ControlPreset emptyName;
    emptyName.values = {1, 2, 3, 4, 5, 6};
    QVERIFY(!settings.saveControlPreset(emptyName));

    ControlPreset wrongSize;
    wrongSize.name = QStringLiteral("bad");
    wrongSize.values = {1, 2};
    QVERIFY(!settings.saveControlPreset(wrongSize));

    wrongSize.values = {1, 2, 3, 4, 5, 6, 7, 8};
    QVERIFY(!settings.saveControlPreset(wrongSize));
}

void AppTest::gainConfigurationDefaultsToValidValues()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AppSettings settings(directory.filePath(QStringLiteral("settings.ini")));
    ChannelGainProcessor processor;
    QString error;

    QVERIFY2(processor.setConfiguration(settings.gainConfiguration(), &error), qPrintable(error));
}

void AppTest::persistsGainConfigurationAcrossSettingsInstances()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    GainConfiguration configuration;
    for (int channel = 0; channel < GainConfiguration::ChannelCount; ++channel) {
        configuration.shifts[channel] = channel % 17 - 8;
        configuration.automatic[channel] = channel % 2 == 1;
    }
    configuration.upperPeakRatio = 0.77;
    configuration.lowerPeakRatio = 0.31;
    configuration.releaseHoldMs = 740;
    configuration.releaseStepMs = 190;

    {
        AppSettings settings(path);
        QString error;
        QVERIFY2(settings.saveGainConfiguration(configuration, &error), qPrintable(error));
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.gainConfiguration(), configuration);
}

void AppTest::persistsScientificNotationGainConfigurationAfterColdStart()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    GainConfiguration configuration;
    configuration.upperPeakRatio = 1e-6;
    configuration.lowerPeakRatio = 0.0;

    {
        AppSettings settings(path);
        QString error;
        QVERIFY2(settings.saveGainConfiguration(configuration, &error), qPrintable(error));
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.gainConfiguration(), configuration);
}

void AppTest::rejectsInvalidGainConfigurationWithoutReplacingStoredValue()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AppSettings settings(directory.filePath(QStringLiteral("settings.ini")));
    GainConfiguration baseline;
    baseline.shifts[9] = -5;
    baseline.automatic[9] = true;
    QVERIFY(settings.saveGainConfiguration(baseline));

    QList<QPair<GainConfiguration, QString>> invalidConfigurations;
    GainConfiguration invalid = baseline;
    invalid.shifts[0] = 9;
    invalidConfigurations.append({invalid, QStringLiteral("shift")});
    invalid = baseline;
    invalid.upperPeakRatio = 0.0;
    invalidConfigurations.append({invalid, QStringLiteral("upper")});
    invalid = baseline;
    invalid.releaseHoldMs = 0;
    invalidConfigurations.append({invalid, QStringLiteral("hold")});

    for (const auto &[candidate, errorFragment] : invalidConfigurations) {
        QString error;
        QVERIFY(!settings.saveGainConfiguration(candidate, &error));
        QVERIFY2(error.contains(errorFragment, Qt::CaseInsensitive), qPrintable(error));
        QCOMPARE(settings.gainConfiguration(), baseline);
    }
}

void AppTest::rejectsCorruptedGainConfigurationValueTypes()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    const GainConfiguration defaults;
    GainConfiguration valid = defaults;
    valid.shifts[0] = 1;
    valid.automatic[0] = true;
    valid.upperPeakRatio = 0.75;
    const auto writeValidConfiguration = [&path, &valid]() {
        AppSettings settings(path);
        QString error;
        QVERIFY2(settings.saveGainConfiguration(valid, &error), qPrintable(error));
    };

    struct Corruption {
        QString name;
        std::function<void(QSettings &)> apply;
    };
    const QList<Corruption> corruptions {
        {QStringLiteral("boolean shift"), [](QSettings &raw) {
             QVariantList shifts = raw.value(QStringLiteral("gainConfiguration/shifts")).toList();
             shifts[0] = true;
             raw.setValue(QStringLiteral("gainConfiguration/shifts"), shifts);
         }},
        {QStringLiteral("floating shift"), [](QSettings &raw) {
             QVariantList shifts = raw.value(QStringLiteral("gainConfiguration/shifts")).toList();
             shifts[0] = 1.5;
             raw.setValue(QStringLiteral("gainConfiguration/shifts"), shifts);
         }},
        {QStringLiteral("invalid string shift"), [](QSettings &raw) {
             QVariantList shifts = raw.value(QStringLiteral("gainConfiguration/shifts")).toList();
             shifts[0] = QStringLiteral("1x");
             raw.setValue(QStringLiteral("gainConfiguration/shifts"), shifts);
         }},
        {QStringLiteral("boolean ratio"), [](QSettings &raw) {
             raw.setValue(QStringLiteral("gainConfiguration/upperPeakRatio"), true);
         }},
        {QStringLiteral("invalid string ratio"), [](QSettings &raw) {
             raw.setValue(QStringLiteral("gainConfiguration/lowerPeakRatio"), QStringLiteral("0.35x"));
         }},
        {QStringLiteral("floating hold"), [](QSettings &raw) {
             raw.setValue(QStringLiteral("gainConfiguration/releaseHoldMs"), 500.0);
         }},
        {QStringLiteral("string step"), [](QSettings &raw) {
             raw.setValue(QStringLiteral("gainConfiguration/releaseStepMs"), QStringLiteral("250x"));
         }},
    };

    for (const Corruption &corruption : corruptions) {
        {
            writeValidConfiguration();
        }
        {
            QSettings raw(path, QSettings::IniFormat);
            corruption.apply(raw);
            raw.sync();
            QCOMPARE(raw.status(), QSettings::NoError);
        }
        AppSettings settings(path);
        QVERIFY2(settings.gainConfiguration() == defaults, qPrintable(corruption.name));
    }
}

void AppTest::loadsCanonicalIniStringGainConfigurationAfterColdStart()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    GainConfiguration expected;
    expected.shifts[0] = -3;
    expected.automatic[0] = true;
    expected.upperPeakRatio = 1e-6;
    expected.lowerPeakRatio = 0.0;
    expected.releaseHoldMs = 500;
    expected.releaseStepMs = 250;
    {
        QSettings raw(path, QSettings::IniFormat);
        QVariantList shifts;
        QVariantList automatic;
        for (int channel = 0; channel < GainConfiguration::ChannelCount; ++channel) {
            shifts.append(channel == 0 ? QStringLiteral("-3") : QStringLiteral("0"));
            automatic.append(channel == 0);
        }
        raw.setValue(QStringLiteral("gainConfiguration/shifts"), shifts);
        raw.setValue(QStringLiteral("gainConfiguration/automatic"), automatic);
        raw.setValue(QStringLiteral("gainConfiguration/upperPeakRatio"), QStringLiteral("1e-06"));
        raw.setValue(QStringLiteral("gainConfiguration/lowerPeakRatio"), QStringLiteral("0"));
        raw.setValue(QStringLiteral("gainConfiguration/releaseHoldMs"), QStringLiteral("500"));
        raw.setValue(QStringLiteral("gainConfiguration/releaseStepMs"), QStringLiteral("250"));
        raw.sync();
        QCOMPARE(raw.status(), QSettings::NoError);
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.gainConfiguration(), expected);
}

void AppTest::rejectsNonCanonicalIniStringGainConfigurationAfterColdStart()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    const GainConfiguration defaults;
    const QList<QPair<QString, QVariant>> corruptions {
        {QStringLiteral("gainConfiguration/shifts"), QVariantList(GainConfiguration::ChannelCount, QStringLiteral("01"))},
        {QStringLiteral("gainConfiguration/releaseHoldMs"), QStringLiteral("1.0")},
        {QStringLiteral("gainConfiguration/releaseStepMs"), QStringLiteral(" 250")},
        {QStringLiteral("gainConfiguration/upperPeakRatio"), QStringLiteral("NaN")},
        {QStringLiteral("gainConfiguration/lowerPeakRatio"), QStringLiteral("Inf")},
    };

    for (const auto &[key, value] : corruptions) {
        {
            AppSettings settings(path);
            QVERIFY(settings.saveGainConfiguration(GainConfiguration()));
        }
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(key, value);
            raw.sync();
            QCOMPARE(raw.status(), QSettings::NoError);
        }
        AppSettings reloaded(path);
        QCOMPARE(reloaded.gainConfiguration(), defaults);
    }
}

void AppTest::restoresGainConfigurationAfterSyncFailure()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString activeDirectory = directory.filePath(QStringLiteral("active"));
    const QString movedDirectory = directory.filePath(QStringLiteral("moved"));
    QVERIFY(QDir().mkpath(activeDirectory));
    const QString path = QDir(activeDirectory).filePath(QStringLiteral("settings.ini"));
    GainConfiguration original;
    original.shifts[3] = -2;
    original.automatic[3] = true;
    {
        AppSettings writer(path);
        QVERIFY(writer.saveGainConfiguration(original));
    }

    {
        AppSettings settings(path);
        QCOMPARE(settings.gainConfiguration(), original);
        GainConfiguration replacement = original;
        replacement.shifts[3] = 4;
        replacement.automatic[3] = false;
        QVERIFY(QDir(directory.path()).rename(QStringLiteral("active"), QStringLiteral("moved")));

        QString error;
        QFile blockingEntry(activeDirectory);
        QVERIFY(blockingEntry.open(QIODevice::WriteOnly));
        blockingEntry.close();
        QVERIFY(!settings.saveGainConfiguration(replacement, &error));
        QVERIFY(error.contains(QStringLiteral("sync"), Qt::CaseInsensitive));
        QVERIFY(!error.contains(QStringLiteral("rollback"), Qt::CaseInsensitive));
        QCOMPARE(settings.gainConfiguration(), original);
        QVERIFY(blockingEntry.remove());
        QVERIFY(QDir(directory.path()).rename(QStringLiteral("moved"), QStringLiteral("active")));

        ConnectionSettings pendingConnection = settings.connection();
        pendingConnection.host = QStringLiteral("192.168.2.99");
        pendingConnection.port = 9977;
        pendingConnection.autoReconnect = false;
        settings.saveConnection(pendingConnection);
        QVERIFY2(settings.saveGainConfiguration(replacement, &error), qPrintable(error));
        QCOMPARE(settings.gainConfiguration(), replacement);
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.gainConfiguration().shifts.at(3), 4);
    QCOMPARE(reloaded.gainConfiguration().automatic.at(3), false);
    QCOMPARE(reloaded.connection().host, QStringLiteral("192.168.2.99"));
    QCOMPARE(reloaded.connection().port, quint16(9977));
    QCOMPARE(reloaded.connection().autoReconnect, false);
}

void AppTest::persistsAudioAnalysisSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    AudioAnalysisSettings expected;
    expected.lastWavePath = QStringLiteral("D:/capture.wav");
    expected.lastPhotoPath = QStringLiteral("D:/view.png");
    expected.outputChannel = 17;
    expected.volume = 0.6;
    expected.locatorId = QStringLiteral("gcc-phat-tdoa");
    expected.windowSamples = 4096;
    expected.updateIntervalMs = 100;
    expected.soundSpeedMetersPerSecond = 344.0;
    expected.smoothingFactor = 0.25;
    expected.confidenceThreshold = 0.55;
    expected.neuralPeakEnhancementEnabled = false;
    expected.neuralPeakEnhancementStrength = 0.35;
    expected.camera.centerAzimuthDegrees = 10.0;
    expected.camera.centerElevationDegrees = -5.0;
    expected.camera.horizontalFovDegrees = 100.0;
    expected.camera.verticalFovDegrees = 70.0;
    expected.camera.rollDegrees = 2.0;
    {
        AppSettings settings(path);
        settings.saveAudioAnalysis(expected);
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.audioAnalysis(), expected);
}

void AppTest::invalidAudioAnalysisFieldsFallBackIndependently()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("audioAnalysis/lastWavePath"), QStringLiteral("D:/valid.wav"));
        raw.setValue(QStringLiteral("audioAnalysis/outputChannel"), 48);
        raw.setValue(QStringLiteral("audioAnalysis/volume"),
                     std::numeric_limits<double>::quiet_NaN());
        raw.setValue(QStringLiteral("audioAnalysis/locatorId"), QStringLiteral("   "));
        raw.setValue(QStringLiteral("audioAnalysis/windowSamples"), 1000);
        raw.setValue(QStringLiteral("audioAnalysis/updateIntervalMs"), 1);
        raw.setValue(QStringLiteral("audioAnalysis/soundSpeedMetersPerSecond"),
                     std::numeric_limits<double>::infinity());
        raw.setValue(QStringLiteral("audioAnalysis/smoothingFactor"), -1.0);
        raw.setValue(QStringLiteral("audioAnalysis/confidenceThreshold"), 2.0);
        raw.setValue(
            QStringLiteral(
                "audioAnalysis/neuralPeakEnhancementStrength"),
            2.0);
        raw.setValue(QStringLiteral("audioAnalysis/cameraCenterAzimuthDegrees"), 12.0);
        raw.setValue(QStringLiteral("audioAnalysis/cameraCenterElevationDegrees"), -4.0);
        raw.setValue(QStringLiteral("audioAnalysis/cameraHorizontalFovDegrees"), 180.0);
        raw.setValue(QStringLiteral("audioAnalysis/cameraVerticalFovDegrees"), 75.0);
        raw.setValue(QStringLiteral("audioAnalysis/cameraRollDegrees"), 1.0);
    }

    const AudioAnalysisSettings defaults;
    AppSettings settings(path);
    const AudioAnalysisSettings actual = settings.audioAnalysis();
    QCOMPARE(actual.lastWavePath, QStringLiteral("D:/valid.wav"));
    QCOMPARE(actual.outputChannel, defaults.outputChannel);
    QCOMPARE(actual.volume, defaults.volume);
    QCOMPARE(actual.locatorId, defaults.locatorId);
    QCOMPARE(actual.windowSamples, defaults.windowSamples);
    QCOMPARE(actual.updateIntervalMs, defaults.updateIntervalMs);
    QCOMPARE(actual.soundSpeedMetersPerSecond, defaults.soundSpeedMetersPerSecond);
    QCOMPARE(actual.smoothingFactor, defaults.smoothingFactor);
    QCOMPARE(actual.confidenceThreshold, defaults.confidenceThreshold);
    QCOMPARE(actual.neuralPeakEnhancementEnabled,
             defaults.neuralPeakEnhancementEnabled);
    QCOMPARE(actual.neuralPeakEnhancementStrength,
             defaults.neuralPeakEnhancementStrength);
    QCOMPARE(actual.camera.centerAzimuthDegrees, 12.0);
    QCOMPARE(actual.camera.centerElevationDegrees, -4.0);
    QCOMPARE(actual.camera.horizontalFovDegrees, defaults.camera.horizontalFovDegrees);
    QCOMPARE(actual.camera.verticalFovDegrees, 75.0);
    QCOMPARE(actual.camera.rollDegrees, 1.0);
}

void AppTest::persistsLiveLocalizationSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    LiveLocalizationSettings expected;
    expected.enabled = true;
    expected.displayMode = QStringLiteral("heatmap");
    expected.heatmapOpacity = 0.55;
    expected.heatmapFocusExponent = 2.4;
    expected.heatmapGridColumns = 320;
    expected.heatmapGridRows = 180;
    expected.windowSamples = 4096;
    expected.updateIntervalMs = 120;
    expected.soundSpeedMetersPerSecond = 344.0;
    expected.smoothingFactor = 0.25;
    expected.confidenceThreshold = 0.34;
    expected.neuralPeakEnhancementEnabled = false;
    expected.neuralPeakEnhancementStrength = 0.8;
    expected.camera.centerAzimuthDegrees = 12.0;
    expected.camera.centerElevationDegrees = -4.0;
    expected.camera.horizontalFovDegrees = 82.0;
    expected.camera.verticalFovDegrees = 56.0;
    expected.camera.rollDegrees = 3.0;
    expected.calibrationRmsPixels = 2.5;
    expected.showCalibrationOverlay = true;
    expected.calibrationReferenceVideoSize = {1920, 1080};
    expected.calibrationSamples = {
        {{-20.0, 10.0}, {0.1, 0.2}, 0.8, 1.2},
        {{20.0, 10.0}, {0.9, 0.2}, 0.82, 1.1},
        {{20.0, -10.0}, {0.9, 0.8}, 0.9, 1.0},
        {{-20.0, -10.0}, {0.1, 0.8}, 0.88, 1.3},
    };
    {
        AppSettings settings(path);
        settings.saveLiveLocalization(expected);
    }

    AppSettings reloaded(path);
    QCOMPARE(reloaded.liveLocalization(), expected);
    QSettings raw(path, QSettings::IniFormat);
    QCOMPARE(
        raw.value(QStringLiteral(
            "liveLocalization/trustedSourceThreshold")).toDouble(),
        expected.confidenceThreshold);
    QCOMPARE(
        raw.value(QStringLiteral(
            "liveLocalization/confidenceThreshold")).toDouble(),
        expected.confidenceThreshold);
}

void AppTest::migratesLegacyLiveTrustThreshold()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const QString defaultPath = directory.filePath(
        QStringLiteral("default.ini"));
    QCOMPARE(AppSettings(defaultPath)
                 .liveLocalization().confidenceThreshold,
             0.40);

    const QString legacyDefaultPath = directory.filePath(
        QStringLiteral("legacy-default.ini"));
    {
        QSettings raw(legacyDefaultPath, QSettings::IniFormat);
        raw.setValue(
            QStringLiteral(
                "liveLocalization/confidenceThreshold"),
            0.45);
    }
    QCOMPARE(AppSettings(legacyDefaultPath)
                 .liveLocalization().confidenceThreshold,
             0.40);

    const QString legacyCustomPath = directory.filePath(
        QStringLiteral("legacy-custom.ini"));
    {
        QSettings raw(legacyCustomPath, QSettings::IniFormat);
        raw.setValue(
            QStringLiteral(
                "liveLocalization/confidenceThreshold"),
            0.38);
    }
    QCOMPARE(AppSettings(legacyCustomPath)
                 .liveLocalization().confidenceThreshold,
             0.38);

    const QString nearLegacyDefaultPath = directory.filePath(
        QStringLiteral("legacy-near-default.ini"));
    const double nearLegacyDefault = std::nextafter(0.45, 1.0);
    {
        QSettings raw(nearLegacyDefaultPath, QSettings::IniFormat);
        raw.setValue(
            QStringLiteral(
                "liveLocalization/confidenceThreshold"),
            nearLegacyDefault);
    }
    QCOMPARE(AppSettings(nearLegacyDefaultPath)
                 .liveLocalization().confidenceThreshold,
             nearLegacyDefault);
}

void AppTest::invalidPreferredLiveTrustThresholdFallsBack()
{
    const QVector<QVariant> invalidValues {
        QVariant::fromValue(
            std::numeric_limits<double>::quiet_NaN()),
        -0.01,
        1.01,
    };
    for (int index = 0; index < invalidValues.size(); ++index) {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("invalid-%1.ini").arg(index));
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(
                QStringLiteral(
                    "liveLocalization/confidenceThreshold"),
                0.38);
            raw.setValue(
                QStringLiteral(
                    "liveLocalization/trustedSourceThreshold"),
                invalidValues.at(index));
        }
        QCOMPARE(AppSettings(path)
                     .liveLocalization().confidenceThreshold,
                 0.40);
    }
}

void AppTest::persistsSpatialResolutionMode()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    AppSettings settings(path);

    LiveLocalizationSettings expected = settings.liveLocalization();
    QCOMPARE(expected.spatialResolutionMode,
             SpatialResolutionMode::RealtimeEnhanced);
    expected.spatialResolutionMode = SpatialResolutionMode::HighPrecision;
    settings.saveLiveLocalization(expected);

    QCOMPARE(AppSettings(path).liveLocalization().spatialResolutionMode,
             SpatialResolutionMode::HighPrecision);
}

void AppTest::invalidLiveLocalizationFieldsFallBackIndependently()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("liveLocalization/enabled"), true);
        raw.setValue(QStringLiteral("liveLocalization/displayMode"), QStringLiteral("glow"));
        raw.setValue(QStringLiteral("liveLocalization/spatialResolutionMode"),
                     QStringLiteral("unknown"));
        raw.setValue(QStringLiteral("liveLocalization/heatmapOpacity"), 4.0);
        raw.setValue(QStringLiteral("liveLocalization/heatmapFocusExponent"), 4.1);
        raw.setValue(QStringLiteral("liveLocalization/heatmapGridColumns"), 641);
        raw.setValue(QStringLiteral("liveLocalization/heatmapGridRows"), 8);
        raw.setValue(QStringLiteral("liveLocalization/windowSamples"), 1000);
        raw.setValue(QStringLiteral("liveLocalization/updateIntervalMs"), 5);
        raw.setValue(QStringLiteral("liveLocalization/soundSpeedMetersPerSecond"), 344.0);
        raw.setValue(QStringLiteral("liveLocalization/smoothingFactor"), -1.0);
        raw.setValue(QStringLiteral("liveLocalization/confidenceThreshold"), 0.6);
        raw.setValue(
            QStringLiteral(
                "liveLocalization/neuralPeakEnhancementStrength"),
            -0.1);
        raw.setValue(QStringLiteral("liveLocalization/cameraCenterAzimuthDegrees"), 12.0);
        raw.setValue(QStringLiteral("liveLocalization/cameraHorizontalFovDegrees"), 180.0);
        raw.setValue(QStringLiteral("liveLocalization/calibrationVersion"), 999);
        raw.setValue(QStringLiteral("liveLocalization/calibrationCount"), 3);
        raw.setValue(QStringLiteral("liveLocalization/calibrationReferenceVideoWidth"), -1);
        raw.setValue(QStringLiteral("liveLocalization/calibrationReferenceVideoHeight"), 999999);
    }

    const LiveLocalizationSettings defaults;
    AppSettings settings(path);
    const LiveLocalizationSettings actual = settings.liveLocalization();
    QVERIFY(actual.enabled);
    QCOMPARE(actual.displayMode, defaults.displayMode);
    QCOMPARE(actual.spatialResolutionMode,
             SpatialResolutionMode::RealtimeEnhanced);
    QCOMPARE(actual.heatmapOpacity, defaults.heatmapOpacity);
    QCOMPARE(actual.heatmapFocusExponent, defaults.heatmapFocusExponent);
    QCOMPARE(actual.heatmapGridColumns, defaults.heatmapGridColumns);
    QCOMPARE(actual.heatmapGridRows, defaults.heatmapGridRows);
    QCOMPARE(actual.windowSamples, defaults.windowSamples);
    QCOMPARE(actual.updateIntervalMs, defaults.updateIntervalMs);
    QCOMPARE(actual.soundSpeedMetersPerSecond, 344.0);
    QCOMPARE(actual.smoothingFactor, defaults.smoothingFactor);
    QCOMPARE(actual.confidenceThreshold, 0.6);
    QCOMPARE(actual.neuralPeakEnhancementEnabled,
             defaults.neuralPeakEnhancementEnabled);
    QCOMPARE(actual.neuralPeakEnhancementStrength,
             defaults.neuralPeakEnhancementStrength);
    QCOMPARE(actual.camera.centerAzimuthDegrees, 12.0);
    QCOMPARE(actual.camera.horizontalFovDegrees, defaults.camera.horizontalFovDegrees);
    QVERIFY(actual.calibrationSamples.isEmpty());
    QCOMPARE(actual.calibrationReferenceVideoSize,
             defaults.calibrationReferenceVideoSize);
}

void AppTest::invalidHeatmapFocusFallsBackIndependently()
{
    const QVector<double> invalidValues {
        std::numeric_limits<double>::quiet_NaN(),
        0.4,
        4.1,
    };
    for (int index = 0; index < invalidValues.size(); ++index)
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("settings-%1.ini").arg(index));
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(
                QStringLiteral(
                    "liveLocalization/heatmapFocusExponent"),
                invalidValues.at(index));
            raw.setValue(
                QStringLiteral("liveLocalization/heatmapOpacity"),
                0.7);
        }

        const LiveLocalizationSettings actual =
            AppSettings(path).liveLocalization();
        QCOMPARE(actual.heatmapFocusExponent, 1.5);
        QCOMPARE(actual.heatmapOpacity, 0.7);
    }
}

void AppTest::persistsNoiseReductionSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));

    NoiseReductionSettings expected;
    expected.enabled = true;
    expected.algorithm = NoiseReductionAlgorithm::AdaptiveWiener;
    expected.mode = NoiseReductionMode::TwoPoint;
    expected.singleSuppressionCoefficient = 2.5;
    expected.dualB1SuppressionCoefficient = 4.25;
    expected.dualB2SuppressionCoefficient = 6.75;
    expected.monitorEnabled = false;
    expected.monitorBufferMilliseconds = 400;
    expected.externalReferenceDeviceName = QStringLiteral("Receiver");
    expected.externalReferenceDeviceId = QByteArray::fromHex("A00100FF");
    expected.monitorSource = NoiseSignalSource::SuppressionB1;
    expected.monitorGainDb = 6.5;
    expected.firstPlotSource = NoiseSignalSource::FirstElement;
    expected.secondPlotSource = NoiseSignalSource::SuppressionB2;
    expected.bandPass.enabled = true;
    expected.bandPass.preset = BandPassPreset::Music;
    expected.bandPass.lowCutoffHz = 40.0;
    expected.bandPass.highCutoffHz = 16000.0;
    expected.postProcessingOrder = {
        NoisePostProcessingNode::AutomaticGainControl,
        NoisePostProcessingNode::BandPass,
        NoisePostProcessingNode::LogMmse,
    };
    expected.logMmse.enabled = true;
    expected.logMmse.fftSize = 1024;
    expected.logMmse.overlapRatio = 0.75;
    expected.logMmse.priorSnrSmoothing = 0.97;
    expected.logMmse.noisePowerSmoothing = 0.91;
    expected.logMmse.minimumGainDb = -24.0;
    expected.automaticGainControl.enabled = true;
    expected.automaticGainControl.targetLevelDbfs = -16.0;
    expected.automaticGainControl.maximumGainDb = 28.0;
    expected.automaticGainControl.maximumAttenuationDb = -18.0;
    expected.automaticGainControl.attackMilliseconds = 15.0;
    expected.automaticGainControl.releaseMilliseconds = 420.0;
    expected.automaticGainControl.limiterLevelDbfs = -1.5;
    expected.monitorGainDb = 48.0;
    expected.controlTabIndex = 2;
    expected.selectedDataFlowNode =
        static_cast<int>(
            NoisePostProcessingNode::AutomaticGainControl);
    expected.showMarkers = false;
    expected.beamOutlineScalePercent = 145;
    expected.rawMonitorChannel = 41;
    expected.enhancedA = {11.2, -7.4};
    expected.suppressionB1 = {-38.8, 12.6};
    expected.suppressionB2 = {74.9, -29.3};
    expected.mapping = {-120.0, 120.0, -30.0, 60.0};
    expected.camera.centerAzimuthDegrees = 12.0;
    expected.camera.centerElevationDegrees = -4.0;
    expected.camera.horizontalFovDegrees = 100.0;
    expected.camera.verticalFovDegrees = 70.0;
    expected.camera.rollDegrees = 3.0;

    {
        AppSettings settings(path);
        settings.saveNoiseReduction(expected);
    }
    QCOMPARE(AppSettings(path).noiseReduction(), expected);
}

void AppTest::migratesExplicitReferenceDeviceOnly()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("devices.ini"));
    const QByteArray original("previous-id");
    QSettings legacy(path, QSettings::IniFormat);
    const auto legacyId = QStringLiteral("noiseReduction/referenceInputDeviceId");
    const auto name = QStringLiteral("noiseReduction/externalReferenceDeviceName");
    legacy.setValue(legacyId, QByteArray());
    legacy.sync();
    QVERIFY(AppSettings(path).noiseReduction().externalReferenceDeviceId.isEmpty());
    legacy.setValue(legacyId, original);
    legacy.sync();
    QCOMPARE(AppSettings(path).noiseReduction().externalReferenceDeviceId, original);
    legacy.setValue(name, QStringLiteral("Newer selection"));
    legacy.sync();
    QVERIFY(AppSettings(path).noiseReduction().externalReferenceDeviceId.isEmpty());
    AppSettings(path).saveExternalReferenceDeviceId("another-id");
    QCOMPARE(AppSettings(path).noiseReduction().externalReferenceDeviceId, QByteArray("another-id"));
    AppSettings(path).saveNoiseReduction(NoiseReductionSettings{});
    QVERIFY(AppSettings(path).noiseReduction().externalReferenceDeviceId.isEmpty());
}

void AppTest::persistsBeamOutlineScaleIndependently()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    const QString scaleKey = QStringLiteral("noiseReduction/beamOutlineScalePercent");
    const QString gainKey = QStringLiteral("noiseReduction/monitorGainDb");
    {
        QSettings legacy(path, QSettings::IniFormat);
        legacy.setValue(gainKey, -4.5);
    }
    QCOMPARE(AppSettings(path).noiseReduction().beamOutlineScalePercent, 100);
    for (int percent : {50, 125, 200}) {
        AppSettings(path).saveBeamOutlineScalePercent(percent);
        const auto restored = AppSettings(path).noiseReduction();
        QCOMPARE(restored.beamOutlineScalePercent, percent);
        QCOMPARE(restored.monitorGainDb, -4.5);
        QSettings raw(path, QSettings::IniFormat);
        QCOMPARE(raw.value(scaleKey).toInt(), percent);
        raw.beginGroup(QStringLiteral("noiseReduction"));
        QCOMPARE(raw.allKeys().size(), 2);
    }
    for (const QVariant &invalid : QVariantList{49, 201, QStringLiteral("bad"), 62.5}) {
        QSettings(path, QSettings::IniFormat).setValue(scaleKey, invalid);
        const auto restored = AppSettings(path).noiseReduction();
        QCOMPARE(restored.beamOutlineScalePercent, 100);
        QCOMPARE(restored.monitorGainDb, -4.5);
    }
    AppSettings(path).saveBeamOutlineScalePercent(0);
    QCOMPARE(QSettings(path, QSettings::IniFormat).value(scaleKey).toInt(), 100);
}

void AppTest::persistsOriginalMonitorChannel()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("raw-channel.ini"));
    AppSettings settings(path);
    QCOMPARE(settings.noiseReduction().rawMonitorChannel, 0);
    settings.saveMonitorGainDb(-7.5);
    for (int channel : {0, 19, 47}) {
        settings.saveRawMonitorChannel(channel);
        const auto restored = AppSettings(path).noiseReduction();
        QCOMPARE(restored.rawMonitorChannel, channel);
        QCOMPARE(restored.monitorGainDb, -7.5);
    }
    for (const QVariant &invalid : QVariantList{-1, 48, 2.4, QStringLiteral("bad")}) {
        QSettings(path, QSettings::IniFormat).setValue(QStringLiteral("noiseReduction/rawMonitorChannel"), invalid);
        QCOMPARE(settings.noiseReduction().rawMonitorChannel, 0);
    }
}

void AppTest::usesNoiseReductionProcessingDefaults()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const NoiseReductionSettings actual =
        AppSettings(directory.filePath(QStringLiteral("settings.ini")))
            .noiseReduction();
    QCOMPARE(actual.algorithm, NoiseReductionAlgorithm::FixedParameterWiener);
    QCOMPARE(actual.singleSuppressionCoefficient, 3.0);
    QCOMPARE(actual.dualB1SuppressionCoefficient, 5.0);
    QCOMPARE(actual.dualB2SuppressionCoefficient, 5.0);
    QVERIFY(actual.monitorEnabled);
    QCOMPARE(actual.monitorSource, NoiseSignalSource::FirstElement);
    QCOMPARE(actual.monitorBufferMilliseconds, 250);
    QVERIFY(!actual.bandPass.enabled);
    QCOMPARE(actual.bandPass.preset, BandPassPreset::Voice);
    QCOMPARE(actual.bandPass.lowCutoffHz, 100.0);
    QCOMPARE(actual.bandPass.highCutoffHz, 8000.0);
    QCOMPARE(actual.postProcessingOrder,
             QVector<NoisePostProcessingNode>({
                 NoisePostProcessingNode::BandPass,
                 NoisePostProcessingNode::LogMmse,
                 NoisePostProcessingNode::AutomaticGainControl,
             }));
    QVERIFY(!actual.logMmse.enabled);
    QCOMPARE(actual.logMmse.fftSize, 512);
    QCOMPARE(actual.logMmse.overlapRatio, 0.5);
    QCOMPARE(actual.logMmse.priorSnrSmoothing, 0.98);
    QCOMPARE(actual.logMmse.noisePowerSmoothing, 0.95);
    QCOMPARE(actual.logMmse.minimumGainDb, -20.0);
    QVERIFY(!actual.automaticGainControl.enabled);
    QCOMPARE(actual.automaticGainControl.targetLevelDbfs, -18.0);
    QCOMPARE(actual.automaticGainControl.maximumGainDb, 30.0);
    QCOMPARE(actual.automaticGainControl.maximumAttenuationDb, -20.0);
    QCOMPARE(actual.automaticGainControl.attackMilliseconds, 20.0);
    QCOMPARE(actual.automaticGainControl.releaseMilliseconds, 300.0);
    QCOMPARE(actual.automaticGainControl.limiterLevelDbfs, -1.0);
    QCOMPARE(actual.controlTabIndex, 0);
    QCOMPARE(actual.selectedDataFlowNode, -1);
    QCOMPARE(actual.mapping.azimuthMinimumDegrees, -90.0);
    QCOMPARE(actual.mapping.azimuthMaximumDegrees, 90.0);
    QCOMPARE(actual.mapping.elevationMinimumDegrees, -90.0);
    QCOMPARE(actual.mapping.elevationMaximumDegrees, 90.0);
    QCOMPARE(actual.camera.horizontalFovDegrees, 180.0);
    QCOMPARE(actual.camera.verticalFovDegrees, 180.0);
}

void AppTest::persistsVoiceBalanceAndRejectsInvalidPercentages()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("tone.ini"));
    AppSettings store(path);
    QVERIFY(!store.hasSavedMonitorSource());
    auto settings = store.noiseReduction();
    QCOMPARE(settings.trebleSofteningPercent, 100);
    QCOMPARE(settings.vowelRecoveryPercent, 100);
    settings.trebleSofteningPercent = 0;
    settings.vowelRecoveryPercent = 37;
    store.saveNoiseReduction(settings);
    QVERIFY(store.hasSavedMonitorSource());
    const auto restored = AppSettings(path).noiseReduction();
    QCOMPARE(restored.trebleSofteningPercent, 0);
    QCOMPARE(restored.vowelRecoveryPercent, 37);

    QSettings raw(path, QSettings::IniFormat);
    raw.setValue(QStringLiteral("noiseReduction/trebleSofteningPercent"), QStringLiteral("oops"));
    raw.setValue(QStringLiteral("noiseReduction/vowelRecoveryPercent"), -1);
    raw.sync();
    QCOMPARE(store.noiseReduction().trebleSofteningPercent, 100);
    QCOMPARE(store.noiseReduction().vowelRecoveryPercent, 100);
    settings.trebleSofteningPercent = 101;
    settings.vowelRecoveryPercent = 0;
    store.saveNoiseReduction(settings);
    QCOMPARE(store.noiseReduction().trebleSofteningPercent, 100);
    QCOMPARE(store.noiseReduction().vowelRecoveryPercent, 0);
}

void AppTest::retainsExplicitMonitorSourceFromExistingSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("existing.ini"));
    {
        QSettings legacy(path, QSettings::IniFormat);
        legacy.setValue(QStringLiteral("noiseReduction/monitorSource"), QStringLiteral("denoised"));
        legacy.setValue(QStringLiteral("noiseReduction/monitorEnabled"), false);
        legacy.setValue(QStringLiteral("noiseReduction/monitorGainDb"), -6.0);
        legacy.setValue(QStringLiteral("noiseReduction/monitorBufferMilliseconds"), 150);
    }
    const auto restored = AppSettings(path).noiseReduction();
    QCOMPARE(restored.monitorSource, NoiseSignalSource::Denoised);
    QVERIFY(!restored.monitorEnabled);
    QCOMPARE(restored.monitorGainDb, -6.0);
    QCOMPARE(restored.monitorBufferMilliseconds, 150);
}

void AppTest::persistsNoiseReductionInputSettings()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));

    const NoiseReductionSettings defaults =
        AppSettings(path).noiseReduction();
    QCOMPARE(defaults.inputMode,
             NoiseReductionInputMode::FpgaBeamformedChannels);
    QVERIFY(!defaults.reuseLocalizationVideoCalibration);

    NoiseReductionSettings expected;
    expected.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    expected.reuseLocalizationVideoCalibration = true;
    {
        AppSettings settings(path);
        settings.saveNoiseReduction(expected);
    }
    {
        QSettings raw(path, QSettings::IniFormat);
        QCOMPARE(raw.value(QStringLiteral("noiseReduction/inputMode")).toString(),
                 QStringLiteral("raw-48-software"));
        QVERIFY(raw.value(
                       QStringLiteral(
                           "noiseReduction/reuseLocalizationVideoCalibration"))
                    .toBool());
    }
    QCOMPARE(AppSettings(path).noiseReduction().inputMode,
             NoiseReductionInputMode::Raw48SoftwareBeamforming);
    QVERIFY(AppSettings(path).noiseReduction().reuseLocalizationVideoCalibration);

    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("noiseReduction/inputMode"),
                     QStringLiteral("invalid-input-mode"));
        raw.sync();
    }
    QCOMPARE(AppSettings(path).noiseReduction().inputMode,
             NoiseReductionInputMode::FpgaBeamformedChannels);
}

void AppTest::migratesLegacyNoiseDirectionCodesToContinuousAngles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral(
                         "noiseReduction/mappingAzimuthMinimumDegrees"),
                     -120.0);
        raw.setValue(QStringLiteral(
                         "noiseReduction/mappingAzimuthMaximumDegrees"),
                     120.0);
        raw.setValue(QStringLiteral(
                         "noiseReduction/mappingElevationMinimumDegrees"),
                     -30.0);
        raw.setValue(QStringLiteral(
                         "noiseReduction/mappingElevationMaximumDegrees"),
                     60.0);
        raw.setValue(QStringLiteral(
                         "noiseReduction/enhancedAAzimuthCode"),
                     1);
        raw.setValue(QStringLiteral(
                         "noiseReduction/enhancedAElevationCode"),
                     -1);
        raw.setValue(QStringLiteral(
                         "noiseReduction/suppressionB1AzimuthCode"),
                     -2);
        raw.setValue(QStringLiteral(
                         "noiseReduction/suppressionB1ElevationCode"),
                     2);
        raw.setValue(QStringLiteral(
                         "noiseReduction/suppressionB2AzimuthCode"),
                     4);
        raw.setValue(QStringLiteral(
                         "noiseReduction/suppressionB2ElevationCode"),
                     -3);
    }

    NoiseReductionSettings migrated = AppSettings(path).noiseReduction();
    QCOMPARE(migrated.enhancedA.azimuthDegrees, 30.0);
    QCOMPARE(migrated.enhancedA.elevationDegrees, 0.0);
    QCOMPARE(migrated.suppressionB1.azimuthDegrees, -60.0);
    QCOMPARE(migrated.suppressionB1.elevationDegrees, 45.0);
    QCOMPARE(migrated.suppressionB2.azimuthDegrees, 120.0);
    QCOMPARE(migrated.suppressionB2.elevationDegrees, -30.0);

    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral(
                         "noiseReduction/enhancedAAzimuthDegrees"),
                     17.3);
        raw.setValue(QStringLiteral(
                         "noiseReduction/enhancedAElevationDegrees"),
                     -8.6);
    }
    migrated = AppSettings(path).noiseReduction();
    QCOMPARE(migrated.enhancedA.azimuthDegrees, 17.3);
    QCOMPARE(migrated.enhancedA.elevationDegrees, -8.6);
}

void AppTest::invalidNoiseReductionFieldsFallBackIndependently()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("settings.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("noiseReduction/enabled"), true);
        raw.setValue(QStringLiteral("noiseReduction/algorithm"),
                     QStringLiteral("invalid"));
        raw.setValue(QStringLiteral("noiseReduction/mode"), QStringLiteral("invalid"));
        raw.setValue(QStringLiteral(
                         "noiseReduction/singleSuppressionCoefficient"),
                     -1.0);
        raw.setValue(QStringLiteral(
                         "noiseReduction/dualB1SuppressionCoefficient"),
                     std::numeric_limits<double>::infinity());
        raw.setValue(QStringLiteral(
                         "noiseReduction/dualB2SuppressionCoefficient"),
                     7.0);
        raw.setValue(QStringLiteral("noiseReduction/monitorEnabled"), false);
        raw.setValue(QStringLiteral("noiseReduction/monitorSource"), QStringLiteral("missing"));
        raw.setValue(QStringLiteral("noiseReduction/monitorGainDb"),
                     std::numeric_limits<double>::infinity());
        raw.setValue(QStringLiteral("noiseReduction/monitorBufferMilliseconds"),
                     49);
        raw.setValue(QStringLiteral("noiseReduction/firstPlotSource"),
                     QStringLiteral("firstElement"));
        raw.setValue(QStringLiteral("noiseReduction/secondPlotSource"),
                     QStringLiteral("suppressionB2"));
        raw.setValue(QStringLiteral("noiseReduction/bandPassEnabled"), true);
        raw.setValue(QStringLiteral("noiseReduction/bandPassPreset"),
                     QStringLiteral("invalid"));
        raw.setValue(QStringLiteral("noiseReduction/bandPassLowCutoffHz"),
                     12000.0);
        raw.setValue(QStringLiteral("noiseReduction/bandPassHighCutoffHz"),
                     8000.0);
        raw.setValue(QStringLiteral("noiseReduction/postProcessingOrder"),
                     QStringList({
                         QStringLiteral("agc"),
                         QStringLiteral("agc"),
                         QStringLiteral("unknown"),
                         QStringLiteral("bandPass"),
                     }));
        raw.setValue(QStringLiteral("noiseReduction/logMmseEnabled"), true);
        raw.setValue(QStringLiteral("noiseReduction/logMmseFftSize"), 300);
        raw.setValue(QStringLiteral("noiseReduction/logMmseOverlapRatio"), 1.0);
        raw.setValue(QStringLiteral("noiseReduction/logMmsePriorSnrSmoothing"),
                     -0.1);
        raw.setValue(QStringLiteral("noiseReduction/logMmseNoisePowerSmoothing"),
                     0.91);
        raw.setValue(QStringLiteral("noiseReduction/logMmseMinimumGainDb"),
                     std::numeric_limits<double>::infinity());
        raw.setValue(QStringLiteral("noiseReduction/agcEnabled"), true);
        raw.setValue(QStringLiteral("noiseReduction/agcTargetLevelDbfs"),
                     -16.0);
        raw.setValue(QStringLiteral("noiseReduction/agcMaximumGainDb"), 1000.0);
        raw.setValue(QStringLiteral("noiseReduction/agcMaximumAttenuationDb"),
                     -18.0);
        raw.setValue(QStringLiteral("noiseReduction/agcAttackMilliseconds"),
                     0.0);
        raw.setValue(QStringLiteral("noiseReduction/agcReleaseMilliseconds"),
                     420.0);
        raw.setValue(QStringLiteral("noiseReduction/agcLimiterLevelDbfs"),
                     1.0);
        raw.setValue(QStringLiteral("noiseReduction/enhancedAAzimuthCode"), 99);
        raw.setValue(QStringLiteral("noiseReduction/enhancedAElevationCode"), -99);
        raw.setValue(QStringLiteral("noiseReduction/suppressionB1AzimuthCode"), -2);
        raw.setValue(QStringLiteral("noiseReduction/suppressionB1ElevationCode"), 2);
        raw.setValue(QStringLiteral("noiseReduction/mappingAzimuthMinimumDegrees"), 20.0);
        raw.setValue(QStringLiteral("noiseReduction/mappingAzimuthMaximumDegrees"), -20.0);
        raw.setValue(QStringLiteral("noiseReduction/cameraCenterAzimuthDegrees"), 15.0);
        raw.setValue(QStringLiteral("noiseReduction/cameraHorizontalFovDegrees"), 180.0);
    }

    const NoiseReductionSettings defaults;
    const NoiseReductionSettings actual = AppSettings(path).noiseReduction();
    QVERIFY(actual.enabled);
    QCOMPARE(actual.algorithm, defaults.algorithm);
    QCOMPARE(actual.mode, defaults.mode);
    QCOMPARE(actual.singleSuppressionCoefficient,
             defaults.singleSuppressionCoefficient);
    QCOMPARE(actual.dualB1SuppressionCoefficient,
             defaults.dualB1SuppressionCoefficient);
    QCOMPARE(actual.dualB2SuppressionCoefficient, 7.0);
    QVERIFY(!actual.monitorEnabled);
    QCOMPARE(actual.monitorSource, defaults.monitorSource);
    QCOMPARE(actual.monitorGainDb, defaults.monitorGainDb);
    QCOMPARE(actual.monitorBufferMilliseconds,
             defaults.monitorBufferMilliseconds);
    QCOMPARE(actual.firstPlotSource, NoiseSignalSource::FirstElement);
    QCOMPARE(actual.secondPlotSource, NoiseSignalSource::SuppressionB2);
    QVERIFY(actual.bandPass.enabled);
    QCOMPARE(actual.bandPass.preset, defaults.bandPass.preset);
    QCOMPARE(actual.bandPass.lowCutoffHz, defaults.bandPass.lowCutoffHz);
    QCOMPARE(actual.bandPass.highCutoffHz, defaults.bandPass.highCutoffHz);
    QCOMPARE(actual.postProcessingOrder,
             QVector<NoisePostProcessingNode>({
                 NoisePostProcessingNode::AutomaticGainControl,
                 NoisePostProcessingNode::BandPass,
                 NoisePostProcessingNode::LogMmse,
             }));
    QVERIFY(actual.logMmse.enabled);
    QCOMPARE(actual.logMmse.fftSize, defaults.logMmse.fftSize);
    QCOMPARE(actual.logMmse.overlapRatio, defaults.logMmse.overlapRatio);
    QCOMPARE(actual.logMmse.priorSnrSmoothing,
             defaults.logMmse.priorSnrSmoothing);
    QCOMPARE(actual.logMmse.noisePowerSmoothing, 0.91);
    QCOMPARE(actual.logMmse.minimumGainDb,
             defaults.logMmse.minimumGainDb);
    QVERIFY(actual.automaticGainControl.enabled);
    QCOMPARE(actual.automaticGainControl.targetLevelDbfs, -16.0);
    QCOMPARE(actual.automaticGainControl.maximumGainDb,
             defaults.automaticGainControl.maximumGainDb);
    QCOMPARE(actual.automaticGainControl.maximumAttenuationDb, -18.0);
    QCOMPARE(actual.automaticGainControl.attackMilliseconds,
             defaults.automaticGainControl.attackMilliseconds);
    QCOMPARE(actual.automaticGainControl.releaseMilliseconds, 420.0);
    QCOMPARE(actual.automaticGainControl.limiterLevelDbfs,
             defaults.automaticGainControl.limiterLevelDbfs);
    QCOMPARE(actual.enhancedA, defaults.enhancedA);
    QCOMPARE(actual.suppressionB1,
             ContinuousDirectionTarget({-45.0, 60.0}));
    QCOMPARE(actual.mapping, defaults.mapping);
    QCOMPARE(actual.camera.centerAzimuthDegrees, 15.0);
    QCOMPARE(actual.camera.horizontalFovDegrees, 180.0);
}

void AppTest::invalidMonitorBufferMillisecondsFallsBackIndependently()
{
    const QList<QVariant> invalidValues {
        QVariant(49),
        QVariant(1001),
        QVariant(std::numeric_limits<double>::infinity()),
    };

    for (const QVariant &invalidValue : invalidValues) {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("settings.ini"));
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(
                QStringLiteral("noiseReduction/monitorBufferMilliseconds"),
                invalidValue);
            raw.setValue(QStringLiteral("noiseReduction/monitorGainDb"), 6.5);
        }

        const NoiseReductionSettings actual = AppSettings(path).noiseReduction();
        QCOMPARE(actual.monitorBufferMilliseconds, 250);
        QCOMPARE(actual.monitorGainDb, 6.5);
    }
}

void AppTest::healthMonitorClassifiesFreshnessAndCalculatesRates()
{
    HealthMonitor monitor;
    HealthInputs inputs;
    inputs.connected = true;
    inputs.lastReceiveAgeMs = 100;
    inputs.totalBytes = 1000;
    inputs.totalFrames = 10;

    HealthSnapshot first = monitor.update(inputs, 1000);
    QCOMPARE(first.level, HealthLevel::Healthy);
    QCOMPARE(first.receiveBytesPerSecond, 0.0);

    inputs.lastReceiveAgeMs = 2500;
    inputs.totalBytes = 3000;
    inputs.totalFrames = 30;
    inputs.parseErrors = 2;
    HealthSnapshot warning = monitor.update(inputs, 2000);
    QCOMPARE(warning.level, HealthLevel::Warning);
    QCOMPARE(warning.receiveBytesPerSecond, 2000.0);
    QCOMPARE(warning.framesPerSecond, 20.0);
    QCOMPARE(warning.parseErrorDelta, quint64(2));

    inputs.lastReceiveAgeMs = 5000;
    HealthSnapshot critical = monitor.update(inputs, 3000);
    QCOMPARE(critical.level, HealthLevel::Critical);
    QVERIFY(critical.reason.contains(QStringLiteral("超时")));

    inputs.connected = false;
    QCOMPARE(monitor.update(inputs, 4000).level, HealthLevel::Disconnected);
}

void AppTest::loggerRotatesAndRetainsBoundedFiles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    Logger logger(directory.path(), 120, 3);
    for (int index = 0; index < 20; ++index) {
        logger.info(QStringLiteral("test"), QString(40, QLatin1Char('x')));
    }

    const QStringList files = logger.logFiles();
    QVERIFY(files.size() > 1);
    QVERIFY(files.size() <= 3);
    QVERIFY(!logger.currentFilePath().isEmpty());
}

void AppTest::alertCoalescerSuppressesRepeatedEventsWithinOneSecond()
{
    AlertCoalescer coalescer;
    AlertDecision first = coalescer.record(QStringLiteral("parse-tail"), 0);
    QVERIFY(first.shouldEmit);
    QCOMPARE(first.suppressedCount, 0);
    QVERIFY(!coalescer.record(QStringLiteral("parse-tail"), 500).shouldEmit);
    AlertDecision summary = coalescer.record(QStringLiteral("parse-tail"), 1000);
    QVERIFY(summary.shouldEmit);
    QCOMPARE(summary.suppressedCount, 1);
    QVERIFY(coalescer.record(QStringLiteral("different"), 1001).shouldEmit);
}

void AppTest::exportsDiagnosticBundleWithSessionSettingsEventsAndLogs()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString sourceLog = directory.filePath(QStringLiteral("source.log"));
    QFile logFile(sourceLog);
    QVERIFY(logFile.open(QIODevice::WriteOnly));
    logFile.write("diagnostic log\n");
    logFile.close();

    DiagnosticBundle bundle;
    bundle.session.startedAt = QDateTime::fromString(QStringLiteral("2026-07-13T10:00:00"), Qt::ISODate);
    bundle.session.endedAt = QDateTime::fromString(QStringLiteral("2026-07-13T10:01:00"), Qt::ISODate);
    bundle.session.totalBytes = 1234;
    bundle.session.totalFrames = 56;
    bundle.session.reconnectCount = 2;
    bundle.settings.insert(QStringLiteral("host"), QStringLiteral("192.168.2.10"));
    bundle.events = {QStringLiteral("[INFO] connected"), QStringLiteral("[WARN] backpressure")};

    QString error;
    const QString exported = DiagnosticExporter::exportBundle(directory.path(), bundle, {sourceLog}, &error);
    QVERIFY2(!exported.isEmpty(), qPrintable(error));
    QVERIFY(QFileInfo::exists(QDir(exported).filePath(QStringLiteral("session.json"))));
    QVERIFY(QFileInfo::exists(QDir(exported).filePath(QStringLiteral("settings.json"))));
    QVERIFY(QFileInfo::exists(QDir(exported).filePath(QStringLiteral("events.txt"))));
    QVERIFY(QFileInfo::exists(QDir(exported).filePath(QStringLiteral("logs/source.log"))));

    QFile sessionFile(QDir(exported).filePath(QStringLiteral("session.json")));
    QVERIFY(sessionFile.open(QIODevice::ReadOnly));
    const QJsonObject session = QJsonDocument::fromJson(sessionFile.readAll()).object();
    QCOMPARE(session.value(QStringLiteral("totalBytes")).toInteger(), qint64(1234));
    QCOMPARE(session.value(QStringLiteral("reconnectCount")).toInteger(), qint64(2));
}

void AppTest::failedDiagnosticExportCleansUp()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const QString goodLog = root.filePath(QStringLiteral("source.log"));
    QFile source(goodLog);
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.close();
    const QDir output(root.filePath(QStringLiteral("out")));

    QString error;
    const QString previous = DiagnosticExporter::exportBundle(output.path(), {}, {goodLog}, &error);
    QVERIFY2(!previous.isEmpty(), qPrintable(error));
    const auto entries = QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot;
    const QStringList expected {QFileInfo(previous).fileName()};
    for (const QString &badLog : {root.filePath(QStringLiteral("missing.log")), root.path()}) {
        const QStringList logs {goodLog, badLog};
        QVERIFY(DiagnosticExporter::exportBundle(output.path(), {}, logs, &error).isEmpty());
        QVERIFY2(error.contains(badLog), qPrintable(error));
        QVERIFY(DiagnosticExporter::exportBundle(output.path(), {}, logs).isEmpty());
        QCOMPARE(output.entryList(entries), expected);
    }
    QVERIFY(QFileInfo::exists(QDir(previous).filePath(QStringLiteral("logs/source.log"))));
    QVERIFY(DiagnosticExporter::exportBundle(goodLog, {}, {}, &error).isEmpty());
    QVERIFY2(error.contains(goodLog), qPrintable(error));
}

void AppTest::diagnosticExportPreservesSameNamedLogs()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    QStringList sources;
    const QStringList folders {QStringLiteral("one"), QStringLiteral("two")};
    const QStringList names {QStringLiteral("trace"), QStringLiteral("device.trace.log")};
    for (const QString &folder : folders) {
        QVERIFY(root.mkdir(folder));
        for (const QString &name : names) {
            const QString path = QDir(root.filePath(folder)).filePath(name);
            QFile log(path);
            QVERIFY(log.open(QIODevice::WriteOnly));
            const QByteArray contents = (folder + name).toUtf8();
            QCOMPARE(log.write(contents), contents.size());
            sources.append(path);
        }
    }
    QString error;
    const QString result = DiagnosticExporter::exportBundle(root.path(), {}, sources, &error);
    QVERIFY2(!result.isEmpty(), qPrintable(error));
    const QDir logs(QDir(result).filePath(QStringLiteral("logs")));
    const QStringList copies {names[0], names[1], QStringLiteral("trace-1"), QStringLiteral("device.trace-1.log")};
    for (qsizetype index = 0; index < copies.size(); ++index) {
        QFile original(sources[index]);
        QFile copied(logs.filePath(copies[index]));
        QVERIFY(original.open(QIODevice::ReadOnly));
        QVERIFY2(copied.open(QIODevice::ReadOnly), qPrintable(copied.fileName()));
        QCOMPARE(copied.readAll(), original.readAll());
    }
}

void AppTest::concurrentDiagnosticExportsKeepSeparateBundles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QList<QFuture<QString>> exports;
    for (int index = 0; index < 8; ++index) {
        exports.append(QtConcurrent::run([output = directory.path(), index] {
            DiagnosticBundle bundle;
            bundle.events.append(QString::number(index));
            return DiagnosticExporter::exportBundle(output, bundle, {});
        }));
    }
    QSet<QString> paths;
    for (qsizetype index = 0; index < exports.size(); ++index) {
        const QString path = exports[index].result();
        QVERIFY(!path.isEmpty());
        QVERIFY(!paths.contains(path));
        paths.insert(path);
        QFile events(QDir(path).filePath(QStringLiteral("events.txt")));
        QVERIFY(events.open(QIODevice::ReadOnly));
        QCOMPARE(events.readAll(), QByteArray::number(index) + '\n');
    }
    const auto entries = QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot;
    QCOMPARE(QDir(directory.path()).entryList(entries).size(), exports.size());
}

QTEST_MAIN(AppTest)
#include "test_app.moc"
