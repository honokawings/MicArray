#include "mainwindow.h"
#include "sys3panel.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace MicArray::Array128 {
namespace {
template<class Spin> class CalibrationSpin final : public Spin
{
protected:
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};
}

QWidget *MainWindow::buildChannelCalibrationPanel()
{
    auto *page = new QWidget; page->setObjectName("channelCalibrationPanel"); auto *layout = new QVBoxLayout(page);
    auto *intro = new QLabel(QStringLiteral("相对幅度 / 初相校准 · 固定宽带声源，扣除几何传播差，仅补偿通道差异。\n原始电平、原始监听和原始录音不变；不写入 FPGA，不是绝对声压或全频响校准。"));
    intro->setWordWrap(true); layout->addWidget(intro);
    auto *preparation = new QHBoxLayout;
    auto *help = new QPushButton(QStringLiteral("准备步骤")); help->setCheckable(true); preparation->addWidget(help);
    m_channelCalPrepared = new QCheckBox(QStringLiteral("已固定声源、核对坐标并关闭自动音量/音效")); m_channelCalPrepared->setObjectName("channelCalibrationPrepared");
    preparation->addWidget(m_channelCalPrepared); preparation->addStretch(); layout->addLayout(preparation);
    auto *instructions = new QLabel(QStringLiteral(
        "① 导入实际机械坐标，确认 +X 向右、+Y 向上、+Z 向前及通道映射；先屏蔽已知故障通道。\n"
        "② 使用单个小扬声器放在阵列中心正前方约 2 m，远离桌面/墙面；用卷尺记录发声中心 XYZ（相对阵列原点，单位 m）。\n"
        "③ 导出六秒低电平白噪声 WAV，在外部播放器播放；关闭 AGC/音效，本机监听关闭以防反馈。音量调到各通道约 −40…−15 dBFS，禁止削顶；若本会话已削顶，请先重新开始接收。\n"
        "④ 测试音稳定后点开始测量，保持安静和静止。只接受所有未屏蔽通道都通过的结果；失败时排查通道/摆位，不用单频强行对齐相位。\n"
        "⑤ 应用后可在实时监测选择校准后电平；建议用另一段测试音复测。移动/更换麦克风、改变 FPGA 增益或位流后需重新校准。"));
    instructions->setWordWrap(true); instructions->hide(); layout->addWidget(instructions);
    connect(help, &QPushButton::toggled, instructions, &QWidget::setVisible);
    auto *position = new QHBoxLayout;
    const QStringList axes {"X", "Y", "Z"};
    for (int axis = 0; axis < 3; ++axis) {
        position->addWidget(new QLabel(QStringLiteral("声源 %1").arg(axes[axis])));
        auto *spin = new CalibrationSpin<QDoubleSpinBox>; m_channelCalSource[axis] = spin;
        spin->setObjectName(QString("channelCalibrationSource%1").arg(axes[axis])); spin->setDecimals(3); spin->setRange(-20, 20);
        spin->setSingleStep(.01); spin->setSuffix(" m"); spin->setValue(axis == 2 ? 2 : 0); spin->setKeyboardTracking(false); position->addWidget(spin);
    }
    position->addWidget(new QLabel(QStringLiteral("参考 CH"))); m_channelCalReference = new CalibrationSpin<QSpinBox>;
    m_channelCalReference->setRange(0, 127); m_channelCalReference->setObjectName("channelCalibrationReference"); position->addWidget(m_channelCalReference);
    auto *testSound = new QPushButton(QStringLiteral("导出测试音")); testSound->setObjectName("channelCalibrationTestWav"); position->addWidget(testSound);
    layout->addLayout(position);
    auto *actions = new QHBoxLayout;
    m_channelCalMeasure = new QPushButton(QStringLiteral("开始测量")); m_channelCalMeasure->setObjectName("channelCalibrationMeasure");
    m_channelCalCancel = new QPushButton(QStringLiteral("取消")); m_channelCalCancel->setObjectName("channelCalibrationCancel");
    m_channelCalApply = new QPushButton(QStringLiteral("应用结果")); m_channelCalApply->setObjectName("channelCalibrationApply");
    m_channelCalEnabled = new QCheckBox(QStringLiteral("启用主机补偿")); m_channelCalEnabled->setObjectName("channelCalibrationEnabled");
    m_channelCalEnabled->setToolTip(QStringLiteral("用于主机定位、波束和后处理。原始 128 路录音、原始监听及数字自测不变。重启仅恢复系数，不自动启用。"));
    m_channelCalLoad = new QPushButton(QStringLiteral("载入系数")); m_channelCalLoad->setObjectName("channelCalibrationLoad");
    m_channelCalSave = new QPushButton(QStringLiteral("导出系数")); m_channelCalSave->setObjectName("channelCalibrationSave");
    for (auto *button : {m_channelCalMeasure, m_channelCalCancel, m_channelCalApply}) actions->addWidget(button);
    actions->addWidget(m_channelCalEnabled); actions->addStretch(); actions->addWidget(m_channelCalLoad); actions->addWidget(m_channelCalSave); layout->addLayout(actions);
    auto *progress = new QHBoxLayout; m_channelCalStatus = new QLabel; m_channelCalStatus->setObjectName("channelCalibrationStatus"); m_channelCalStatus->setWordWrap(true);
    progress->addWidget(m_channelCalStatus, 1); m_channelCalProgress = new QProgressBar; m_channelCalProgress->setRange(0, ChannelCalibrationFrames); m_channelCalProgress->setMaximumWidth(150);
    m_channelCalProgress->setObjectName("channelCalibrationProgress"); progress->addWidget(m_channelCalProgress); layout->addLayout(progress);
    m_channelCalScope = new QLabel; m_channelCalScope->setWordWrap(true); layout->addWidget(m_channelCalScope);
    m_channelCalTable = new QTableWidget(Channels, 9); m_channelCalTable->setObjectName("channelCalibrationTable");
    m_channelCalTable->setHorizontalHeaderLabels({"CH", "AC RMS (dBFS)", QStringLiteral("增益 (dB)"), QStringLiteral("时差 (μs)"), QStringLiteral("相差@1k (°)"), QStringLiteral("极性"), QStringLiteral("相干度"), QStringLiteral("相位拟合"), QStringLiteral("审核结论")});
    m_channelCalTable->verticalHeader()->hide(); m_channelCalTable->verticalHeader()->setDefaultSectionSize(27);
    m_channelCalTable->setEditTriggers(QAbstractItemView::NoEditTriggers); m_channelCalTable->setSelectionBehavior(QAbstractItemView::SelectRows); m_channelCalTable->setAlternatingRowColors(true);
    m_channelCalTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents); m_channelCalTable->horizontalHeader()->setSectionResizeMode(8, QHeaderView::Stretch);
    layout->addWidget(m_channelCalTable, 1);
    connect(m_channelCalMeasure, &QPushButton::clicked, this, [this] {
        if (!m_channelCalPrepared->isChecked()) return;
        if (m_monitorEnabled->isChecked()) { showError(QStringLiteral("请先关闭本机监听，避免扬声器反馈影响测量。")); return; }
        if (m_serial->acquisitionChangePending()) { showError(QStringLiteral("请等待串口采集控制完成后再测量。")); return; }
        ChannelCalibrationRequest request; request.reference = m_channelCalReference->value(); request.soundSpeed = m_processing.soundSpeed; request.disabled = m_processing.disabledChannels;
        for (int axis = 0; axis < 3; ++axis) request.source[axis] = m_channelCalSource[axis]->value();
        QString error;
        if (!m_pipeline.beginChannelCalibration(request, &error)) showError(error);
        else m_serial->setCaptureBusy(true);
        refreshChannelCalibration(m_pipeline.snapshot());
    });
    connect(m_channelCalCancel, &QPushButton::clicked, this, [this] { m_pipeline.cancelChannelCalibration(); refresh(); });
    connect(m_channelCalEnabled, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled) m_channelCalibrationRun = m_pipeline.snapshot().runs;
        applySettings();
    });
    connect(m_channelCalApply, &QPushButton::clicked, this, [this] {
        const auto recording = m_pipeline.recorder().snapshot();
        if (recording.active || recording.finishing || m_pipeline.snapshot().calibrationMeasurement.busy()) return;
        if (!m_displayedChannelProfile.compatible(m_processing.geometry, m_processing.disabledChannels)) { showError(QStringLiteral("结果与当前阵列或启用通道不匹配，不能应用。")); return; }
        m_channelProfile = m_displayedChannelProfile;
        m_channelCalibrationRun = m_pipeline.snapshot().runs;
        { const QSignalBlocker block(m_channelCalEnabled); m_channelCalEnabled->setChecked(true); }
        applySettings(); refresh();
    });
    connect(m_channelCalLoad, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("载入通道校准系数"), {}, "JSON (*.json)"); if (path.isEmpty()) return;
        QFile file(path); if (!file.open(QIODevice::ReadOnly)) { showError(file.errorString()); return; }
        ChannelCalibrationProfile candidate; QString error;
        if (!ChannelCalibrationProfile::load(file.read(1024 * 1024 + 1), &candidate, &error)) { showError(error); return; }
        if (!candidate.compatible(m_processing.geometry, m_processing.disabledChannels)) { showError(QStringLiteral("坐标指纹或有效通道不匹配，未更改当前配置。")); return; }
        m_displayedChannelProfile = candidate; m_channelCalTableDirty = true; m_channelCalShownToken = m_pipeline.snapshot().calibrationMeasurement.token;
        for (int axis = 0; axis < 3; ++axis) m_channelCalSource[axis]->setValue(candidate.request.source[axis]);
        m_channelCalReference->setValue(candidate.request.reference); refresh();
    });
    auto write = [this](const QString &path, const QByteArray &bytes) {
        if (path.isEmpty()) return;
        QSaveFile file(path); if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) showError(QStringLiteral("保存失败：") + file.errorString());
    };
    connect(m_channelCalSave, &QPushButton::clicked, this, [this, write] {
        if (!m_displayedChannelProfile.valid) return;
        write(QFileDialog::getSaveFileName(this, QStringLiteral("导出通道校准系数"), "m128-channel-calibration.json", "JSON (*.json)"), QJsonDocument(m_displayedChannelProfile.json()).toJson());
    });
    connect(testSound, &QPushButton::clicked, this, [this, write] {
        write(QFileDialog::getSaveFileName(this, QStringLiteral("导出六秒测试音（不会自动播放）"), "m128-calibration-noise.wav", "WAV (*.wav)"), channelCalibrationTestWav());
    });
    return page;
}

void MainWindow::refreshChannelCalibration(const PipelineSnapshot &state)
{
    const auto &measurement = state.calibrationMeasurement;
    const bool busy = measurement.busy();
    const auto recording = m_pipeline.recorder().snapshot(); const bool locked = recording.active || recording.finishing;
    ChannelCalibrationRequest request; request.reference = m_channelCalReference->value(); request.soundSpeed = m_processing.soundSpeed; request.disabled = m_processing.disabledChannels;
    for (int axis = 0; axis < 3; ++axis) request.source[axis] = m_channelCalSource[axis]->value();
    QString reason = validateChannelCalibrationRequest(m_processing.geometry, request);
    if (reason.isEmpty() && (!state.listening || state.lastPacketAgeMs < 0 || state.lastPacketAgeMs >= 1500)) reason = QStringLiteral("等待有效实采数据");
    if (reason.isEmpty() && (state.flags & 0x10 || state.acousticFaultFlags())) reason = QStringLiteral("自测或质量故障不能用于声学校准");
    if (reason.isEmpty() && !m_channelCalPrepared->isChecked()) reason = QStringLiteral("请先勾选准备确认");
    if (reason.isEmpty() && m_monitorEnabled->isChecked()) reason = QStringLiteral("请关闭本机监听以避免反馈");
    if (reason.isEmpty() && m_serial->acquisitionChangePending()) reason = QStringLiteral("等待串口采集控制完成");
    if (reason.isEmpty() && (busy || locked)) reason = QStringLiteral("请先结束测量或录制/写盘");
    m_channelCalMeasure->setEnabled(reason.isEmpty()); m_channelCalMeasure->setToolTip(reason);
    m_channelCalCancel->setEnabled(busy);
    for (auto *spin : m_channelCalSource) spin->setEnabled(!busy);
    m_channelCalReference->setEnabled(!busy); m_channelCalPrepared->setEnabled(!busy);
    m_channelCalStatus->setText(measurement.message + (measurement.stage == ChannelCalibrationMeasurement::Stage::Idle && !reason.isEmpty() ? "\n" + reason : QString()));
    m_channelCalProgress->setValue(measurement.frames);
    if ((measurement.stage == ChannelCalibrationMeasurement::Stage::Ready || measurement.stage == ChannelCalibrationMeasurement::Stage::Failed)
        && measurement.token != m_channelCalShownToken && !measurement.result.geometryHash.isEmpty()) {
        m_displayedChannelProfile = measurement.result; m_channelCalShownToken = measurement.token; m_channelCalTableDirty = true;
    }
    m_channelCalEnabled->setEnabled(!busy && !locked && m_channelProfile.compatible(m_processing.geometry, m_processing.disabledChannels));
    const bool alreadyApplied = m_processing.channelCalibrationEnabled && m_channelProfile == m_displayedChannelProfile;
    m_channelCalApply->setEnabled(!busy && !locked && !alreadyApplied && m_displayedChannelProfile.compatible(m_processing.geometry, m_processing.disabledChannels));
    m_channelCalApply->setText(alreadyApplied ? QStringLiteral("已应用") : QStringLiteral("应用结果"));
    if (alreadyApplied && (measurement.stage == ChannelCalibrationMeasurement::Stage::Ready || measurement.stage == ChannelCalibrationMeasurement::Stage::Idle))
        m_channelCalStatus->setText(QStringLiteral("本表系数已应用到主机定位/降噪；请用另一位置的宽带声源复测。"));
    else if (measurement.stage == ChannelCalibrationMeasurement::Stage::Idle && m_displayedChannelProfile.valid)
        m_channelCalStatus->setText(QStringLiteral("已恢复/载入通道系数，尚未启用。请核对现场条件后点击“应用结果”。"));
    m_channelCalSave->setEnabled(!busy && m_displayedChannelProfile.valid); m_channelCalLoad->setEnabled(!busy && !locked);
    m_channelCalScope->setText(QStringLiteral("主机补偿：%1 · 声速 %2 m/s · 公共延迟 %3 μs；表中相差为扣除传播后的 1 kHz 等效值，正时差=通道较晚。")
        .arg(m_processing.channelCalibrationEnabled ? QStringLiteral("已启用（原始数据不变）") : QStringLiteral("旁路；重启不自动启用"))
        .arg(m_processing.soundSpeed, 0, 'f', 1).arg(m_processing.channelCalibrationEnabled ? m_channelProfile.commonDelaySamples() * 1e6 / SampleRate : 0, 0, 'f', 1));
    if (!m_channelCalTableDirty) return;
    const bool exists = !m_displayedChannelProfile.geometryHash.isEmpty();
    for (int ch = 0; ch < Channels; ++ch) {
        const auto &v = m_displayedChannelProfile.values[ch];
        double phase = -v.delaySamples * 360 * 1000 / SampleRate + (v.inverted ? 180 : 0); phase = std::remainder(phase, 360);
        const QStringList row {QString::number(ch), QString::number(v.rmsDb, 'f', 1), QString::number(v.gainDb, 'f', 2), QString::number(v.delaySamples * 1e6 / SampleRate, 'f', 2),
            QString::number(phase, 'f', 1), v.inverted ? QStringLiteral("反相") : QStringLiteral("同相"), QString::number(v.coherence, 'f', 3), QString::number(v.fit, 'f', 3), v.reason};
        for (int col = 0; col < row.size(); ++col) {
            auto *item = m_channelCalTable->item(ch, col); if (!item) { item = new QTableWidgetItem; m_channelCalTable->setItem(ch, col, item); }
            item->setText(!exists && col ? QStringLiteral("—") : row[col]); item->setToolTip(v.reason);
            item->setForeground(exists && !v.accepted ? QBrush(QColor("#b9804b")) : QBrush());
        }
    }
    m_channelCalTableDirty = false;
}

} // namespace MicArray::Array128
