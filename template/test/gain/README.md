# 本地多点 Gain 模型与校正

2026-12-17 更新：Correct 页拟合 Gain 时，会自动把已配置的本地 Offset/Defect 模型作为前级应用到所有训练平场，并将模型目录与 SHA-256 写入 Gain `metadata.json` 的 `training_corrections`。C++ 采集链会核对所选模型来源；旧的未带此字段 Gain 只能独立加载，不能与新 Offset/Defect 组合。完成 Offset/Defect 冻结后，须用同几何十档原始平场重新点击“生成本地模板”。Defect 未完成 `defect_mask.pgm` 审阅前，Gain 拟合也会拒绝使用它。

> 当前模型是实验性 HDCBCT 本地 Gain。由于它按 SDK 校正关闭的输入训练，正式本地 Offset/Defect 链确定后必须重新采集平场并重拟合；当前模型仅供受控验证，不能标记为最终 Gain。

## 先看结论：compare.py 能不能做 10 档

能。`template/gain/multipoint_flat_compare.py` 的平场档数是按输入子目录读取的，没有写死成 10；每个子目录内多帧先求平均，所有档位再按实测平均灰度排序，之后按每个像素的相邻档位做分段线性校正。它本身没有规定 D01–D10 的曝光时间、电压、电流或探测器尺寸；原脚本默认 2048×2048、uint16 RAW，所以不能直接读本项目的 MHD。

本地适配版 `multipoint_gain.py` 使用探测器实际尺寸 2340×2952（MHD `DimSize = 2952 2340`、float32 RAW），软件采集页固定提供 10 个 D 档，拟合时仍按 compare.py 的实测灰度排序和像素分段公式处理。模式、能谱、电压和几何必须一致；曝光时间用于形成不同灰度，需依据现场数据调整。当前 100–2000 ms 只是起始计划，不是 compare.py 或厂家规定值。

Correct 页操作：在 Home 选好 WORKDIR → 切换到 Correct → 首次选择一个装有 NumPy 的 `python.exe`（软件会记住路径）→ 确认无遮挡平场和设备模式 → 点“采集 10 档”并逐项核对曝光确认框 → 完成后点“生成本地模板” → 选一张未参与拟合的 MHD，点“校正一张 MHD 并另存”查看前后结果。软件会在出束前验证 Python/NumPy。模型放在 `template/test/gain/sessions/<本次批次>/gainmodel`。

测试几何以本地探测器尺寸为准：MHD `DimSize = 2952 2340`，对应 NumPy `(rows, cols) = (2340, 2952)`。脚本会拒绝其他尺寸。当前采集入口使用软件已有的手动曝光握手链路，因此 Correct 页本地 Gain 实验采集固定要求 `Tomo_Manual / 2×2 / Filter1Mode4-1`。Normal 配置会先返回图像，不能用于这个入口，且不会被当作有效平场。本 Python 流程沿用 `template/gain/multipoint_flat_compare.py` 的逐像素分段线性公式，制作和应用自有 JSON/NPY Gain 模型；它不调用官方 SDK 生成命令，不能改名或当作 SDK `.gn`。当前产品目标是本地 JSON/NPY 三模板；旧 SDK `.off/.dft/.gn` 仅作显式兼容参考。`gain_stage_tracker.py` 是之前保留的 SDK Factory Mode 记录工具。

## Correct 页本地采集流程

Correct 页的 `Local multi-point Gain` 卡片已集成本地十档工作流。隔离试跑时，在 Home 页把 `template/test/workdir` 选作当前工作目录，这样新 MHD/RAW 会落到测试目录的 `save` 文件夹。采集要求探测器 Ready、`Tomo_Manual / 2×2 / Filter1Mode4-1`、停止实时预览。采集使用 HDCBCT 已有的探测器 `SingleAcq` 手动曝光握手通道保存 MHD/RAW，SDK 校正选项置为 0；模板拟合和应用由本地 Python 完成，不调用 `GainInit` 或 `GainGeneration`。每档固定相同 kV、µA、模式和几何，默认档位从 100 ms 递增到 2000 ms：`100, 200, 300, 400, 500, 700, 900, 1100, 1500, 2000`，可在表格中改动，但必须严格递增且不超过 4000 ms。每个强度档默认 4 帧，默认参数为 60 kV / 50 µA。

这些曝光时间是可编辑的起始采集计划，原 `multipoint_flat_compare.py` 没有规定 kV、µA 或曝光时间表。启动前，操作者必须逐档核对参数、无遮挡平场、源状态和现场批准的操作程序；按下采集后还会显示一次完整计划和预期脉冲总数，并要求再次确认。按当前四帧配置，Tomo_Manual 会请求每档四次曝光，总计 40 次。采集中会锁住模式切换、运动、普通采集、源预热/自检及其他模板生成按钮，保留急停入口。

采集原始图像到所选 `WORKDIR/save/<时间戳>`。每轮流程的清单与模型放在 `template/test/gain/sessions/<轮次>`；清单直接引用 `WORKDIR/save` 中的 MHD 文件。改变任一档位、电压、电流或帧数后，旧采集会作废并要求重采。点 `Build model` 后，脚本检查 2340×2952 几何和采集元数据、排除饱和及非单调像素、要求参考 ROI 至少 90% 像素有效、按实测平场均值排序，并生成一个本地 Python 模型目录。实测数据不满足这些质量门槛时拟合会失败，不会生成模型。

点 `Apply to MHD…` 可将模型应用到一张独立的 MHD，并在所选输出位置写入新的 float32 MHD/RAW 和 JSON 诊断报告。输入必须与模型采集的 `Tomo_Manual` 模式、几何和管电压元数据匹配。Acquire 页若检测到已配置的本地 Gain 模型会默认勾选它；操作者可明确取消。启用后，单帧和连续采集会在回调显示与写盘中使用同一模型，每帧只保存一对 MHD/RAW；处理状态写入该帧的 MHD 元数据，不另生成 JSON sidecar。普通采集根目录输出经过显示映射，标记为 `DisplayOnly=1`；模型标定输入仍保持未映射值。独立实时预览与正式采集帧是不同路径，目前不能据正式采集预览推断独立实时预览已应用本地校正。

本地实验 Gain 与 SDK Offset、Defect、Gain 兼容选项在当前界面互斥：勾选本地 Gain 会清除 SDK 选项；点击任一 SDK 兼容项会自动取消本地 Gain。原因是该模型训练时 SDK 校正选项为 0，当前实现不叠加其他校正。SDK 兼容选项通过校正位交给 iRay SDK；SDK 根据创建时的 WORKDIR、当前 subset 和配置查找 `.off/.dft/.gn`，HDCBCT 不解析这些厂商模板。本地 Offset/Defect 流程完成后，应把三种本地模型整合为固定顺序的一条应用链，并重新拟合 Gain。

`.off`、`.dft` 和 `.gn` 是 iRay SDK 的专有二进制校正数据文件，不是编程语言或可直接编辑的文本。当前文件头可见 `II` 和时间戳，后续布局由 SDK 解释；本地资料没有完整的官方格式规范。JSON 是可读的处理记录，NPY 保存本地模型数组；它们不能改名或冒充 SDK 模板。

只有生成模型和单张 MHD 离线应用需要 Python/NumPy；正常采集时由 HDCBCT 的 C++ 图像保存流程读取 JSON/NPY 模型，不要求启动 Python。2026-12-16 已通过软件从真实探测器采集 10 档、每档 4 帧并生成模型；本轮参数、覆盖率和留出图对照结果见下文。模型已经接入单帧/连续采集代码，但尚未在该新采集路径上实机验收校正结果。

## 目录内容

- `gain_stage_plan.csv`：旧 SDK Factory Mode 流程使用的 2×2 目标灰度序列；不是 Python 模型的输入点列表。
- `multipoint_gain.py`：按原多点逐像素分段线性模型适配本地 MHD/RAW；支持多帧均值、逐像素有效掩膜、分块拟合和应用、MHD 输出及前后均匀性诊断。不会连接探测器/X-Ray，也不会写 `WORKDIR/Correct`。
- `sessions/gain_20261216_210059_108/gainmodel/`：本次真实十档采集拟合出的本地模型，含 10 个平均平场、有效像素掩膜和 JSON 元数据；覆盖 91.80% 像素，达到脚本要求的 90%。
- `sessions/gain_20261216_210059_108/flat_manifest.csv`：本次 40 张真实 MHD 输入清单。GUI 重试清单另存为 `flat_manifest.ui-retry.csv`，数据来源相同。
- `sessions/gain_20261216_210059_108/comparison/heldout_500ms_ui_gain.mhd`：由 Correct 页“校正一张 MHD”按钮处理的留出图，旁边有指标报告。
- `sessions/gain_20261216_210059_108/comparison/heldout_500ms_before_after.png`：同一灰度窗的原图/校正图并排预览。
- `gain_stage_tracker.py`：创建人工记录表并检查 13 点记录。它不连接设备、不控制 X-Ray、不读写 SDK，也不生成 `.gn`。
- `gain_stage_log.csv`：运行 `init` 命令后生成，记录每点实际 kV、µA、曝光时间、帧数、中心灰度、绿色质量状态、饱和率、选择图像索引和图像/日志引用。

使用：

```powershell
python .\template\test\gain\gain_stage_tracker.py init `
  --output .\template\test\gain\gain_stage_log.csv
python .\template\test\gain\gain_stage_tracker.py check `
  .\template\test\gain\gain_stage_log.csv
```

检查默认使用本工程 ±10% 灰度带，要求 13 点均记录为 `GREEN`、`accepted=YES`，且选中图像索引落在该点采集帧范围内。默认饱和率限值为 0%；若设备负责人批准了其他限值，运行 `check --max-saturation-pct <批准值>` 并把批准依据写进备注。脚本通过只表示记录字段达到这些门槛，不代表 `.gn` 已生成或有效。

## 自有 Python 多点模型

清单 CSV 使用 `stage,mhd` 两列；相同 `stage` 下的多张 MHD 会先取均值，不同阶段按有效 ROI 的实测均值自动排序。示例：

```csv
stage,mhd
flat_01,../../../workdir/save/flat_01/0000.mhd
flat_01,../../../workdir/save/flat_01/0001.mhd
flat_02,../../../workdir/save/flat_02/0000.mhd
flat_03,../../../workdir/save/flat_03/0000.mhd
```

从 `template/test/gain` 目录运行：

```powershell
python .\multipoint_gain.py fit `
  --manifest .\my_flats.csv `
  --output .\gainmodel_20261216
python .\multipoint_gain.py apply `
  --model .\gainmodel_20261216 `
  --input .\held_out_flat\0000.mhd `
  --output .\comparison\0000_gain_corrected.mhd
```

`fit` 默认排除任一档达到 65535 的像素以及非有限、相邻档不递增的像素；有效像素须覆盖参考 ROI 至少 90%，否则不生成模型。这些无效像素应用时保持原值。`--roi` 仅控制参考均值与统计范围，不会裁切图像；格式为 `行起始:行结束,列起始:列结束`，终点不包含。`apply` 默认按原脚本的首/末段线性外推，也可选 `--outside identity` 让标定范围外的值保持原值。输出是 float32 MHD/RAW，旁边另写 JSON 指标报告。

输入应是无遮挡、未饱和的平场；不同强度档需要保持探测器模式、几何、binning、管电压/能谱一致，只改变可控的曝光强度。标定采集时 SDK 校正选项为 0，避免旧模板参与处理。不要把“启用/未启用旧模板”的两组图当成两个强度档，也不要把重复帧当成多档。验收需使用未参与拟合的独立平场，并在同一显示窗下观察原图与输出；报告的 CV/行列剖面是诊断量，不自动判定通过。

## 2026-12-16 真实采集结果

- 工作目录：`template/test/workdir`；探测器活动配置 `Filter1Mode4-1 / Tomo_Manual / 2×2`，60 kV / 50 µA。
- D01–D10 曝光：100、200、300、400、500、700、900、1100、1500、2000 ms；每档 4 帧，共 40 帧。MHD 为 2952×2340、float32。十档实测参考均值严格递增，完整列表保存在模型 `metadata.json`。
- 有效标定像素 6,340,937 / 6,907,680（91.80%）；其余像素因饱和或像素响应不单调而被排除。模型是实际数据的拟合结果，不是模拟图像。
- 留出图：`workdir/save/2026-12-16_20-15-52-226/0000.mhd`，500 ms、60 kV / 50 µA，未加入十档训练清单。全图 ROI CV 从 16.30% 降到 15.54%，列剖面 CV 从 2.23% 降到 0.97%，行剖面 CV 从 4.17% 升到 4.28%。结果有改善也有退化，不能据此称为全面校正通过；请结合相同显示窗的图像审阅。
- 模型已由 Correct 页“生成本地模板”按钮成功生成；随后通过 Correct 页“校正一张 MHD”按钮成功处理独立留出图。独立 CLI 拟合和应用也已交叉复核。之后新增的采集集成会把该模型应用到单帧/连续采集保存流程；实时预览不做本地 Gain 校正，采集集成仍待实机验收。

## 本地十档 Gain 实现核对

\`template/test/gain/multipoint_gain.py fit\` 默认严格要求 10 个不同的实测 stage；同一 stage 的多张 MHD 只作为重复帧平均，不会被计作新强度档。各档像素类型、几何、探测器模式、能谱、电压及电流必须一致，曝光时间可随档递增。十档不齐或质量门槛未通过时不会输出模型。

Correct 页默认尝试识别本机 Python；点击十档采集前会运行 `import numpy` 预检，失败则不开始该标定采集。已生成模型的普通单帧/连续采集路径由 HDCBCT C++ 代码读取模型数组并校正，不依赖 Python。模型不会替换 SDK `.gn`；其有效性仍需用独立留出图和实机采集结果审阅。

## 当前缺口

之前的 SDK Gain 计划是固定 `70 kV / 50 µA`、100–4000 ms 的 13 点序列。此前第 1 点实测 `CenterValue=296`，低于目标 1000；该结果说明旧 SDK 计划未完成，不影响本次 Python 多点算法，也没有作为训练数据。现有 `.gn` 是 2024 年旧模板，SDK 报 `invalid`。

iDetector 手册把 Factory Mode 的 Global Gain 和 SingleGain 区分开；这些说明只适用于制作厂家 `.gn` 的兼容路径。本项目本地 Gain 实验模型已生成并通过离线留出图处理，也已接入 HDCBCT 的单帧/连续采集保存路径；新路径仍待设备实测验收。本地模型不替换或转换活动 SDK 模板，也不应用于独立实时预览。旧 `.off/.dft/.gn` 仅在操作者明确选择时兼容验证，本地 Offset/Defect 和 Gain 最终重拟合仍待完成。
