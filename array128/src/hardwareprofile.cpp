#include "hardwareprofile.h"

#include <array>

namespace MicArray::Array128 {
namespace {
// 64/64 pads match the archived Mini200K passthrough board_pins.fdc.
// These are document references, not current wiring or firmware detection.
constexpr std::array<const char *, 64> DataPins {{
    "AD25", "AC22", "AC23", "AD26", "AD24", "AE20", "AF17", "AF18",
    "AD20", "AC17", "AF20", "AE26", "AB20", "W15", "AC16", "AD17",
    "AD23", "AE23", "AC19", "AF23", "AD21", "AD19", "AF25", "AE21",
    "AF19", "AE18", "AA20", "AE25", "AE17", "W14", "AB16", "AF24",
    "U16", "T18", "V14", "U19", "T17", "W18", "U14", "V18",
    "T15", "Y20", "W26", "W19", "Y23", "W23", "U20", "Y26",
    "V21", "V24", "W24", "V16", "U21", "V19", "T14", "U15",
    "V17", "V23", "T20", "W20", "T19", "W25", "Y22", "V26"
}};
}

QString dataConnector(int channel)
{
    if (channel < 0 || channel >= 128) return {};
    return channel < 64 ? QStringLiteral("J26") : QStringLiteral("J25");
}

QString dataBank(int channel)
{
    if (channel < 0 || channel >= 128) return {};
    return channel < 64 ? QStringLiteral("L7") : QStringLiteral("L6");
}

QString dataPin(int channel)
{
    if (channel < 0 || channel >= 128) return {};
    return QString::fromLatin1(DataPins[size_t(channel / 2)]);
}

QJsonObject hardwareReference()
{
    return {{"source", "MicArray_AV/docs/HARDWARE_AUDIT.md"}, {"review_date", "2026-11-18"},
        {"reference_only", true}, {"detected_firmware", QJsonValue(QJsonValue::Null)},
        {"board_model", "Mini200K"}, {"board_model_source", "user_confirmed"},
        {"current_hardware_validated", false},
        {"current_wiring_verified", false},
        {"recommended_build", QJsonValue(QJsonValue::Null)},
        {"microphone", "IM72D128V01"}, {"clock_outputs", 8}, {"pdm_clock_hz", 3072000},
        {"clock_load_mapping", "external wiring; not derivable from channel index"},
        {"mems_io_voltage_v", QJsonValue(QJsonValue::Null)},
        {"uart_io_voltage_v", QJsonValue(QJsonValue::Null)},
        {"camera_supply_voltage_v", QJsonValue(QJsonValue::Null)},
        {"camera_transport", "fpga_dvp_bridge_pending"},
        {"camera_lens_claim", "120 degree distortion-free (seller specification, uncalibrated)"},
        {"passband_low_hz", 20}, {"passband_high_hz", 16000},
        {"dc_retained", true}, {"udp_payload_bytes", 1208}, {"packet_rate_hz", 16000},
        {"udp_payload_mbps", 154.624}, {"wire_budget_mbps", 163.072},
        {"uart_reference", "SYS3 / I2S1 / GAIN1, COM3, 115200 8N1, no flow control; protocol reviewed 2026-10-11"},
        {"uart_supported_by_host", true}};
}

QVector<QStringList> hardwareSpecificationRows()
{
    return {
        {QStringLiteral("板卡 / FPGA"), "Mini200K", QStringLiteral("用户确认板型；当前器件/位流身份待核验")},
        {QStringLiteral("参考构建"), QStringLiteral("待核实当前位流"), QStringLiteral("只复用 M128 v1 协议；实验候选禁止当作已验收版本")},
        {QStringLiteral("麦克风"), "IM72D128V01", QStringLiteral("64 路共享 DATA，128 通道")},
        {QStringLiteral("PDM 时钟"), "3.072 MHz / CLK0–7", QStringLiteral("8 路同源输出；负载分组由接线决定")},
        {QStringLiteral("PCM 输出"), "48 kHz / 24 bit / s24le", QStringLiteral("有符号 Q1.23；通道 CH0–127")},
        {QStringLiteral("有效通带"), "20 Hz–16 kHz", QStringLiteral("DC 保留；16–24 kHz 不作为保证定位带宽")},
        {QStringLiteral("FPGA 前处理"), "CIC5 /8 → FIR63 /4 → FIR127 /2", QStringLiteral("总抽取 64；随后执行增益/偏置校准")},
        {QStringLiteral("默认校准"), QStringLiteral("增益 1 / 偏置 0"), QStringLiteral("板级 ROM 配置，不是主机监听增益")},
        {QStringLiteral("公共群延迟"), "2285.5 PDM cycles / 743.978 μs", QStringLiteral("所有通道一致；故障 bit2=1 时停用时间轴")},
        {QStringLiteral("M128 数据报"), "v1 / 1208 B / 3 frames", QStringLiteral("32 B 大端头；每记录 392 B，PCM 小端")},
        {QStringLiteral("标称包率"), "16,000 packet/s", QStringLiteral("48,000 采样帧/s；到达间隔不是采样时钟")},
        {QStringLiteral("UDP 负载"), "19.328 MB/s / 154.624 Mbit/s", QStringLiteral("不含 Ethernet/IP/UDP 与线路开销")},
        {QStringLiteral("线路预算"), "163.072 Mbit/s", QStringLiteral("含帧头、FCS、前导码和 IFG；非 PC 实测速率")},
        {QStringLiteral("网络"), "192.168.10.2 → 192.168.10.1/24", QStringLiteral("UDP 5000→5000；1000M 全双工，ARP 就绪后采集")},
        {QStringLiteral("MEMS 接口"), QStringLiteral("仅文档参考映射"), QStringLiteral("核对当前位流与接线后使用；本表不作接线指令")},
        {QStringLiteral("MEMS 电压"), QStringLiteral("未知 / 待实测"), QStringLiteral("主机不能设定或测量 VCCIO；不沿用其他板型电压")},
        {QStringLiteral("UART 诊断"), "SYS3 / I2S1 / GAIN1 / 115200 8N1", QStringLiteral("端口和电平待核实；连接不自动发送命令")},
        {QStringLiteral("视频输入"), QStringLiteral("OV5640 / FPC24 → 排针 → Mini200K"), QStringLiteral("120°为商品规格；视频上行、镜头标定及同步待验证")}
    };
}

QString commissioningGuide()
{
    return QStringLiteral(
        "MicArray_AV：Mini200K 音频透传与主机音视频处理。\n"
        "当前位流身份、电压和接线未由主机验证；以下不提供供电或接线操作。\n\n"
        "1  硬件资料核对\n"
        "保留当前工程与连接，先核对 Mini200K、模组和转接板的准确资料。\n"
        "FPC24 转排针不代表具有稳压或电平转换；供电轨、I/O、触点方向及引脚映射待核实。\n"
        "旧 ATK OV5640 的 18 针接口和上游 MINI-200H 指引不适用于新模组。\n\n"
        "2  串口诊断（设备诊断 → UART 串口）\n"
        "协议参考为 SYS3 / I2S1 / GAIN1，115200 8N1、无流控；实际端口及电平待核实。\n"
        "s / h：请求状态；r：完整系统复位并回到实采；t：切换内部 PDM 自测；\n"
        "c：仅清除时钟历史故障，不清当前采集故障或 PHY/MAC 计数。\n"
        "旧单字符命令不需要换行；t 间隔至少 0.2 s。回执只表示已识别，完成以新鲜 SYS3 状态为准。\n"
        "新版音频命令 @I2S / @GAIN 以换行结束；在音频控制页查询、配置并确认实际生效值。\n"
        "SYS3 直流位 12–14 表示配置使能、估计审核结束及存在拒绝通道；BIST 使用 unity 旁路。\n"
        "检查 PLL/复位→PHY/MDIO→ARP→UDP；字段 freshness=0 时不得当作当前状态。\n"
        "KEY0/KEY1 仅兼容保留，联调以 UART 为主。PHY 扫描无 ACK 不一定是故障。\n\n"
        "连接时不自动发命令；复位/模式切换在录制中禁用。复位前主机暂停 UDP，恢复后手动重新接收。\n"
        "命令不自动重试；状态超时或域过期时不能当作当前健康数据。\n\n"
        "3  网络接收\n"
        "本机网卡 192.168.10.1/24，设备 192.168.10.2，源/目的 UDP 5000。\n"
        "校准、1000M 全双工链路及 ARP 全部就绪后自动采集；无 TCP、ping、DHCP 或 UDP 控制。\n"
        "目标 16,000 包/s，UDP 负载 19.328 MB/s；含线路开销预算为 163.072 Mbit/s。\n"
        "主机停止接收不停止 FPGA；UdpSent / SelftestTxPass 不能证明电脑已收到。\n\n"
        "4  数字自测\n"
        "先使用本地 RTL 仿真样包与回放；实板测试需另行确认当前硬件状态。\n"
        "至少 48,000 帧、全部 128 通道匹配官方参考表且无错误/丢弃/不连续才通过。\n"
        "标称参考 pattern_id=1；改变激励/滤波系数须同步更新参考。UDP 不报告位流身份。\n"
        "自测只验证数字链路，不证明 MEMS 接线、声学 SNR 或板卡电压正常。\n\n"
        "5  实采与记录\n"
        "实采数据先检查直流、交流电平、削顶和相邻重复值。\n"
        "导入真实 128 阵元坐标后再定位、波束处理和视频校准；不猜测螺旋几何。\n"
        "保存诊断报告、UART 日志和录制清单，另记位流校验值及实际电压。\n"
        "硬复位可能重用 epoch，重新启动主机接收；不要合并复位前后的同号会话。\n"
        "相对时间 t=(64×frame_id+63−2285.5)/3072000 s 仅对匹配参考位流且 bit2=0 时有效；非 UTC。\n\n"
        "6  相机替换\n"
        "当前选择 OV5640 120°无畸变商品版本，经 FPC24 转排针到开发板。\n"
        "M128 v1 不含视频；MVID v1 已实现并完成仿真验证，实板采集仍需电气、SCCB 与板级实现确认。\n"
        "声学定位、镜头内参/畸变、阵列到相机外参及曝光时间对齐分别验收。"
    );
}

} // namespace MicArray::Array128
