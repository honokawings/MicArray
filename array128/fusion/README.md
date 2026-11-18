# YOLOX 音视频融合训练与推理

本目录提供真实神经网络，不使用 SRP 峰值、插值或框中心冒充网络输出。骨干是官方 YOLOX-Nano 派生结构，保留 objectness、类别、bbox 检测及 SimOTA 训练，增加独立连续发声点和活动概率头。默认类别只有“可见候选目标（仿真域）”，不宣称能够识别真实人物/设备类别。来源与许可见 `THIRD_PARTY.md`。

## 输入输出契约

- 输入 `rgb_srp`: float32 `[1,4,192,320]`，RGB/255 + C++ 实际 SRP 的归一化数值响应。
- 声像重采样：双线性、half-pixel、`align_corners=False`。不得使用 UI 伪彩、聚焦 gamma、圆形热点或文字叠加。
- 输出 `detections`: float32 `[1,1260,9]`，每行 `cx,cy,w,h,objectness,class_0,source_x,source_y,active`。
- bbox 和 source point 为归一化视频坐标；objectness/class/active 已 sigmoid。point 为单独网络回归，可能越界，后处理拒绝越界而非夹紧。
- 后处理检测分数为 objectness×class，另检查 active，bbox IoU NMS。不从声像重新选峰替换 source point。
- 发声点经上位机相机标定转为连续角度。“连续/亚网格输出”只是结构能力，是否达到超分辨率必须由独立仿真角度误差和近邻目标分辨验证。

## 数据集

每个 `train/val/test/*.npz` 包含：`rgb` uint8 `[192,320,3]`、`heat` float32 `[45,72]`、`boxes` float32 `[N,4]` 归一化 cxcywh、`classes` int64 `[N]`、`active` float32 `[N]`、`points` float32 `[N,2]` 真实投影坐标。

boxes 包含所有可见候选，含静默干扰物；active 与外观/位置独立。发声点真值来自已知物理声源与相机投影，禁止从 SRP 峰提取。静默候选不参与 point loss。独立场景/声波种子划分由 `array128/simulation` 生成器保证；训练脚本只读取 train 与 val，不读取 test。测试集只能在模型和阈值冻结后评价。

## 命令

在仓库根目录使用项目隔离 Python，例如 `build-array128/fusion-env/Scripts/python.exe`：

```powershell
python -m unittest array128.fusion.test_fusion -v
python -m array128.fusion.train --dataset <dataset> --output <new-run> --epochs 30
python -m array128.fusion.export --checkpoint <new-run>/best.pt --dataset <dataset> --output <new-export>
python -m array128.fusion.evaluate --model <new-export>/fusion.onnx --dataset <dataset> --split test --output <new-evaluation.json>
```

隔离环境采用 Windows CPython 3.12，依赖版本见 `requirements.lock`。CPU 版 PyTorch 来自官方 `https://download.pytorch.org/whl/cpu`，其余依赖来自 PyPI；不用修改系统 Python，也不需要安装 Ultralytics。运行库路径可从环境中的 `Lib/site-packages/onnxruntime/capi/onnxruntime.dll` 获取。`--resume` 只载入模型权重并重新建立优化器，属于新目录中的继续训练，不是完整优化器状态恢复；标记为不可用于性能的旧权重会被拒绝。

导出会实际运行 ONNX Runtime 并逐数值对照 PyTorch，失败不输出有效元数据。权重和元数据均包含训练来源、验证结果、SHA-256、仿真域限制；还包含按通道排列的 128 个阵元三维坐标、坐标源文件散列、72×45 训练声像网格和仅验证集选择的阈值。导出前检查数据集与权重的来源一致，评价前检查模型散列。生成模型、数据和环境放在 `build-array128/`，不提交。旧 Fermat 研究模板的 PCB 通道映射未确认；显式导入的 PCB1 表则分别保留其通道/坐标方向确认状态，机械表已确认不等于完成实机声学校验。

### 使用真实 PCB 坐标重新训练

数据生成时通过 `--geometry array128/geometry/geometry_pcb1_2026_10_08.json` 指定真实坐标。生成器将源文件原样冻结到数据目录，PCM 传播、C++ SRP 转向和模型导出均使用同一张逐通道表，保留原点与轴方向。导出逐个核对所有训练输入的坐标，不能只修改模型 JSON 来伪装适配；模型目录同时生成原始 `geometry.json`，供发布时检查和打包。原来的无参数 Fermat 模板流程仍可复现历史实验。

`--augment-visual` 只对训练集加入与标签无关的亮度、对比度、模糊和局部遮挡，不对画面做平移/翻转/裁剪等几何变换；验证/测试集禁止启用。若使用 `--resume` 迁移既有权重，记录来源权重 SHA-256、原几何及轮次，建立全新优化器，并使用与旧数据隔离的新训练/验证/测试划分。训练前冻结测试指标与压力计划，训练和阈值选择只使用验证集。

`python -m array128.fusion.fixtures --export-dir <export> --dataset <dataset> --pipeline-output <new-fixtures>` 可生成 C++ 数值对照及 UDP 联调夹具。联调选取验证集中首个单源和首个多源样本，重新合成 PCM 并核对散列，不按预测是否成功挑选样本。

元数据 `training_srp_settings` 从所有冻结训练输入逐项核对，包含最大声源数、最小方向间距、声速和窗口样本数；这些参数会影响实际 SRP 输入分布。部署必须匹配训练配置，而不能只检查热图尺寸。来源输入集合的散列与核对数量同步记录，不读取测试场景来决定参数。

评价内含完整融合、RGB-only、SRP-only 及错配 SRP 四种输入条件；这些分布外消融用于检查模态依赖，不是单独训练的最佳单模态基线。这里的像素匹配只用于训练诊断；独立声学评价必须使用 `array128/simulation/evaluate.py` 的角误差、目标数、误报/漏报、近邻可分辨及 SRP 基线对照。真实场景泛化与采样级同步没有通过仿真自动得到保证。

## 已冻结的仿真模型与 C++ 验证

当前真实 PCB1 适配模型在 `build-array128/pcb1-fusion-20261022-01/export/`；20 轮重新训练，仅验证集选中第 18 轮与 0.30/0.80 阈值。训练坐标来自已确认 PCB1 表，独立 300 场景达到精确率 94.58%、召回率 93.00%、匹配角误差 P95 0.551°；另有完整 628 场景压力报告，不能忽略视频错位、弱源和极近邻的失败边界。数据隔离审计、冻结验收与原始证据均保存在同一实验目录，详见 [`../README.md`](../README.md) 的真实 PCB1 章节。

`build-array128/fusion-training/formal-20261002-01/export/` 保存正式 ONNX、元数据及数值对照夹具；30 轮训练仅由验证集选出第 22 轮，未使用测试集调阈值。2026-10-03 独立球面角评价及能力边界见 [`../README.md`](../README.md) 的交付验证章节。导出时的候选元数据保持不变，后续评价另存报告。

下列环境变量使 CTest **必须**执行真实运行库测试，缺少资源时失败而非跳过。先按上级说明构建并设置 Qt/MinGW 路径：

```powershell
$env:M128_FUSION_MODEL_DIR = 'D:/Workspace/QT/MicArray/build-array128/fusion-training/formal-20261002-01/export'
$env:M128_ONNXRUNTIME = 'D:/Workspace/QT/MicArray/build-array128/fusion-env/Lib/site-packages/onnxruntime/capi/onnxruntime.dll'
$env:M128_FUSION_PIPELINE_FIXTURES = 'D:/Workspace/QT/MicArray/build-array128/fusion-pipeline-fixtures-20261002-01'
$env:M128_REQUIRE_FUSION_RUNTIME = '1'
ctest --test-dir build-array128 --output-on-failure
```

测试 PCB1 新模型时把上述目录改为新导出/夹具目录，并设置 `$env:M128_FUSION_GEOMETRY_PATH = 'D:/Workspace/QT/MicArray/array128/geometry/geometry_pcb1_2026_10_08.json'`；额外要求新模型接受这张真实表，逐个拒绝全部 128 路坐标扰动及通道置换。生产 `fusionDomainError` 的逐通道匹配精度仍为 `1e-8 m`，不因重训或打包放宽。

携带已确认硬件坐标的完整发布包提供 `MicArray128.exe --verify-fusion-package <new-report.json>`。此模式实际加载包内模型与 ONNX Runtime、执行一次合成输入推理，并验证几何门禁；不启动摄像头、UDP 或串口，不修改操作员设置，已有报告拒绝覆盖。它证明部署完整性，不是模型精度或实机泛化验收。

没有这些可选资源时，纯 C++ 规则/线程基础测试仍运行，但实际模型相关测试会明确跳过；不能将这种默认通过等同于完成神经验证。固定 PCM/RGB 联调夹具属于验证集，按源数选取，不使用测试集挑选成功案例，也不把真值或保存热图传入联调推理。
