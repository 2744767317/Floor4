# 多点 Gain 模板制作流程（本项目）

> 当前产品目标已改为三类模板统一使用 HDCBCT 本地 JSON/NPY 模型。本文件中的 iRay SDK `.gn` 流程保留作历史与兼容参考；现有本地 Gain 仍属实验模型，并需在本地 Offset/Defect 处理顺序确定后重新拟合。

## 1. 目标

采集多档、无物体遮挡的平场图像，让各剂量点覆盖探测器的实际工作强度范围。多帧参数按 SDK 配置传入；本工程按官方 Mammo1012P 示例对每点选择图像列表中的 `image_index=0`，不能据此假设 SDK 自动对该点所有帧求平均。Python 可对保存的帧做离线均值和质量比较，但离线结果不代替官方 `.gn`。

### 当前 HDCBCT 采集页校正来源（2026-12-17）

- 当前正式目标为本地 JSON/NPY Offset、Defect、Gain 三类模型；旧 `.off/.dft/.gn` 只保留默认关闭、由操作者显式开启的 iRay SDK 兼容选项。iDetector 文件由 SDK 原样读取，不自动转换成本地模型。
- 已有十档平场生成本地实验 Gain 模型，当前普通采集可选用。它在最终本地 Offset/Defect 方案冻结前还不是正式 Gain；两类本地模型尚未实现，Gain 需在统一校正顺序下重新采集和拟合。
- 本地 Gain 与 SDK 兼容校正互斥：Gain 数据在 SDK 校正选项为 0 时采集。这里描述的是本地模型的训练约束，不代表 iRay SDK 本身不能组合校正。
- SDK 兼容选项仍通过 `Cmd_SetCorrectOption` 交给 SDK；应用程序不解析 `.off/.dft/.gn`。SDK 的 `valid` 只表示它接受当前模板与模式，不代表图像质量通过。专有模板格式不是编程语言；本地 JSON/NPY 模型与其不同。
- 普通采集预览与保存共用本地 Gain 和显示变换。每帧只保存一对根目录 MHD/RAW；显示输出的像素处理信息写在 MHD 元数据，不产生 JSON sidecar。标定输入保存未映射值；普通显示输出标记 `DisplayOnly=1`。
- 右侧 `Preview is off.` 表示实时图像流当前已停止。预览面板可保留最近一帧静态显示；本地 Gain 只应用于单帧/连续采集保存路径，不改变实时预览像素。

本地 Gain 接入代码已有隔离构建，尚待设备验收单帧和连续采集的图像结果及 MHD/RAW 配对。旧 SDK validity 仅用于兼容路径，不作为本地模型的有效性指标。

## 2. 当前工程计划

`D:\HDCBCT\workdir\CBCTcalib.ini` 的 `[Gain] Number=13`。当前文件为 13 个 `70 kV / 50 µA` 点，曝光窗为 `100/200/400/600/800/1000/1200/1600/2000/2400/2800/3200/4000 ms`，每点帧数为 `14/14/14/8/4/4/4/4/4/2/2/2/2`，合计 78 帧。当前计划字段和粗略 `µA × ms` 代理严格递增，见 `gain_preflight_70kV_50uA_78_20261212.csv`。这只是配置预检；该曝光计划仍须由设备负责人按实际剂量、安全条件和设备要求批准，不能把配置文件当作安全曝光授权。旧的 50 kV 预检 CSV 是历史候选，不代表当前配置。

每个点至少记录：点号、kV、µA、曝光时间、计划帧数、实际接收帧数、平场均值、标准差、饱和率、丢帧/异常条纹和探测器温度或残影备注。

## 3. 采集顺序

1. 先确认目标 subset、AppMode、ExpMode、binning 和 `2340×2952` 几何尺寸。
2. 先完成并验收 Offset；没有稳定暗基线，不开始 Gain。
3. 确认平场视野无遮挡、光源均匀、球管和探测器已预热，设定负责人批准的最低点到最高点剂量范围。
4. 每个剂量点发送配置的 `FrameNumber_n`；保存原始帧供审计，点与点之间等待残影消退并记录状态。SDK 接受图像索引遵循官方示例的 `Cmd_GainSelectCurrent(point_index, 0)`。
5. 最高点不得饱和；最低点不得落入噪声底。若任一点饱和、欠曝、丢帧或出现条纹，应标记该点并重新采集，不要静默混入平均。
6. 保存原始 MHD/RAW、日志和曝光参数，不覆盖旧模板。

### 3.1 官方 Mammo1012P 流程对应关系

官方手册要求 Mammo1012P 先完成 Pre-Offset、Defect，再生成多 Gain，最后才生成
SingleGain。多 Gain 必须在 Normal 曝光模式下制作；在 iDetector 中进入
`Calibrate -> Start Generate Templates -> Create Gain`，选择目标 Application Mode 的
Normal 配置，并勾选 `Factory Mode`。不勾选 Factory Mode 生成的是 SingleGain，且
SingleGain 依赖已经存在的多 Gain 模板。

每个 Gain 点的实际顺序是：

```text
GainInit
 -> 每个点都发送一次 SendExpInfo / Cmd_SendAppModeInfo
 -> 按该点 kV、uA、曝光时间出束
 -> 等待图像到达并检查 Current Value 是否在允许范围
 -> Accept / Cmd_GainSelectCurrent(point_index, image_index)
 -> 13 个点全部通过后 Generate / Cmd_GainGeneration
 -> FinishGenerationProcess
```

官方示例把每个点的 `FrameNumber_n` 传给 `Cmd_SendAppModeInfo`，然后再选择该点
采集列表中的有效图像。工程代码已经按这个顺序修正；每个点的配置帧数不再被默认为
1。`gain_preflight.ps1` 可在开始曝光前检查这 13 个点的字段和顺序。

当前 HDCBCT Gain 代码增加了逐点灰度门控：生成前要求探测器 Ready、AppMode=3、Normal
曝光模式、2×2 binning 和 `Filter1Mode4`；并在 `GainInit` 前检查曝光计划和目标灰度配置。
目标灰度从 SDK 工作目录的 `iDetectorConfig.ini` 对应 `Gain2x2`/`Gain1x1` 分组读取，当前
2×2 组有 13 个递增目标值（1000 到 40000）。收到图像后，回调读取 SDK `CenterValue`；
仅当中心灰度与目标值误差不超过 10%、且 SDK 未标记 `ImageQualityNG` 时，才调用
`Cmd_GainSelectCurrent(point_index, 0)`。这个 ±10% 门槛依据官方 Mammo1012P SDK 示例
中的中心灰度目标和“误差小于 10%”检查提示；该 SDK 示例没有把提示写成强制判断。本工程将此阈值用作自己的强制门槛，不能据此断言它与 iDetector 的绿色判定完全等价。

`GainInit` 后，SDK 的 `Attr_GainTotalFrames` 在 2026-12-12 的实际初始化中返回 13，
对应 13 个 Gain 点；SDK 示例读取该属性并与 `Attr_GainValidFrames` 一起显示进度，没有把它
当作所有 `FrameNumber_n` 的总和。当前代码将该属性与配置点数核对。每点帧数仍单独传给
`Cmd_SendAppModeInfo`；当前计划合计为 78 帧。该属性检查只确认点数，不证明所有计划图像
都已到达、可用或已被逐张人工检查。

如果目标值缺失、点数不匹配、中心灰度无效/超限、SDK 报图像质量 NG、采集超时或命令
失败，流程会停止，不再自动重曝，也不会调用 `Cmd_GainGeneration`。此时要调整曝光计划
并重新启动流程。当前界面显示逐点 Current Value 和 PASS/FAIL，但还没有完全复刻
iDetector 的人工图像检查与 `Accept`/重拍对话框；正式采集仍需负责人审核平场、参数和曝光
计划。需要交互式调曝光或重拍时，应改用已确认的官方 iDetector Factory Mode 流程。

### 3.2 当前计划的预检结果

当前配置的 13 个点字段均有效，电压/电流均为 `70 kV / 50 µA`，计划合计 78 帧；以
`管电流 × 曝光时间` 作为粗略代理时各点递增。该代理不等于实际灰度、空气比释动能或
总辐射剂量，也不能证明该曲线已满足 SDK/iDetector 的平场验收条件。现场首次曝光之前，
仍需负责人确认剂量、单点多帧的实际采集语义、曝光间隔、散热/残影和联锁条件。

当前配置报告：`gain_preflight_70kV_50uA_78_20261212.csv`。历史候选报告
`gain_preflight_20261212.csv` 和 `gain_preflight_standard78_20261212.csv` 记录的是
50 kV、多电流配置；不要把它们当作当前计划。所有预检均只读配置，不连接探测器、不发
X 射线命令。

2026-12-13 的两组 `Tomo_Manual` 原始采集另有独立复核，见
`gain_raw_analysis_20261213.md`。它们不是上述 Gain 点序列，也没有调用 SDK 的 Gain 选择
或生成步骤。

### 3.3 2026-12-13 实机预检快照

在本轮继续操作前，HDCBCT 从 `Filter1Mode4-1 / Tomo_Manual` 切换到 Gain 所需的
`Filter1Mode4 / AppMode=3 / ExpMode=0 / Binning=2x2`。Home 页显示探测器与转台 OK，光源为
`Ready (X-rays off)`，实测 `0 kV / 0 µA`。Correct 页加载
`D:\HDCBCT\workdir\CBCTcalib.ini` 后，SDK validity 为：Offset `valid`、Defect `valid`、
Gain `invalid`、Single Gain `absence`。`valid` 只表示 SDK validity 状态；Offset 的独立暗场
复测仍待完成。旧 Gain 文件仍在 `Correct\Filter1Mode4`，与 `Correct\raw` 回滚副本的
SHA-256 均为
`9C8689C93D3D77FFC958B08D5DC6B000F597FB1FC934325D1F14A90B65748DDA`，本轮未改写任何 `.gn`。

当前计划的只读预检仍为 13 点 `70 kV / 50 µA`、SDK 配置帧数合计 78，`µA × ms` 代理递增。
按当前代码，每个点先发送该点 `FrameNumber_n`，然后只发起一次该点曝光请求；13 个请求设置的
曝光窗合计 20.3 秒（不含 kV/uA 建立、切换和关断等待，不是实测总出束时间）。78 是 SDK 每点配置
帧数的合计，不能解释成 78 次独立球管脉冲，也不能换算成物理剂量。该点数/帧数语义仍需首次
Gain 流程现场核对。

本轮没有启动 Gain 生成或发出新的 X 射线脉冲。开始前仍需负责人批准这份 70 kV 计划，并确认
无遮挡平场、有效视野/饱和边缘、曝光间隔、散热/残影、屏蔽和停止路径。12-13 的 60 kV
`Tomo_Manual` 测试帧不是这些前置条件的替代品。

### 3.4 2026-12-13 Gain 页面与 INI 对照核验

用户批准进入 Gain 计划核验设置。HDCBCT 的 Correct 页已加载
`D:\HDCBCT\workdir\CBCTcalib.ini`；随后将活动模式切回
`Filter1Mode4 / AppMode=3 / ExpMode=0 / Binning=2x2`。Home 页显示 Detector、Motor 均为
`OK`，X-ray 为 `Ready (X-rays off)`，实测 `0 kV / 0 µA`。重新读取 validity 后，Offset
`valid`、Defect `valid`、Gain `invalid`、Single Gain `absence`。没有点击 Generate、没有发出
X-ray 脉冲，也没有写入 `.gn`；活动 Gain 与 `Correct\raw` 回滚副本 SHA-256 仍相同。

INI 的角色与官方 Mammo1012P Demo 一致，都是给 SDK 生成流程提供采集计划/灰度目标参数，
但 INI 本身不是 Gain 模板。官方 `MAM_GenerateGain.cpp` 从 `iDetectorConfig.ini` 的
`Gain1x1`/`Gain2x2` 读取 `Number`、`Gain_n`、`MainExpTime_n`、`FrameNumber_n`，再调用
`GainInit`、逐点 `Cmd_SendAppModeInfo`、`Cmd_GainSelectCurrent`、`Cmd_GainGeneration` 和
`Cmd_FinishGenerationProcess`；最终 `.gn` 由 SDK 根据已采图像生成。

本工程把官方 Demo 的参数拆在两份文件：`CBCTcalib.ini [Gain]` 保存 kV、µA、曝光窗和帧数；
`iDetectorConfig.ini [Gain2x2]` 保存 13 个递增目标灰度。HDCBCT 代码从前者发送每点曝光窗/帧数，
从后者读取目标灰度。字段对照结果：两份配置的点数都是 13；13 个 `FrameNumber_n` 全部相同，
合计 78；13 个目标灰度均为对应曝光毫秒数的 10 倍。但 `iDetectorConfig.ini` 的 13 个
`MainExpTime_n` 目前全是 2000 ms，与 `CBCTcalib.ini` 的计划仅第 9 点一致，共 12 点不一致。
因此当前 HDCBCT 代码会按 `CBCTcalib.ini` 的 100–4000 ms 发送；若运行官方 Demo，它会按
`iDetectorConfig.ini` 的值发送 13 次 2000 ms。切换到官方 Demo 前应先对齐这两份曝光窗设置；
本次未改动活动 INI。

最新普通素材 `workdir\save\2026-12-13_23-01-46-351` 是 60 kV / 50 µA / 500 ms、
`Tomo_Manual` 两帧采集。分析显示全图饱和率约 8.0658%，诊断 ROI CV 约 16.05%，帧间 MAE
约 1.586%；它不是 SDK Gain 序列，也不能证明是无遮挡平场，不能用来确认目标灰度或验收该
13 点计划。实际 Gain 生成仍需在确认平场与现场条件后单独启动。

### 3.5 用户确认平场及官方配置启动前核查

用户确认前述采集视野无遮挡、属于平场，并授权按 `iDetectorConfig.ini` 的官方配置启动。
`workdir\iDetectorConfig.ini` 与官方 `work_dir_templates\Mammo1012P\iDetectorConfig.ini`
逐字节一致；官方 `MAM_GenerateGain.cpp` 会读取 `MainExpTime_n` 并将其传给
`Cmd_SendAppModeInfo`。模板中的 13 个曝光窗全部为 2000 ms。

HDCBCT 当前实现则从 `CBCTcalib.ini [Gain]` 读取每点 kV、µA、曝光时间和帧数，只从
`iDetectorConfig.ini [Gain2x2]` 读取目标灰度；当前电压/电流固定为 70 kV / 50 µA，曝光时间为
100–4000 ms。若将官方文件的 2000 ms 原样用于 HDCBCT，13 个点会使用相同 kV、µA 和曝光窗，
而目标灰度从 1000 增至 40000；当前代码没有官方 Demo 的逐点人工调剂量环节，且会在
CenterValue 超出目标 ±10% 时停止。因此启动前必须确定本软件使用哪个逐点曝光方案：保留
HDCBCT 的 100–4000 ms 计划并沿用官方目标灰度/帧数，或另行提供与 2000 ms 对应的逐点
kV/µA 设置。该次启动前核查结束时尚未触发曝光、未修改 INI，也未生成 `.gn`；后续 A 方案实机尝试见第 3.6 节。

### 3.6 A 方案首点实机结果（2026-12-13 23:54）

按用户选择的 A 方案启动：保留 `CBCTcalib.ini [Gain]` 的 13 点 70 kV / 50 µA、
100–4000 ms 时长和 78 帧配置，使用官方 `iDetectorConfig.ini [Gain2x2]` 灰度目标。
SDK `GainInit` 成功，报告 13 个 Gain 点；实际只进入第 1 点。

- 首点配置：70 kV、50 µA、100 ms、`FrameNumber_1=14`；管源控制器执行了一个
  100 ms 输出脉冲。
- 源端返回 `XOF` 确认，之后状态为 `Ready (X-rays off)`、实测 0 kV / 0 µA；Home 页
  同时显示 Detector 和 Motor 为 `OK`。
- SDK 返回 `CenterValue=296`，官方 `Gain2x2\Gain_1=1000`。实测值为目标的 29.6%，
  超出工程设置的 ±10% 门槛，页面显示 `1/13 ... FAIL`。
- 流程在选择图像前停止；未调用 `Cmd_GainSelectCurrent` 或 `Cmd_GainGeneration`，
  未曝光第 2–13 点，也没有生成新的 `.gn`。本次 Gain 图像没有另存为 MHD/RAW。
- 活动文件 `workdir\Correct\Filter1Mode4\global_gain_2340x2952.gn` 的修改时间仍为
  2024-01-31；与 `workdir\Correct\raw` 回滚副本的 SHA-256 仍同为
  `9C8689C93D3D77FFC958B08D5DC6B000F597FB1FC934325D1F14A90B65748DDA`。它是旧文件，
  SDK 当前仍判为 `invalid`，不是本轮产物。

A 方案的首点结果证明，当前固定 50 µA 的 100–4000 ms 计划达不到官方目标灰度，不能按
原参数整组重跑。需要先根据设备允许范围重新校准逐点 kV/µA/曝光时间，或改用官方
Factory Mode 的逐点预览、调参和 Accept 流程；新参数会改变实际曝光，需在再次出束前
由现场负责人确认。不要绕过灰度门控或把旧 `.gn` 标记为新模板。

### 3.7 2026-12-14 官方 Factory Mode 当前状态

已按手册在 iDetector 中进入 `Create Gain`，勾选 `Factory Mode` 并成功执行 `GainInit`。
页面停在 `Stage 1/13`：Suggested kV `28 kV`、Main ExpTime `2000 ms`、Expected Value
`1000`。当前值为空、Accept 不可用；本次没有发送曝光信息、触发曝光、Accept 或 Generate，
没有执行 `FinishGenerationProcess`，也没有生成新的 `.gn`。iDetector 的输出目录
`doc/Tools/iDetector/x64/work_dir/Mammo1012P/Correct/Filter1Mode4` 目前没有模板文件。

发生器联机尚未确认：官方 `X-Ray_GUI_3.1` 只显示 `COM1`，TYP/SN/VER 为零值，状态为
`COM-DIS` / `Serial port is closed!`，输出为 `OFF`、读数 `0 kV / 0 uA`；HDCBCT 界面也仍为
`Initialize first`。因此不能据历史日志推断当前发生器已连接或可用，本轮停在首次曝光前。
此前的无障碍平场确认仍有效，但下面这些现场条件尚未确认：SID 大于 1.2 m、准直覆盖整个
有效区、Grid 已移开、探测器校准期间固定不动且电源线连接。以上均为官方手册列出的校准
条件；发生器被软件识别并回读为 Ready、现场条件核实前，不进入曝光步骤。

当前 `workdir/save` 最新素材仍为 `2026-12-13_23-01-46-351` 的 2 帧普通
`Tomo_Manual` 采集，不是 Factory Mode Gain 点。工作目录中的旧
`workdir/Correct/Filter1Mode4/global_gain_2340x2952.gn` 与 `workdir/Correct/raw` 回滚副本
仍为同一 SHA-256 `9C8689C93D3D77FFC958B08D5DC6B000F597FB1FC934325D1F14A90B65748DDA`；它不是本轮
产物。

### 3.8 2026-12-14 10:30 后官方软件复核

本轮重新打开官方 `X-Ray_GUI_3.1` 与 iDetector 4.6.0.10393，复核的是当前窗口，不沿用
10:08 的旧截图或旧连接状态：

- X-Ray GUI 初始为 `COM-DIS`；选择 COM1 并连接后变为 `COM-CON`。串口刚打开时部分身份
  字段仍为零值；通过 `Query(Q)` 刷新后读回 `uXR90-M047 / XR90H255 / 1.00.12`。输出保持
  `OFF`，实测 0 kV / 0 µA；界面保留目标刻度 90 kV / 89 µA。本轮没有开启输出。
- iDetector Home 的探测器列表为空。尝试扫描后仍未显示设备；点 `Connect` 得到
  `Please select a detector!`。没有对探测器执行 `GainInit`、`SendExpInfo`、曝光、`Accept`
  或 `Generate`。
- 网络参数核对显示本机 `Cfg_HostIP=192.168.8.188`、探测器 `Cfg_RemoteIP=192.168.8.8`；
  对 `192.168.8.8` 的单次 ICMP 探测有响应。此前把 `.188` 误判为设备地址的说法已更正：
  `.188` 是 iDetector 配置的本机地址，当前没有证据证明存在地址冲突。ICMP 响应不代表
  iDetector 的 SDK 通道已连接或探测器处于 Ready。
- 官方输出位置
  `doc/Tools/iDetector/x64/work_dir/Mammo1012P/Correct/Filter1Mode4` 当前没有 `.gn` 文件。
  HDCBCT 活动目录中的 `workdir/Correct/Filter1Mode4/global_gain_2340x2952.gn` 仍是
  2024-01-31 的旧文件，大小 179,600,720 字节；不是今天生成的模板。

#### Battery Low 记录

按用户于 2026-12-14 提供的解释，`Battery Low` 表示“电池过度保护”，当前不必在意；
该释义未由厂家资料独立核实。本轮刚打开串口时该灯为灰色；执行 `Query(Q)` 后变为红色，
其他状态灯显示绿色。最新状态按红色记录，不把它写成已消除。此用户说明不表示可以忽略
`InterLock`、`Error` 或其他实际报警，也不表示可以绕过设备保护。

### 3.9 官方 Factory Mode 的按钮顺序与参数表

以下步骤按 Mammo1012P 用户手册“生成 Global Gain 模板（工厂模式）”执行（手册印刷页
46–47；对应 PDF 第 54–55 页）。进入曝光前必须先在 iDetector 的设备列表看到并连接
`Mammo1012P_1`，确认状态 Ready；2026-12-14 10:30 的历史检查曾遇到设备列表为空，后续
重新连接状态见第 3.10 节。

1. 在 Home 设备列表选中 `Mammo1012P_1` 并点 `Connect`；连接成功后选择
   `Filter1Mode4` 应用模式，并确认使用 2×2 对应的 `Gain2x2` 目标组。
2. 打开 `Calibrate`，进入 `Create Gain`，勾选 `Factory Mode`，点 `Start`。等状态栏出现
   `Initialize to create gain` 后再开始逐点流程。
3. 按 Stage 表核对 `Suggested kV`、`Main ExpTime`、`Expected Value`。手册给出的 13 点
   参数如下；每点曝光时间均须与 `Main ExpTime` 一致，为 2000 ms。

| Stage | Suggested kV | Main ExpTime (ms) | Expected Value |
|---:|---:|---:|---:|
| 1 | 28 | 2000 | 1000 |
| 2 | 28 | 2000 | 2000 |
| 3 | 28 | 2000 | 4000 |
| 4 | 28 | 2000 | 6000 |
| 5 | 28 | 2000 | 8000 |
| 6 | 28 | 2000 | 10000 |
| 7 | 28 | 2000 | 12000 |
| 8 | 28 | 2000 | 16000 |
| 9 | 28 | 2000 | 20000 |
| 10 | 28 | 2000 | 24000 |
| 11 | 28 | 2000 | 28000 |
| 12 | 28 | 2000 | 32000 |
| 13 | 28 | 2000 | 40000 |

4. 在 X-Ray GUI 中按该 Stage 的建议设置管电压；按 iDetector 实际图像灰度调节管电流，
   必要时仅在设备允许范围内微调电压。厂家没有为这 13 点提供固定 mA 表，不应把
   HDCBCT 的 70 kV / 50 µA 计划直接套到官方 Factory Mode。
5. 点 `SendExpInfo`，然后由现场操作者使用设备手闸曝光。此流程要求实体手闸；屏幕控制
   不能代替手闸。核对 `Current Value` 为绿色后才点 `Accept`，待进度完成并自动跳转下一点。
   手册说明黄色虽可生成但不符合要求，本项目按绿色合格标准操作；红色不得接受，应调整
   剂量并重拍。每一点均检查预览是否为无遮挡平场、是否有异常条纹、饱和或欠曝。
6. 13 点全部接受后点 `Generate`，等待状态栏明确出现
   `Task Succeed: FinishGenerationProcess`。随后核对
   `doc/Tools/iDetector/x64/work_dir/Mammo1012P/Correct/Filter1Mode4` 下的新 `.gn` 的修改时间、
   大小与 SDK Gain validity；不能把旧 `.gn` 当成本轮产物。
7. 手册还要求校准视野中不放其他物体、校准期间不移动探测器、剂量正确，且探测器帧率与
   高压发生器发线频率匹配。出现源端未 Ready、联锁/错误报警、图像不合格、通信失败或超时，
   立即停止该点，不点 `Accept` 或 `Generate`，并确认 X 射线输出已关闭。

### 3.10 2026-12-14 接入官方可执行文件后的实时续接状态

- 用户提供的官方软件目录为 `D:\HDCBCT\doc\Tools\iDetector\x64`；屏控确认当前运行进程
  为 `iDetector_MAM.exe`，路径位于该目录。连接设备为 `Mammo1012P_1`，序列号
  `AC615001T1124220001`。用户截图曾显示 `Ready`；本次后续实时无障碍状态读到 `Busy`、
  `Task=No Task`，因此继续前须再次确认状态已回到 `Ready`。
- `Create Gain` 对话框处于 `Factory Mode`，状态消息为 `Task succeed: GainInit`，当前
  `Stage 1/13`、建议 `28 kV`、`Main ExpTime=2000 ms`、`Expected Value=1000`；`Current Value`
  为空，`Accept` 与 `Generate` 不可用。本次没有点击 `SendExpInfo`，没有手闸曝光、Accept
  或 Generate。
- X-Ray GUI 的 COM1 为 `COM-CON`，设备读回 `uXR90-M047 / XR90H255 / 1.00.12`。输出开关为
  `OFF`，实测 `0 kV / 0 µA`；按 Stage 1 将目标电压从 90 kV 改为 28 kV，并将目标电流
  从原先显示的 89 µA 暂设为 50 µA。50 µA 曾在本光源上成功设定并完成采集，现仅作本次
  Stage 1 的试调起点；它不是厂家给定值，后续须依据实际图像灰度调整。输出仍未启动。
  `Battery Low` 为红色，用户解释为“电池过度保护”；其含义未由厂家独立核实。`InterLock`
  与 `Error` 指示为绿色。
- 手册印刷页 46 的 Stage 1 操作原文含义为：将管电压设为 28 kV，调节 mA 使图像灰度达到
  目标 1000，必要时降低 kV；点击 `SendExpInfo` 后配合实体手闸曝光，实际曝光时间需与
  `Main ExpTime` 的 2000 ms 一致，达到目标并显示绿色后才 Accept。手册印刷页 47 另要求
  SID 大于 1.2 m、准直覆盖整个有效区、移开 Grid、无遮挡；校准时不得移动探测器并需保持
  电源线连接，剂量正确，且探测器帧率与高压发生器发线频率一致。除先前确认的无遮挡平场外，
  其余现场几何与手闸配合条件仍需现场核实。
- 本次在官方输出目录 `doc/Tools/iDetector/x64/work_dir/Mammo1012P/Correct/Filter1Mode4`
  未发现 `.gn`；HDCBCT `workdir/save` 最新 MHD/RAW 仍是
  `2026-12-13_23-01-46-351` 的普通 Tomo_Manual 两帧素材，没有新的 Factory Mode 原始图像。
- 50 µA 仅作为本光源过去已成功使用过的控制设定，本次是 28 kV、2000 ms 的不同曝光条件；
  首张图像仍须以 Stage 1 目标灰度 1000 实测校准。

### 3.11 2026-12-14 连续开光测试未进入 Gain 点

- 用户截图约为 16:39–16:40：iDetector Factory Mode 仍停在 Stage 1/13，`Current Value`
  为空，未出现可接受图像。X-Ray GUI 截图处于 `ON`，显示 `Xon` 红灯、约 29 kV / 54 µA；
  用户随后报告已关光，但本轮没有关光后的截图核实实际输出归零。
- 工作区保留的厂商 GUI 操作页将主界面 ON 标为连续测试/开启 X-ray，OFF 为关闭；示例
  机型与本机 `uXR90-M047` 不同，故其界面语义可供参考，具体占空限制、保护逻辑和手闸
  配合仍须以该序列号对应的设备规程为准。PulseTime 页被说明为 A/B 周期脉冲测试，不能
  据此把它当作探测器 `Main ExpTime=2000 ms` 的设置。
- `Detector.Log` 记录 16:39:44 的 `Cmd_SendAppModeInfo` 参数为 `MainExpTime=2000`、
  `FrameNumber=14`、`KV=0`、`mAs=0`；随后 16:40:22 停止采集（0 帧），16:40:27 又启动
  普通 `Cmd_StartAcq`（`MainExpTime=2000`、`FrameNumber=1`）。对应的 Acquire 页面截图
  显示普通图像接收、Frames=321、State=Busy、Task=No Task。这些普通采集帧没有证明已进入
  Gain Factory Mode 的当前 Stage，也没有使 `Current Value` 变绿。
- 本次没有 `Accept` 或 `Generate`；`workdir/save` 最新素材仍为 2026-12-13 的普通
  Tomo_Manual MHD/RAW，官方 `Correct/Filter1Mode4` 目录也没有新 `.gn`。
- 结论：Gain 页面发送曝光信息只配置探测器采集窗，不会把发生器连续 ON 转成单个
  2000 ms Gain 曝光。不要让主界面保持 ON 来等待 Gain 值。再次操作前先确认发生器实际
  已关闭，并由现场授权操作员按 `uXR90-M047` 获批手闸规程完成单点曝光；探测器手册要求
  该点实际时间与 `Main ExpTime` 的 2000 ms 一致。`Battery Low` 截图为红色，含义仍未获
  厂家独立确认。

## 4. 离线多点分析

`analyze_gain_mhd.py` 用于对已保存的 MHD/RAW 做只读元数据、尺寸、字节数、像素范围、
饱和率、帧间差异和灰度场诊断，并输出 CSV 与诊断图。它保留原始文件；报告中的边缘排除
ROI 仅用于分析，不能解释为应裁掉探测器图像的几何裁切方案。它不会生成厂家 `.gn`。

`multipoint_flat_compare.py` 的核心逻辑是：

```text
每个点：多帧平均 -> 按全图均值排序
相邻点：G_k(x,y) = (μ_(k+1)-μ_k)/(I_(k+1)(x,y)-I_k(x,y))
校正：I_C(x,y) = I_R(x,y) * G_k(x,y) + O_k(x,y)
```

对分母非正、饱和或响应不递增的像素，脚本会标记退化像素；这类结果只能触发复核，不能自动当作有效模板。

运行前必须把脚本配置改为本项目实际目录和格式，并确认：

- 行列顺序与本地 MHD/RAW 保存约定一致；
- RAW 是 `float32` 还是其他类型，头部字节数是多少；
- 每个剂量点的子目录和文件数；
- 物体投影是否与平场使用相同尺寸、binning 和角度顺序。

## 5. 官方 SDK 生成 `.gn`

离线脚本不会生成厂家格式 `.gn`。正式模板仍由工程中的 SDK 顺序完成：

```text
Cmd_GainInit
 -> 逐点设置曝光参数并等待
 -> XRayOn(kV, µA, exposure_time)
 -> 检查 CenterValue / ImageQualityNG，未通过则停止
 -> Cmd_GainSelectCurrent(point_index, image_index)
 -> Cmd_GainGeneration
 -> Cmd_FinishGenerationProcess
```

生成后必须读取 Gain validity，确认 `.gn` 路径属于目标 subset，并做独立平场校正前/后均匀性对比。只有 SDK validity、几何尺寸、饱和/丢帧检查、残影检查和回滚资料全部通过，才可申请部署。

本工程的 `Detector::GenerateGainTmpl()` 会通过 `XRayOnSignal` 调用 X 射线源脉冲。
脉冲前必须确认源状态为 Ready，设置并回读目标 kV/uA，再由源控制器维持曝光时间并
自动 XOF。点击 Gain 生成按钮就是实际曝光流程的入口；预检脚本和代码修正本身不会
产生辐射。

## 6. 不可混淆的三种结果

1. 原始平场：用于审计和重新分析。
2. Python 多点校正参数/对比图：用于研究和验收，不是 SDK 模板。
3. 官方 SDK `.gn`：唯一允许交给当前运行时自动调用的 Gain 模板候选。
