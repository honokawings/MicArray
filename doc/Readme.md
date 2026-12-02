# MicArray 上位机功能文档

本文档记录 MicArray Qt6 上位机的核心功能、协议假设、模块边界、测试与发布方式。后续每次功能更新、协议调整、UI 调整、测试策略变化或发布流程变化，都必须同步更新本文档的“变更记录”。

## 维护规则

- 每次功能更新必须在“变更记录”追加一条记录。
- 记录格式：日期、类型、影响模块、变更摘要、验证方式。
- 如果改动涉及协议字段、帧格式、默认配置、设备连接方式或发布脚本，必须同步更新对应章节。
- 如果实现与 `refer/音频矩阵通信协议.md` 不一致，必须在本文档写明原因和联调结论。

## 系统定位

MicArray 是面向自适应降噪麦克风阵列定向拾音设备的 Qt6 Widgets 工业上位机。上位机通过 TCP 连接设备 PS 端，接收实时音频/视频数据，维持心跳，完成双点降噪、声源定位和同步音视频录制，也可以打开已录制的文件重新分析。

系统通信链路：

```text
PL / FPGA <-> PS / ARM <-> Qt6 上位机
           DMA/GPIO       TCP
```

PS 作为 TCP 服务端，上位机作为 TCP client。协议文档说明 PS 只支持单 client 连接。

## 默认连接参数

| 连接方式 | IP | 端口 |
|---|---:|---:|
| 有线 | `192.168.2.10` | `9968` |
| 无线 | `192.168.5.1` | `9968` |

在左上角选择常用设备地址，或直接输入主机名、IP 和端口。连接时保存地址、端口及自动重连选项。

## 音频阵列格式

当前音频帧采用 48 通道阵列格式：

- 阵列芯片：MMICT5848。
- 采样率：默认 `48 kHz`。
- 阵列输入通道数：`48`。
- 芯片输出：24 bit I2S。
- FPGA 传输格式：每通道按 32 bit 小端样本传输。
- 单个采样点：`48 * 4 = 192` 字节。
- 单个 TCP 音频帧包含 `200` 个采样点。
- 单帧 payload：`48 * 4 * 200 = 38400` 字节，即 `0x9600`。
- 音频数据排列方式：采样点 0 的通道 0-47，随后采样点 1 的通道 0-47，依次到采样点 199；每个通道样本为 32 bit 小端。

如果联调确认 FPGA 实际发送小端格式，只允许在 `src/media/audioframedecoder.*` 集中调整，不应把端序逻辑分散到 UI 或设备层。

## 核心模块

### 应用基础设施

路径：

- `src/app/appsettings.h`
- `src/app/appsettings.cpp`
- `src/app/logger.h`
- `src/app/logger.cpp`

功能：

- 使用 `QSettings` 保存连接、外观、监听、降噪、定位和视角校准设置。
- 使用文件日志记录关键运行事件。
- 日志按日期写入系统应用数据目录。
- 开发者解锁后，可在“诊断”中查看最近 200 行会话日志并导出诊断包。

### 协议层

路径：

- `src/protocol/protocolcodec.h`
- `src/protocol/protocolcodec.cpp`

功能：

- 编码上位机心跳帧。
- 编码上位机控制帧：业务层提供 6 路控制值，线协议末尾两个 `int16` 保留字段固定填零。
- 流式解析设备上传的音频帧和视频帧。
- 支持 TCP 半包、粘包、错位帧头恢复。
- 只要帧头、payload 长度和帧尾完整合法，即使帧类型不是当前业务支持类型，也会保留为结构化帧供协议诊断使用。
- 解析错误以结构化错误返回，避免阻塞 UI。

当前帧类型：

| 类型 | 数值 | 方向 | 用途 |
|---|---:|---|---|
| Audio | `0xee11` | 设备 -> 上位机 | 音频数据帧 |
| Video | `0xee22` | 设备 -> 上位机 | 视频数据帧 |
| Heartbeat | `0xcc00` | 上位机 -> 设备 | 心跳帧 |
| Control | `0xcc11` | 上位机 -> 设备 | 控制帧 |
| PlPs | `0xeeff` | PL <-> PS | PL/PS 固定帧 |

协议层字段端序：

- 所有帧协议多字节字段统一按小端解析和编码。
- 帧头语义值：`0x7e7e`，帧内字节为 `7e 7e`。
- 帧类型：小端，例如 `0xee11` 在帧内为 `11 ee`。
- payload 长度：小端 32 bit，例如 `192` 在帧内为 `c0 00 00 00`。
- 时间戳字段：小端 32 bit。
- 控制帧 8 个 `int16` 线字段：小端；接口 0-5 来自业务层，字段 6-7 固定为零。
- 音频帧、心跳帧、控制帧帧尾语义值：`0x0d0a`，帧内字节为 `0a 0d`。
- 视频帧总长度为 `16 + payloadLength + 2`；帧尾第一个字节固定为 `0a`，第二个字节可为任意 `0x00~0xff` 值但必须存在。解析器仅校验第一个字节，收到完整两个尾字节后才提交帧。
- 视频帧诊断和 `rawFrame` 保留两个实际尾字节，帧尾后预览从第二个尾字节之后开始；视频尾错误期望值显示为 `0A ??`。音频、心跳和控制帧仍严格要求 `0a 0d`，例如音频 `0a 00` 会被拒绝。
- 当帧尾不匹配时，协议日志会显示实际读到的无效帧尾值和期望值。

### 原始音频与声源定位

设备应输出 48 路原始阵元数据。工作台使用固定的 48 kHz 采样率和 Raw48 软件波束形成，按 6×8 阵列、5 cm 阵元间距及 343 m/s 声速生成目标 A 与干扰 B1、B2。每组方向使用连续角度与分数延时。拖动视频标记会直接更新软件波束方向。

实时接入和离线回放时，降噪始终处理输入音频。声源定位默认同时开启，在“声源定位”页取消勾选“启用声源定位”即可单独关闭，下次启动沿用上次选择。关闭后热力图清空，降噪、监听、视频和录制继续工作。切换页签不会改变启停状态。两个处理线程各有队列，定位积压时优先保证降噪和播放连续，定位恢复后从完整的连续音频窗重新估计。原始录制在数据进入处理队列前进行。

### 同步音视频录制

在“源选择”中使用“实时设备”，连接后点“开始录制”，选择 `.mav` 文件位置。任一页签都可以点击顶部“停止录制”。保存期间可继续查看实时画面，文件写入成功后即可选择“分析上次录制”。设备断开时会先处理已接收的末帧，关闭窗口会等待当前文件保存完成。

| 内容 | 文件中的表示 |
|---|---|
| 音频 | 增益和降噪前的全部 48 路，每个样本保留协议的四个字节。逐帧字节重排后使用 DEFLATE 无损压缩，压缩无收益时保留原始帧。 |
| 视频 | 原样保存设备 JPEG，避免再次编码。 |
| 时间轴 | 两轨共享协议秒、微秒时间戳，索引按设备时间排序，保留帧间间隔。 |
| 完整性 | 每帧带校验值，索引与结束时间带 SHA-256 校验。两轨均收到数据且文件成功提交后，录制才算完成。 |

`src/media/avsession.cpp` 在后台写盘，待写数据上限为 64 MiB。缓存用尽、写盘失败或缺少任一轨时会提示原因。文件使用 `QSaveFile` 原子提交，写入失败时已有的目标文件仍可用。

### 离线分析

在“源选择”中切到“离线录制文件”并打开 `.mav`，或点击“分析上次录制”。工作台在后台校验文件，按设备时间播放两轨。顶部可暂停、继续和重播，点击或拖动时间轴可跳到指定位置，方向键可微调。暂停会同时暂停声音，并允许查看指定时刻的视频。选文件时取消或打开失败后可继续使用原文件。

在降噪和声源定位页也能操作播放条，可反复播放同一段原始信号，调整双点系数、拖动方向标记、切换监听源和调整定位网格精度。切换实时与离线来源会清空上一来源的频谱、视频和处理历史。

### 降噪与监听

启动时默认选中“降噪处理”。正方形面板横向调整 B1、纵向调整 B2，两个系数均在 0 至 10 之间线性变化，中心对应 (5, 5)。B1 数值显示在横轴右下方，B2 数值显示在纵轴左上方，从绘图区内拖动或用方向键调整时，两个数值同步更新。方向键可微调，按住 Shift 可加大步长。升级后，旧配置中超过 10 的双点系数会按 10 使用。在此页点击可选中视频里的 A、B1 或 B2，拖动或使用方向键调整拾音方向。拖动标记时可按 Esc 取消这次移动。按 Home 可把所选标记移回画面中心。在定位和校准页点击画面时，拾音方向会保留。降噪使用双点抑制，并复用声源定位的视角校准。

在视频标记下方的“外置参考”一行勾选“接入 B2”可把电脑麦克风用作第二路干扰参考，B2 系数继续控制这一路的抑制强度。视频会隐藏 B2 标记和虚线，取消勾选后恢复原方向。在开发者模式下，可从“参考输入”选择麦克风，并拖动“参考增益”调节输入电平（−60 至 +48 dB，初始 0 dB）。首次使用列表中的第一台麦克风，手动选择后按设备名称记忆。首选设备缺席时自动使用第一台，重新接入同名设备后自动切回。没有可用麦克风时，页面提示缺少输入，B2 暂时静音。

同步录制的 `.mav` 保存阵列原始音频和视频。回放期间如开启外置参考，B2 取当时接入的麦克风声音。

A 周围的绿色虚线表示增强波束的参考拾音范围，B1、B2 周围的橙色和紫色虚线表示两个干扰参考波束的拾音范围。默认 100% 对应 2 kHz 时阵列主瓣的半功率边界（约 −3 dB），在阵列正前方的水平半宽约 11°、垂直半宽约 15°。转向、相机视角或画面尺寸改变时，轮廓会随投影更新。对范围较广的声源，可拖动标记使主要发声区域落在圈内。低频波束较宽，高频波束较窄，实际降噪量还取决于信号及抑制系数。

进入开发者模式，在“降噪处理 → 降噪抑制”中拖动“虚线范围”，可同步调整三个圈的显示大小（50% 至 200%）。方向键每次调整 5 个百分点。拖动时画面实时预览，松手后保存。退出开发者模式和重启后均沿用所设范围。将滑块调回 100% 可恢复标准参考轮廓。此设置仅作用于视频叠加层。

设备连接下方可选择监听源、调节增益和开关声卡监听。默认监听原始阵元 CH0，也可选择目标声源 A、抑制方向 B1、抑制方向 B2 或降噪输出。视频下方的频谱随所选音源更新。拖动增益滑块可调节监听音量，松手后保存。滑块获得焦点时，方向键每次调整 0.5 dB。进入开发者模式后可调节缓冲时间（50 至 1000 ms）。

频谱右侧的 48 个圆点按阵列物理位置排列，共 6 行、8 列，从左上角 CH0 逐行到右下角 CH47。圆点的颜色随各通道均方根电平从紫、蓝、青、绿、黄过渡到红，默认映射 −72 至 0 dBFS。解锁开发者模式后，在“设置 → 阵元色标范围”调整上下限即可预览效果，保存后重启仍生效。超出范围的电平使用端点颜色，读数仍显示实际电平。点击圆点，或聚焦阵列后按方向键，会选中对应阵元并将监听源切到“原始音频”，方框标出当前原始通道。监听关闭时也可查看电平和频谱。暂停或播完后仍可切换通道，用最近的样本重画频谱。再次启动会恢复上次的监听源和原始通道。

开发者在“降噪处理”的节点选择器中选择“降噪抑制”可调整双点系数，选择带通滤波、LogMMSE 或 AGC 可调整相应参数。退出开发者模式后仍可在同一页调整双点系数和视频标记。

### 设备通信层

路径：

- `src/device/deviceclient.h`
- `src/device/deviceclient.cpp`
- `src/device/networkworker.h`
- `src/device/networkworker.cpp`
- `src/protocol/protocolworker.h`
- `src/protocol/protocolworker.cpp`

功能：

- `DeviceClient` 作为 UI 线程门面，不再直接持有 `QTcpSocket`。
- `NetworkWorker` 在专用 `QThread` 中创建并持有 `QTcpSocket`、心跳定时器和重连定时器，负责连接、断开、读写和心跳。
- `NetworkWorker` 将 `QTcpSocket` 读缓冲限制为 `8 MB`，在接收吞吐异常或协议线程处理不及时的情况下，通过 Qt/系统 TCP 流控限制应用侧无界内存增长。
- `ProtocolWorker` 在专用 `QThread` 中持有 `ProtocolCodec`，负责 TCP 字节流解析和帧分发。
- 网络线程到协议线程之间采用 ACK 背压：网络线程累计已投递但协议线程未确认的字节数，超过 `4 MB` 时暂停读取 socket，降到 `2 MB` 以下后恢复读取，避免 queued `QByteArray` 无界堆积。
- 支持手动连接、断开和自动重连。
- 连接成功后每 1 秒发送心跳帧。
- 收到 TCP 数据后，网络线程只执行 `readAll()` 并通过 queued signal 投递给协议线程，避免 UI、音频或视频处理阻塞 TCP 接收。
- 音频帧、视频帧通过 Qt signal 分发到媒体层。
- 协议模块保留未知帧的诊断事件，仅音频和视频类型进入工作台。
- 维护状态机、收包时间、字节计数、帧计数和解析错误计数。
- 维护协议解析链路指标：累计接收字节、累计成功解析字节、累计主动丢弃字节和当前协议缓冲区残留字节，用于定位 TCP 吞吐、帧错位和协议字段异常。
- 手动断开和对象析构会同步投递到网络线程执行断开请求，避免退出线程时遗留未处理的 socket 断开操作。

状态机：

```text
Disconnected -> Connecting -> Connected
Connected -> Disconnected
Connected -> Reconnecting -> Connecting
Connecting -> Error
```

### 界面与开发者模式

输入设备地址和有效端口后，可在端口框按回车连接。更换端口后，旧连接错误会清除。在设备地址、端口、音视频来源和定位网格上滚动页面时，当前选择会保留。

开发者模式下，“实时定位”和“视角校准”分别整页滚动，缩小窗口后仍可回到顶部开关或访问末尾参数。切换带通、LogMMSE 和 AGC 时，参数区的高度按所选节点调整。视频边缘的校准编号会移到画面内侧。

左上方的设备连接和监听面板按内容固定高度。监听源在上，增益滑块在下。改变窗口高度时，左侧剩余空间分配给功能页签。双点抑制绘图区与视频标记下拉框占满标签右侧的可用宽度，右边距与“源选择”页一致。拖宽侧栏时绘图区同步放大并保持正方形，窗口高度不足时可向下滚动。控制区与显示区的宽度、视频与监听区域的高度、频谱与阵元电平的宽度均可通过分隔线调整，重新启动后恢复上次比例。分隔线获得焦点后可用方向键微调，按住 Shift 加大步长。双击或按 Home 可恢复该分区，“设置 → 恢复默认布局”可恢复全部分区。

“声源定位”的滑块只调节热力图网格，向左更精细，向右计算量更小。共 40 档，从 16 × 9 到 640 × 360，每档增加 16 列和 9 行。开发者可独立设置更新周期、分析窗或自定义行列数。调整滑块时，更新周期和分析窗保持原值。高密度网格的实际出图速度取决于计算耗时。

监听增益、外置参考增益、定位网格和虚线范围滑块均支持双击复位。用键盘操作时，聚焦滑块后按 Ctrl+Home 即可恢复该项的默认值。两项增益初始均为 0 dB，定位网格为 64 × 36，虚线范围为 100%。解锁开发者模式后，打开“设置 → 滑动条默认值”可修改各项默认值。保存后继续使用当前参数，下次复位时才应用新默认值。重启后仍保留设置。定位网格可指定精确的列数和行数。

首次使用时，选择“设置 → 开发者模式”，输入初始管理员密码 `admin`。解锁后可从“设置 → 修改管理员密码”输入当前密码和两遍新密码。普通安装按当前 Windows 用户保存更改。已有机器级密码的部署优先使用机器密码，改动机器密码需要写入该配置的权限。

解锁后可调整降噪处理链、定位参数、四点视角校准，导入导出校准文件，并查看诊断日志。使用“退出开发者模式”立即收起这些入口。每次启动都需要重新解锁。

需要为本机所有用户统一配置密码时，Windows 管理员可用提升权限的 PowerShell 运行以下命令。发布包内对应脚本在 `admin` 文件夹。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\set-developer-password.ps1
```

机器级配置保存在 64 位 `HKLM\SOFTWARE\MicArray\MicArray\developer`，用户级配置保存在 `HKCU\SOFTWARE\MicArray\DeveloperAccess\developer`。两者均保存随机盐与 PBKDF2-SHA256 校验值。若已有配置损坏或不可读取，应用会提示错误并保持锁定。

## 发布脚本

路径：

- `scripts/package-release.ps1`
- `scripts/Readme.md`

默认命令：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\package-release.ps1
```

脚本功能：

- 配置 Release 构建目录。
- 构建 `MicArray.exe`。
- 构建并运行测试。
- 调用 `windeployqt` 收集 Qt 运行库和插件。
- 生成 `RELEASE.txt`。
- 输出发布目录和 zip 包到 `dist/`。

每次打包生成独立目录和 ZIP，包含可执行程序、Qt 运行库及插件、发布清单和管理员密码配置脚本。

常用参数：

```powershell
.\scripts\package-release.ps1 -SkipTests
.\scripts\package-release.ps1 -NoZip
.\scripts\package-release.ps1 -CMakePrefixPath "D:\Application\ProgramingIDE\Qt6\6.11.1\mingw_64"
```

## 测试

测试目录：

- `tests/protocol/test_protocolcodec.cpp`
- `tests/device/test_deviceclient.cpp`
- `tests/media/test_media.cpp`
- `tests/media/test_avsession.cpp`
- `tests/ui/test_dashboard.cpp`、`test_processingworkspace.cpp`、`test_developeraccess.cpp`、`test_arraylevelwidget.cpp`

测试覆盖：

- 协议心跳帧编码。
- 协议控制帧编码。
- 音频/视频帧解析。
- TCP 半包、粘包和错误恢复。
- 模拟 TCP 服务端连接、心跳和收帧。
- 未连接时控制帧发送失败。
- JPEG 解码和坏帧错误。
- 48 通道、200 采样点、38400 字节音频 payload 解码。
- 选中通道监听 PCM 转换。
- 阵列平均幅值窗口和归一化计算。
- 音频输出格式配置。
- 多通道 WAV 头、通道交织、自动分段、JSON 清单、不覆盖策略和文件写入异常。
- 录制工作线程的开始/停止顺序、有界队列、队列溢出、格式错误和启动失败处理。
- 降噪 FPGA CH0-CH3 兼容解码、Raw48 CH0–CH47 分数延时波束形成、跨帧连续与模式/采样率重置、连续角度系数、方向码兼容映射、固定/自适应维纳、单点与双点独立系数、静音与退化输入数值稳定性。
- 四阶带通的通带/阻带和状态重置；降噪工作对象的启停、后处理顺序、监听关闭、绘图节流、监听增益饱和、频谱峰值、固定发布参数、防滚轮误操作、视频点击与切源清理。
- 回环 TCP 与主窗口联测，覆盖地址输入、拒绝连接后重试、断线末帧保存、重连丢弃半帧、录制文件重放和实时/离线数据隔离。
- 初始密码、改密失败和取消、用户与机器密码的优先级、跨窗口改密以及重启后的登录。
- 后台打开和保存、跨页暂停、拖动与键盘定位、短片段尾音，以及诊断包并发导出、同名文件和失败清理。
- Raw48 无损往返、跨轨时间戳排序、损坏文件与缺轨检测、暂停继续、开发者锁定与退出、二维控件、共享视频与监听频谱。
- 帧尾后 16 字节在同一 chunk、跨 chunk 和连接清理场景下的调试预览。
- 多基线相干 SRP 的二维位移分组、有效通道门控、中心与视场边缘非网格单声源 `<0.5°` 连续精化、1/2/4 个异常通道、5 dB 噪声与单反射、8 种确定性漫射场、4 个单频点和临界带宽输入拒绝、定位/热力图跨帧共享峰及小网格缓存失效。
- 神经主峰模型校验、非法/非有限输入旁路、导出黄金前向、`9×9` 局部 sinc-SRP 补丁、关闭时物理路径不变、低物理可靠度旁路、采用结果不越过 `1.5°/2.5σ/97%` 安全包络、热力图向最终方向重心化与半功率面积收缩，以及离线/实时开关、强度持久化和实时重配置生效。
- 实时/高精度空间模式持久化、实时工作线程完整协方差传播、静音清图、无效采样格式清历史、时间戳回退恢复、配置/启停 generation 拒绝、工作线程网格峰一致性、低分辨率亚网格峰、滚转/相关 Hessian 投影、热力图重绘缓存，以及 Release `640×360` 的 `100/200 ms` 性能门禁。

每个 Qt 测试的逐项结果会写入对应构建目录的 `test_*-results.txt`。可用以下命令复查。

```powershell
cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug
ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure
cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Release --target test_analysis
ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Release -R test_analysis --output-on-failure
python -m unittest discover -s tests/tools -p "test_*.py" -v
python tools/mock_device_server.py --self-test
```

## 模拟服务端

独立测试程序路径：

- `tools/mock_device_server.py`

该程序是纯 Python 标准库命令行脚本，不加入 CMake，不链接 Qt，也不复用上位机 C++ 模块。它模拟 PS TCP 服务端，一次只接受一个 client，用于验证上位机连接、心跳、控制帧、48 通道音频解析、同步录制和离线回放。

快速启动：

```powershell
python tools\mock_device_server.py --host 0.0.0.0 --port 9968 --pattern gradient
```

上位机测试连接：

- 在设备地址框直接填写 `127.0.0.1`。
- 端口填写 `9968`。

自检命令：

```powershell
python tools\mock_device_server.py --self-test
```

视频测试资源：

- `tools/assets/mock_video_1920x1080.jpg` 是随模拟服务端提供的 `1920x1080` 工业测试图，包含彩色条、灰阶、网格和分辨率标识，用于观察上位机的视频解码、缩放和显示。
- `tools/generate_mock_video_pattern.ps1` 用于重新生成该测试图；日常运行不需要执行该脚本。
- 服务端从 `mock_device_server.py` 所在目录相对定位并一次性读取该资源，将其作为不透明字节缓存和发送，因此启动位置不影响资源查找。
- 模拟服务端的视频帧在 payload 后追加 `0A 00`；接收端接受首字节为 `0A` 的任意完整双字节视频帧尾。
- 连接模拟服务端后，工作台应显示测试图并保持其原始宽高比。
- Python 模拟服务端不解析或验证 JPEG 编码内容；JPEG 是否可解码由 Qt 上位机的 `QImage::loadFromData` 在接收端确认。

常用参数：

```powershell
python tools\mock_device_server.py --pattern gradient --audio-fps 20
python tools\mock_device_server.py --pattern single-hot --hot-channel 17 --no-video
python tools\mock_device_server.py --pattern checker --audio-fps 10 --jitter-ms 20 --verbose
python tools\mock_device_server.py --video-fps 1
```

压力/吞吐模式示例：

```powershell
python tools\mock_device_server.py --stress-mode normal --duration 60 --audio-fps 240 --video-fps 1
python tools\mock_device_server.py --stress-mode sustained --duration 60
python tools\mock_device_server.py --stress-mode sustained --target-mbps 100 --duration 60 --stats-interval 1
python tools\mock_device_server.py --stress-mode burst --burst-size-mb 64 --burst-interval 1 --duration 60 --no-video
```

- `normal` 模式保持既有 `--audio-fps` / `--video-fps` 的 FPS 调度节奏，只是在指定时长内补充统计输出，不主动改写原有发送节拍。
- `sustained` 模式在 `--target-mbps 0`（默认）时表示不限速持续发送；上例第二条命令用于连续 60 秒的无限速发送压测。
- `sustained` 模式在设置 `--target-mbps 100` 后，会按十进制 `100 Mb/s` 目标做速率整形；上例第三条命令用于连续 60 秒的 100 Mb/s 压测。
- `burst` 模式按 `--burst-size-mb` 和 `--burst-interval` 发送音频突发；上例第四条命令表示每秒发送 1 次、单次目标 `64 MiB` 的突发流量并持续 60 秒。

压力参数说明：

| 参数 | 说明 |
|---|---|
| `--stress-mode` | 默认值：`normal`。压力模式：`normal` 维持原始 FPS 节奏，`sustained` 追求持续吞吐，`burst` 发送周期性突发。 |
| `--duration` | 默认值：`0`。测试持续时间，单位秒；`0` 表示不限时，通常建议压测显式给出持续时长。 |
| `--target-mbps` | 默认值：`0`。仅 `sustained` 模式使用的目标吞吐，单位十进制 `Mb/s`；`0` 表示不限速。 |
| `--stats-interval` | 默认值：`1.0`。周期统计输出间隔，单位秒，用于打印阶段性吞吐、帧率和阻塞信息。 |
| `--burst-size-mb` | 默认值：`32.0`。`burst` 模式单次突发目标大小，单位 `MiB`；实现按完整音频帧向上取整，避免发送截断帧。 |
| `--burst-interval` | 默认值：`1.0`。`burst` 模式两次突发之间的计划间隔，单位秒。 |

单位约定：

- 文档中的 `Mb/s` 按十进制计算，即 `1 Mb/s = 1,000,000 bit/s`。
- 文档中的 `MiB` 按二进制计算，即 `1 MiB = 1024 * 1024 bytes`。
- 周期统计中的 `tx` 表示当前统计窗口的瞬时发送吞吐；会随 `--stats-interval` 改变而变化。
- 会话摘要中的 `average`（日志字段显示为 `avg`）表示整个会话的平均发送吞吐。
- 会话摘要中的 `peak` 表示所有统计窗口中出现过的最大 `tx`。
- 周期统计中的 `blocked` 表示累计发送阻塞时间；会话摘要中的 `blocked=A/B` 表示阻塞发送次数 / 总发送次数。
- `max_send` 表示单次 `sendall()` 观测到的最长耗时。
- `bursts` 表示已完成的突发次数。
- `burst_bytes` 只统计已完成突发的字节数；如果会话在突发中途结束，最后一段不足目标大小的部分不会计入该字段。
- `overruns` 表示突发模式下计划下一次发送时刻已经被当前工作拖过的次数，可用于判断是否跟不上设定节奏。

压力模式发送的数据仍然是完整、合法、可被上位机协议层解析的音频/视频协议帧，不会为了追求吞吐而发送截断或伪造帧。压测结果可用于发现上位机链路、协议解析和 UI 处理瓶颈，但不能替代真实设备、真实网络拓扑和现场链路条件下的最终验收。

模拟音频格式：

- 帧类型：`0xee11`。
- payload 固定 `38400` 字节，即 `0x9600`。
- 单帧包含 `200` 个采样点。
- 每个采样点包含 48 通道，每通道 4 字节。
- 数据排列方式为通道 0-47 依次排列，并按采样点重复 200 次。
- 每通道样本使用 32 bit 小端格式。
- 默认发送可听、可观察的有符号正弦复合信号；不同通道带有轻微频率和相位差，幅值模式仍由 `gradient`、`pulse`、`single-hot`、`checker` 控制。
- 默认 `--audio-fps 240`，对应 `200` 采样点/帧下约 `48 kHz` 的模拟采样节奏；需要降低联调压力时可手动减小。
- 默认 `gradient` 模式让通道编号越大平均幅值越高，便于观察 6x8 阵列热力图归一化效果。
- `pulse` 和 `single-hot` 可用于验证指定通道监听、峰值统计和热力图响应。
- `checker` 可用于验证阵列通道编号和颜色映射是否错位。

模拟服务端会解析并打印上位机发来的：

- `0xcc00` 心跳帧。
- `0xcc11` 控制帧，包括 8 路 `int16` 控制值和原始 hex。

建议验证点：

- 连接状态应变为已连接。
- 服务端控制台应每秒收到心跳。
- 工作台预览显示模拟视频，监听频谱随音频更新。
- 在“源选择”录制一段同时包含声音和图像的文件，打开该文件后可断开设备，重新调整双点降噪或定位速度。
- `--no-video` 可验证停止录制时的缺轨提示。

## 参考资料

- `refer/音频矩阵通信协议.md`
- `refer/TCP_audio+video.vi`

协议文档是第一可信来源。LabVIEW VI 是二进制文件，只作为功能线索参考。

## 变更记录

| 日期 | 类型 | 影响模块 | 变更摘要 | 验证方式 |
|---|---|---|---|---|
| 2026-12-03 | 开发者降噪页对齐 | UI | 处理节点、二维面板、视频标记和外置参考共用两列布局。虚线范围与参考增益的滑轨和读数对齐，设备选择标签改为“参考输入”。 | 普通与开发者模式、侧栏宽度切换、标签与字段对齐 |
| 2026-12-03 | 工作台布局与交互复核 | UI | 统一启动与切换主题时的字号，修正紧凑窗口下的表单滚动、滚轮误改设置、坐标轴误触和视频边缘标注。拖动方向标记可按 Esc 撤销，参数滑块可按 Ctrl+Home 复位。 | 深浅主题、100% 与 150% 缩放、键盘与鼠标、模拟连接与离线回放、开发者模式 |
| 2026-12-02 | 降噪页随侧栏伸展 | UI | 正方形绘图区与视频标记下拉框共用可伸展的字段列，右边距与源选择页一致。 | 三档侧栏宽度、矮窗滚动与开发者节点切换 |
| 2026-12-02 | 降噪页控件对齐 | UI | 双点系数移到对应坐标轴旁，绘图区和视频标记下拉框两侧对齐，外置参考选择移到下拉框下方。 | 宽窄侧栏、开发者模式、轴旁读数与键盘操作 |
| 2026-12-02 | 双点抑制与外置参考 | UI、降噪、设置 | 双点系数改为正方形线性 0–10 控件。阵元使用可调彩色色标。支持将可调增益的外置麦克风接入 B2，并联动方向标记与监听。 | 面板缩放和端点、色标预览与保存、设备选择、PCM 转换、B2 切换、配置恢复 |
| 2026-12-02 | 滑块手柄与双击复位 | UI、设置 | 修复圆形手柄在紧凑行内的裁切。开发者可设置增益、网格和虚线范围的双击默认值。 | 深浅主题及缩放渲染、端点、双击、取消编辑、重启恢复 |
| 2026-12-02 | 窗口缩放与定位网格调整 | UI、定位 | 固定设备和监听面板的内容高度，纵向排列监听源与增益，收紧双点抑制区域并修复来源列表裁切。定位网格细分为 40 档，更新周期独立设置。 | 面板缩放、来源弹窗、网格端点、周期与设置恢复回归 |
| 2026-12-02 | 阵元电平与原始通道监听 | UI、媒体、设置 | 频谱旁显示 48 路阵元电平，点选阵元即可切换原始音频和频谱。工作台移除功能框标题，保留控件标签、状态和辅助功能名称。 | 通道映射、电平计算、暂停换道、设置恢复、分隔线和深浅主题 |
| 2026-12-02 | 调整方向虚线范围 | UI、配置 | 开发者可用滑块同步调整 A、B1、B2 的参考轮廓显示大小，比例按用户保存。 | 实时预览、键盘微调、模式切换、设置恢复及无效设置兼容 |
| 2026-12-02 | 方向范围与独立定位开关 | 阵列、UI、定位、回放 | 增强与抑制点显示 2 kHz 半功率轮廓。实时和回放均持续降噪，可单独启停定位并记住选择。 | 48 路合成声波、摄像机投影、并行处理、队列积压、校准中断及设置恢复 |
| 2026-12-02 | 监听输出调整 | UI、媒体、设置 | 监听源与增益滑块并列显示，所有用户可直接调节监听音量。开发者模式直接显示缓冲时间。 | 鼠标拖动、键盘步进、旧增益恢复、播放缓冲连续性及紧凑布局 |
| 2026-12-02 | 工作台分区与定位速度 | UI、定位、媒体、设置 | 合并开发者降噪节点编辑，监听输出独立成卡并默认使用原始音频。五档速度联动周期、网格和分析窗，按实测开销调度。面板支持拖动、键盘调整及布局恢复。 | 深浅主题与紧凑窗口、布局持久化、监听源、合成 48 路定位及交互回归 |
| 2026-12-01 | 工作台交互复核 | UI、设备、媒体、权限 | 增加初始密码和应用内改密、连接错误反馈、跨页播放时间轴与后台文件校验和保存。修复断线末帧、回放监听、方向标记和校准切页。 | 密码持久化、协议分包与断线重连、录制回放、处理控件、深浅主题与小窗口 |
| 2026-12-01 | 发布工作台 | UI、媒体、设置、发布 | 合并降噪、热力定位、原始音视频录制和离线重处理；新增时间戳对齐的 MAV 无损录制、二维抑制系数、开发者密码及诊断入口。 | Qt Test、TCP 回环录制/回放、Python 工具测试、模拟设备自检、Windows Release 打包 |
| 2026-08-02 | Raw48 软件波束形成 | 媒体、配置、UI、测试、文档 | 降噪新增可选 Raw48 CH0–CH47 软件波束形成：按 6×8、5 cm 阵列和 343 m/s 声速，以四点三次 Lagrange 分数延时、共享因果参考延时生成时间对齐的 A/B1/B2，并沿用现有维纳、后处理、监听、绘图和录制流水线；连续实际角度直接更新系数，输入模式/采样率变化重置 DSP 历史，Raw48 可选复用实时定位针孔校准。FPGA CH1/CH2/CH3 兼容路径保持不变，Raw48 要求设备预先输出原始 48 阵元通道，控制协议不变且不发送 FPGA 模式切换命令。 | Debug 全量构建、6 个 CTest、Python 工具测试、模拟服务端自检、`git diff --check`（不等同于真实 FPGA、阵列或室内声学验收） |
| 2026-08-02 | 降噪监听缓冲与多来源录制 | 媒体、配置、录制、UI、测试、文档 | 降噪监听接入有界 PCM16 预缓冲（默认 250 ms、范围 50..1000 ms、两倍上限、溢出丢旧、短写留尾）；录制支持互斥的阵列/降噪阶段来源、组合多通道或独立单声道 WAV 与轨道清单；快捷按钮复用唯一录制器和录制页配置，降噪录制在切页后保持 DSP 后台处理，任一写入器失败全停；错误详情跨快捷状态刷新保留，主窗口客户区支持 1366x768。阵列 gain-adjusted 输入与默认组合布局保持兼容。 | Debug 全量构建、6 个 CTest、Python 工具测试、模拟服务端自检、`git diff --check`（不等同于真实声卡或现场设备自动验收） |
| 2026-07-31 | 实时可信声源判定修复 | 分析、配置、UI、测试、文档 | 移除绕过用户配置的固定 `0.15` 相干性硬门槛，使综合可信阈值成为唯一可调接受门限；实时默认由 `0.45` 安全迁移为 `0.40`，保留旧自定义值及离线默认；控件改为“可信判定阈值”、步进 `0.02`，增加误报权衡说明和滚轮保护。 | 低相干准确峰/高低阈值回归、静音/漫射/窄带/通道不足反例、配置迁移与非法值测试、UI 持久化/滚轮测试、Debug 构建与全量 CTest、训练器自检、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-31 | 实时定位可信显示与环形伪影修复 | 分析、UI、线程、测试、文档 | 修复相对归一化峰值被全色阶显示、却未通过物理可信门控时造成的状态歧义：响应新增同窗口可信标志，不可信候选保留形状但以冷色弱显示，状态显示候选可靠度与门限；神经主峰增强在 `2σ..3σ` 平滑恢复原始响应，消除硬 `3σ` 截断造成的绿色环形伪影，同时保持峰外逐值不变。 | 边界连续性/峰外不变/主峰收缩分析测试、边缘可靠度工作线程契约测试、可信与不可信颜色 UI 测试、Debug 构建与全量 CTest、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-31 | 实时定位控制区与热力聚焦 | UI、配置、测试、文档 | 声源定位右侧改为“实时定位 / 视角校准”双页签，视频视角参数和四点校准统一放入校准页；新增默认 `1.5`、范围 `0.5..4.0` 的显示专用热力聚焦幂次并持久化；四点明细表固定四行常显、七列拉伸且不再纵向滚动。 | 设置非法值/往返测试、热力肩部抑制与峰值保持测试、页签归属/无工作线程副作用/四行可见性测试、Debug/Release 构建与全量 CTest、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-31 | 神经 SRP 主峰后处理 | 分析、UI、配置、训练、测试、文档 | 在物理连续峰后新增无运行时依赖的 `93→48→24→6` 残差 MLP，使用自适应 `9×9` sinc-SRP 补丁预测受限方向残差和峰宽；增加置信度、`1.5°`、`2.5σ` 与物理分数门控及以最终方向重心化的 `3σ` Mahalanobis 热力图核，离线/实时均可持久化开关和调节强度。量化模型在含默认时序平滑、交叉分层和每桶最少 24 样本的生产等价 4096/512/512 仿真中，中位误差相对网格改善 41.5%、相对物理连续峰改善 0.43%，P95 持平。 | 模型训练与分桶校验报告、训练器确定性/成对回滚/运行时 parity 自检、实时重配置与热力图重心回归、Debug/Release 构建、全量 CTest、Release 性能门禁、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-31 | 单声源空间超分辨定位 | 分析、音频、UI、配置、线程、性能、测试、文档 | 默认定位器升级为通道质量门控、同位移相干 PHAT、多基线 SRP、全组八点 sinc 连续精化、全阵列宽带相干门控及完整 Hessian 可靠度；时间平滑进入相关目标函数，定位、真实响应补算和 UI 峰保持同源；UI 支持滚转与相关协方差亚网格峰、generation 防回灌和成品缓存；新增可持久化的实时增强/高精度模式，离线固定高精度，并拒绝通道不足、窄带歧义和多种漫射空间证据。Release `640×360` 中位约 80/114 ms。 | Debug/Release 构建与全量 CTest、两档 Release 性能门禁、UI 缓存门禁、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-29 | 降噪标记角度坐标修复 | 分析、UI、测试、文档 | 修复默认 `180°` 视场仍使用近奇点针孔投影导致角度压缩、边缘角度突变和 `±90°` 标记异常的问题；新增独立角度线性广角正反投影，降噪视频的绘制、点击和普通/全屏拖动统一使用该模型，画面边缘准确对应中心方向 `±90°`，其他校准链路继续使用原针孔模型。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-29 | 降噪数据流横向节点链 | UI、测试、文档 | 数据流页签的四个节点改为无滚动的单行横向处理链，卡片随视口宽度动态等分并同时显示；降噪抑制仍固定首位，带通、LogMMSE、AGC 保持横向拖动排序，紧凑卡片显示状态并通过悬浮提示提供完整参数摘要。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-29 | 降噪数据流与方向拖动增强 | 音频、UI、配置、线程、测试、文档 | 右侧控制区改为加宽的“数据流 / 监听 / 方向控制”页签；降噪抑制固定为首节点，带通、LogMMSE、AGC 支持节点卡片选择、参数调节、独立旁路和后处理顺序拖动；新增流式 LogMMSE 与 AGC，监听上限提高到 `+48 dB`；普通和全屏视频均可拖动 A/B1/B2 标记，并只在释放时发送最终方向。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-29 | 演示全屏页面路由修复 | UI、测试、文档 | 修复右上角“演示全屏”按钮固定打开音视频融合演示窗口的问题；按钮现在根据当前页分别进入音视频融合或降噪处理专用全屏，两个演示窗口保持互斥，页面内部按钮和视频双击行为不变。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-29 | 降噪算法与输出后处理增强 | 音频、UI、配置、线程、测试、文档 | 降噪算法新增默认固定参数维纳并保留自适应维纳；单点系数默认 3，双点 B1/B2 系数可独立设置且默认 5；降噪后新增可选四阶带通及人声/音乐预设，监听可独立关闭；实际角度映射默认 `-90°～90°`、视场角默认显示/保存 `180°` 并以 `179°` 安全投影，方向、映射和视角输入屏蔽滚轮误操作。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-28 | 降噪方向连续标记修正 | 控制、UI、配置、测试、文档 | A/B1/B2 改为保存和编辑连续实际角度，视频点击标记不再吸附到接口量化网格；六路接口码改为只读显示并仅在发送边界量化；已有接口码配置可自动迁移为连续角度。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-28 | 实时阵列降噪 | 音频、控制、UI、配置、线程、测试、文档 | 新增位于音视频融合右侧的实时降噪页；从增益前原始 CH0-CH3 建立独立有界旁路，支持单点/两点频域维纳抑制、五源监听、双波形/功率谱对比；支持可配置实际角度映射、视频点击设置 A/B1/B2 并发送全部 6 路控制值，以及只包含视频和两张功率谱的独立全屏窗口。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-26 | 独立演示窗口与可拖动视频分隔条 | UI、窗口状态、测试、文档 | 演示模式改用独立顶层全屏窗口，主窗口全程保持原状态，退出时不再经过普通中等窗口；视频与紧凑诊断卡片改用水平分隔器，支持手动拖动并在运行期保存比例，诊断文本刷新不再引发视频区域逐步放大；普通模式下诊断卡片完全移出分隔器，避免隐藏控件的最小宽度撑大主窗口。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-26 | 音视频融合与演示界面修复 | UI、主题、测试、文档 | 移除视频/音频时间戳统计之间无说明的电平进度条，音频峰值继续由统计文本显示；补齐浅色主题下录制通道按钮的未选中、悬停、选中和禁用配色；演示全屏在视频右侧显示紧凑实时协议诊断卡片并继续隐藏告警和日志；退出全屏改为禁用绘制期间一次性恢复进入前窗口状态和布局，避免普通窗口到最大化窗口的中间闪跳。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-26 | 演示全屏与主题增强 | UI、配置、测试、文档 | 演示全屏改为保留顶部连接/健康状态和中心视频、波形、阵列热力图、趋势图的清爽布局，隐藏诊断、告警、日志及操作侧栏并支持 `Esc` 无损恢复；新增代码绘制的灯泡按钮切换全局浅色/深色主题，主题本地持久化并在启动时恢复。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-23 | 四点视频校准精细化 | 分析、UI、配置、测试、文档 | 校准面板新增四点参数明细、撤销上一点和完成点显隐控制；拟合成功后自动隐藏完成点；新增包含视角、参考视频尺寸、RMS 和样本的严格版本化 JSON 校准文件，支持手动原子保存和无损载入。 | C++ 目标完整构建、Python 工具测试、模拟服务端自检、`git diff --check` |
| 2026-07-23 | SRP-PHAT CPU 性能优化 | 分析、线程、构建、测试、文档 | 将 122 个阵元对聚合为 4 类基线，复用定位窗口的 PHAT 结果，缓存方向转向索引并使用专用 CPU 线程池并行扫描；当前开发机 Release 下 `640×360` 实时链路中位约 70 ms，热力图阶段约 1 ms。 | Release `test_analysis::evaluatesMaximumSpatialGridWithinCpuBudget`、Debug 全量 `ctest`、Python 测试、模拟服务端自检、`git diff --check` |
| 2026-07-23 | 实时热力图网格增强 | 分析、UI、配置、测试、文档 | 实时空间响应方向网格支持独立调整宽度和高度，默认 `64×36`、最大 `640×360`，配置自动保存并在启动时恢复。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`git diff --check` |
| 2026-07-23 | 实时声源定位与视频校准 | 分析、音频、视频、UI、配置、测试、文档 | 新增独立线程的实时 48 通道声源定位页面，支持纯标记和真实 SRP-PHAT 热力图；复用实时视频并提供四点稳定声源采集，自动拟合且允许手动调整五个视频视角参数，校准结果本地持久化；页面切换保持实时播放及其他设备功能不变。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-23 | 离线分析与声源定位 | 分析、音频、UI、配置、测试、文档 | 新增独立线程的多通道 WAV 读取与单通道播放、6×8/5 cm 阵列 GCC-PHAT 声源定位、可扩展源码级定位器接口，以及按自定义相机视角在静态照片上动态标记方向；进入分析页仅关闭实时通道播放。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-21 | 音频播放缺陷修复 | 音频、UI、测试、文档 | 修复进入“音视频融合”页面后音频播放异常：阵列热力图原先绕过 33 ms 渲染定时器，以约 240 FPS 对 48 个控件重复设置动态样式，且音频线程每处理一帧都等待 UI 回调后才接收下一帧。现将可视化严格限制到渲染节拍、隐藏页面跳过绘制、热力图颜色改为低开销调色板更新，并采用最多 16 帧在途和 32 帧有界等待的连续音频投递机制。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`git diff --check` |
| 2026-07-21 | 48 路增益与录音链路增强 | 音频、录音、UI、配置、控制、测试、文档 | 新增 48 路 `-8..+8 bit` 独立移位增益、每通道连续 AGC、6x8 竖向滑条 HMI、全自动/手动/复位和 JSON 保存载入；幅值、播放和单文件多通道 WAV 统一使用增益后数据，清单记录起止增益，录音队列增加字节与帧双上限；业务控制接口缩减为 6 路，线协议末两字段固定填零；模拟服务端二进制容量单位统一显示为 MiB。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`git diff --check` |
| 2026-07-21 | 协议修正与审查修复 | 协议、设备通信、测试工具、测试、文档 | 视频帧尾改为完整双字节：首字节固定 `0A`，第二字节可为任意值但必须存在；帧总长改为 `16 + payloadLength + 2`，原始帧与帧尾后预览按双字节偏移计算。音频、心跳和控制帧仍严格使用 `0A 0D`，新增测试确认音频 `0A 00` 被拒绝。此前的单字节视频尾规则已被本规则取代。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --target test_protocol`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug -R test_protocol --output-on-failure`、`git diff --check` |
| 2026-07-13 | UI、录制与诊断增强 | UI、协议、媒体、测试、文档 | “交互驾驶舱”更名为“音视频融合”；操作统计改用自适应字节单位；高级帧调试历史增加帧尾后实际 16 字节及不完整标记；新增可任意选择 1-48 路通道的单文件多通道 WAV 异步录制、完整帧分段、JSON 清单、不覆盖保护、断线停止和录制状态诊断。 | `cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test` |
| 2026-07-13 | 模拟视频自检与文档修订 | tools、测试、文档 | 模拟服务端将 `1920x1080` 工业测试图作为脚本相对路径的不透明字节资源加载；当时自检确认缓存 payload 非空、与配置资源一致、完整写入视频帧且视频帧尾为单字节 `0A`。JPEG 解码有效性由 Qt 上位机确认，不在 Python 服务端解析；该单字节规则已于 2026-07-21 被双字节规则取代。 | `python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools\mock_device_server.py --self-test`、从其他当前工作目录运行自检、`python -m py_compile tools\mock_device_server.py tests\tools\test_mock_device_server.py`、`cmake --build build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug`、`ctest --test-dir build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug --output-on-failure`、`git diff --check -- tools/mock_device_server.py tests/tools/test_mock_device_server.py doc/Readme.md docs/superpowers/specs/2026-07-12-mock-server-1080p-test-pattern-design.md docs/superpowers/plans/2026-07-12-mock-server-1080p-test-pattern.md` |
| 2026-07-09 | 压测能力增强 | tools、测试、文档 | `mock_device_server.py` 新增 `normal/sustained/burst` 压测用法说明与 `tx/average/peak/blocked/max_send/bursts/overruns` 指标解释；内置自检补充 burst/no-video 与限速校验；新增基于 `socket.socketpair()` 的自动化集成测试。 | `python -m unittest discover -s tests/tools -p "test_*.py" -v`、`python tools/mock_device_server.py --self-test`、`python -m py_compile tools/mock_device_server.py tests/tools/test_mock_device_server.py`、`git diff --check -- tools/mock_device_server.py tests/tools/test_mock_device_server.py doc/Readme.md` |
| 2026-07-09 | 稳定性增强 | 设备通信、协议线程、UI、测试、文档 | 新增网络到协议线程的 ACK 背压机制：`NetworkWorker` 统计已投递但未确认的待解析字节，超过 `4 MB` 暂停读取，降到 `2 MB` 以下恢复；`ProtocolWorker` 每个 chunk 解析完成后回 ACK；UI 诊断显示背压状态和待解析队列字节数。 | `cmake --build ... --target test_device`、`ctest --test-dir ... -R device --output-on-failure` |
| 2026-07-08 | 稳定性增强 | 设备通信、测试、文档 | `NetworkWorker` 为 `QTcpSocket` 配置 `8 MB` 读缓冲上限并上报配置日志，避免高吞吐异常时应用侧接收缓冲无界增长；`DeviceClient` 断开请求改为同步投递到网络线程执行，提高析构和手动断开的确定性。 | `cmake --build ... --target test_device`、`ctest --test-dir ... -R device --output-on-failure` |
| 2026-07-08 | 诊断增强 | 协议、设备通信、UI、测试、文档 | `ProtocolCodec` 增加单次解析指标，`ProtocolWorker` 汇总累计 appended/parsed/discarded/buffered 数据，`DeviceClient` 暴露协议链路计数，实时诊断区域显示接收、已解析、丢弃和协议缓冲残留字节，便于现场判断 TCP 吞吐和协议错位问题。 | `cmake --build ... --target test_protocol`、`ctest --test-dir ... -R protocol --output-on-failure`、`cmake --build ... --target test_device`、`ctest --test-dir ... -R device --output-on-failure` |
| 2026-07-08 | 媒体/UI 线程重构 | 音频、视频、UI、文档 | 将 `AudioProcessor` 与 `VideoDecoder` 分别迁移到独立工作线程；主界面改为缓存最新音频/视频处理结果，并通过 33 ms 定时器节流刷新视频预览、音频波形和阵列校准热力图，降低媒体解码和高频绘图阻塞 UI/接收链路的风险。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-08 | 架构重构 | 设备通信、协议、测试、文档 | 新增 `NetworkWorker` 与 `ProtocolWorker`，将 `QTcpSocket` 接收/心跳/重连迁移到网络线程，将 `ProtocolCodec` 流式解析迁移到协议线程；`DeviceClient` 改为 UI 门面并通过 queued signal 分发帧和诊断，降低 UI/媒体处理阻塞 TCP 接收的风险。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-06 | 协议修正 | 协议、UI、测试工具、文档 | 视频帧接收尾部当时改为单字节 `0A` 判定；音频帧、心跳帧和控制帧仍按 `0A 0D` 判定；帧调试页和模拟服务端同步按帧类型显示/生成不同帧尾。该单字节视频规则已于 2026-07-21 被双字节规则取代。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure`、`python tools\mock_device_server.py --self-test` |
| 2026-07-06 | 缺陷修复 | 音频、UI | 修复当前播放通道波形显示近似静止的问题：PCM16 转换改为适配 24-bit 量级样本，波形控件按当前显示窗口峰值自适应缩放。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-06 | 测试工具更新 | tools、文档 | 模拟服务端音频 payload 改为有意义的有符号正弦复合音频信号，支持播放通道波形和音频电平测试；默认音频帧率调整为 240 FPS，对齐 200 采样点/帧下的 48 kHz 节奏。 | `python tools\mock_device_server.py --self-test`、`python -m py_compile tools\mock_device_server.py` |
| 2026-07-06 | 诊断/UI 更新 | 协议、设备通信、UI | 帧调试页新增解析异常诊断，显示帧类型、payload 长度、尾偏移、缓冲区大小、实际/期望帧尾、头 16 字节和尾部上下文；实时监控页在视频下方新增当前播放通道滚动音频波形。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-06 | 音频协议更新 | 音频、UI、测试工具、文档 | 音频 payload 从 192 字节单采样点升级为 38400 字节，包含 200 个采样点；每个采样点按通道 0-47 交织排列，每通道为 32 bit 小端样本；监听输出改为输出选中通道的 200 个 PCM16 样本。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure`、`python tools\mock_device_server.py --self-test` |
| 2026-07-06 | 协议更新 | 协议、设备通信、测试工具、UI | 帧协议所有多字节字段统一改为小端解析/编码，包括帧头、帧类型、payload 长度、时间戳、控制值和帧尾；非法帧尾告警增加实际帧尾值显示；模拟服务端同步全小端协议。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure`、`python tools\mock_device_server.py --self-test` |
| 2026-07-05 | 协议/发布更新 | 协议、设备通信、测试工具、发布 | 帧类型和 payload 长度字段改为小端解析/编码，时间戳和样本解析保持原约定；模拟服务端同步小端类型/长度；发布脚本停止打包 `refer/` 与 `doc/` 目录。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure`、`python tools\mock_device_server.py --self-test` |
| 2026-07-05 | UI 更新 | UI、文档 | 帧调试页的前 16 字节、尾 16 字节和解析帧历史窗口改用等宽字体，提升十六进制字节对齐可读性。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-05 | 功能更新 | 协议、设备通信、UI | 帧调试页支持显示结构完整但类型未知的解析帧；新增可配置历史帧数量，历史记录展示每帧前 16 字节和后 16 字节；新增帧结构分段动效。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-05 | 缺陷修复 | tools、视频测试 | 修复模拟服务端内置 JPEG payload 无法被上位机识别的问题，改为使用 `cjpeg` 生成的 2x2 合法 JPEG 测试帧，并在脚本自检中增加 JPEG SOI/EOI 校验。 | `python tools\mock_device_server.py --self-test`、`djpeg` 解码验证 |
| 2026-07-05 | 测试工具 | tools、文档 | 新增独立 Python 模拟设备 TCP 服务端，支持发送 48 通道音频帧、可选 JPEG 视频帧，接收并打印心跳帧和 8 路控制帧；补充启动、自检和联调说明。 | `python tools\mock_device_server.py --self-test` |
| 2026-07-05 | UI 更新 | UI、配置 | 关键界面标题和操作按钮调整为中文；采样率控件改为以 kHz 显示，默认显示 `48 kHz`，内部仍按 `48000 Hz` 保存。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-05 | 功能更新 | 音频、UI、发布 | 音频默认改为 48 kHz 48 通道阵列输入；新增 192 字节 payload 解码、输出通道选择、帧调试页、6x8 阵列校准热力图和平均窗口配置。 | `cmake --build ...`、`ctest --test-dir ... --output-on-failure` |
| 2026-07-04 | 初始文档 | 全部 | 创建核心功能文档，记录当前 Qt6 上位机架构、协议、设备通信、媒体、UI、测试和发布脚本。 | 文档审阅 |
