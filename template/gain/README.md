# Gain 模板资料

本目录保留本地多点算法、平场审计资料与采集历史。当前产品目标是三类校正全部使用 HDCBCT 本地 JSON/NPY 模型；旧 `.off/.dft/.gn` 仅作为显式 SDK 兼容参考，不是本轮模板质量验收对象。现有 JSON/NPY Gain 仍是实验模型，需在新的本地 Offset/Defect 流程确定后重新拟合和验收；不得把当前模型直接当作最终 Gain。

| 文件 | 用途 | 状态 |
|---|---|---|
| `multipoint_flat_compare.py` | 对多档平场做逐像素分段线性增益校正，并比较校正前后投影/重建 | 分析脚本；尚未适配本项目数据 |
| `../test/gain/multipoint_gain.py` | 沿用上方逐像素分段线性公式，适配本地 2340×2952 MHD/RAW 并生成/应用本地 Python 模型 | Correct 页用于标定和独立 MHD 应用；Acquire 页由 HDCBCT C++ 保存流程读取生成的模型 |
| `../test/gain/README.md` | 本地 Python 多点模型、Correct 页采集流程、尺寸与数据要求 | 当前操作说明 |
| `analyze_gain_mhd.py` | 只读核对 MHD/RAW 元数据、像素质量、帧间差异并输出诊断图 | 已用于 2026-12-13 两组现场测试采集；ROI 排除仅供诊断 |
| `gain_preflight.ps1` | 只读检查 `[Gain]` 的点数、kV/uA、曝光时间、帧数和顺序 | 已验证；不连接设备、不曝光 |
| `gain_preflight_70kV_50uA_78_20261212.csv` | 当前 `CBCTcalib.ini` 13 点计划的只读预检 | 13 点有效、78 帧、粗略代理递增；未获曝光批准，非剂量验收 |
| `gain_multipoint_workflow.md` | 本项目 Gain 采集、分析、SDK 生成和验收流程 | 执行说明 |
| `gain_raw_analysis_20261213.md` | 12 月 13 日两组 60 kV/500 ms 采集审查 | 仅单次 Tomo Manual 采集；不构成 13 点 Gain 输入 |
| `gain_raw_frame_stats_20261213.csv`, `gain_raw_pair_comparison_20261213.csv`, `gain_raw_setting_comparison_20261213.csv` | 原始帧、同组重复性和两档设置的统计明细 | 由只读分析脚本生成 |
| `gain_mhd_diagnostic_20261213.png` | 两组帧的空间灰度和列均值诊断图 | 饱和边缘高亮；不建议据此裁切 |
| `../test/gain/gain_stage_plan.csv` | 从 `Gain2x2` 目标值整理的 13 点记录模板 | 不含曝光参数或实测图像 |
| `../test/gain/gain_stage_tracker.py` | 创建/检查逐点记录表 | 只做人工记录 QC，不控制硬件或生成 `.gn` |

## Correct 页本地多点流程（2026-12-16；采集接入更新于 2026-12-17）

> 当前优先级更新于 2026-12-17：Offset、Defect、Gain 的正式目标均为 HDCBCT 本地 JSON/NPY 模型。以下“SDK 主路径”等表述已作历史说明；本地 Offset/Defect 尚未实现，现有 Gain 仍为实验模型。

Correct 页的 `Local multi-point Gain` 卡片已集成本地十档工作流。它要求探测器 Ready、`Tomo_Manual / 2×2 / Filter1Mode4-1`、停止实时预览，并使用已选工作目录下的 `save` 文件夹。每档固定相同 kV、µA、模式和几何，采集多个 MHD/RAW 帧；SDK 校正选项置为 0。默认档位从 100 ms 递增到 2000 ms：`100, 200, 300, 400, 500, 700, 900, 1100, 1500, 2000`，可在表格中改动，但必须严格递增且不超过 4000 ms。每个强度档默认 4 帧，默认参数为 60 kV / 50 µA。

隔离试跑时，在 Home 页选择 `template/test/workdir` 作为当前工作目录；流程将原始帧保存到该目录的 `save` 文件夹。

这些曝光时间是可编辑的起始采集计划，原 `multipoint_flat_compare.py` 没有规定 kV、µA 或曝光时间表。启动前，操作者必须逐档核对参数、无遮挡平场、源状态和现场批准的操作程序；按下采集后还会显示完整计划与预期脉冲总数，并要求再次确认。按当前四帧配置，Tomo_Manual 每档请求四次曝光，总计 40 次。采集中会锁住模式切换、运动、普通采集、源预热/自检及其他模板生成按钮，保留急停入口。

原始图像保存到所选 `WORKDIR/save/<时间戳>`。每轮流程的清单与模型保存在 `template/test/gain/sessions/<轮次>`；清单引用 `WORKDIR/save` 中的 MHD 文件。改变任一档位、电压、电流或帧数后，旧采集会作废并要求重采。点 `Build model` 后，脚本检查 2340×2952 几何和采集元数据、排除饱和及非单调像素、要求参考 ROI 至少 90% 像素有效、按实测平场均值排序，并生成本地 Python 模型目录。实测数据不满足这些质量门槛时拟合会失败。

点 `Apply to MHD…` 可将模型应用到一张独立的 MHD，并在选择的位置写入新的 float32 MHD/RAW 和 JSON 诊断报告。输入必须与模型采集的 `Tomo_Manual` 模式、几何和管电压元数据匹配。当前 Acquire 页若检测到可用的本地 Gain 模型会默认选中；SDK `.gn` 位于默认关闭的独立兼容选项。普通采集只为每帧保存一个 MHD/RAW 文件对，处理状态写入 MHD 元数据，不另生成 JSON sidecar、PNG 或显示副本。采集回调预览与保存使用同一 Gain 模型和显示映射；独立实时预览仍未应用本地校正模型。本地实验 Gain 与 SDK 兼容选项互斥，因为训练平场时 SDK 校正选项为 0。模型效果仍需结合留出平场、同一显示窗和实机采集结果审阅。

生成模型及独立 MHD 应用需要安装 NumPy 的 Python；普通采集时由 HDCBCT C++ 读取 JSON/NPY 模型，不需要 Python 运行环境。十档数据与模型状态见下文记录。

### 2026-12-16 对话核查

`workdir/save/2026-12-16_15-36-49-048` 与 `workdir/save/2026-12-16_15-37-15-440` 各有 2 帧，元数据均为 60 kV / 50 µA / 500 ms、2340×2952、Tomo Manual。它们是同曝光的两次采集，不能组成多点标定。`template/test/gain/sessions` 当前没有已拟合模型；不得从这两组图或旧 `.gn` 伪造一个十档 Python 模型。

（历史记录，已由 2026-12-17 的本地模板决策取代。）当时采集页主路径为 SDK 原生 `.gn`；现在该入口只作为默认关闭的兼容选项。旧 `.gn` 的 validity 不代表本地模型或图像质量通过，也不会被 Python 模型替换或转换。

## 当前重做方案

优先以 `multipoint_flat_compare.py` 的逐像素分段线性模型为算法基准，使用 `template/test/gain/multipoint_gain.py` 生成本地 Python 模型。几何固定为本地采集尺寸 `2340×2952`（MHD `DimSize=2952 2340`，`float32`）；模式、像素间距、管电压和像素类型等 MHD 元数据也必须匹配。每个模式/能谱独立建模。2026-12-16 已完成十档平场采集和模型拟合，模型目录与留出图指标见 `template/test/gain/README.md`。

后文 SDK Factory Mode 记录用于说明 `.gn` 历史流程；HDCBCT 本地 JSON/NPY 是当前目标。现有本地 Gain 属实验模型，待本地 Offset 和 Defect 的处理方式冻结后重新拟合。

当前 `CBCTcalib.ini` 的 Gain 计划为 13 个点，因此 Gain 是三类模板中“小版本/曝光点”最多的一类。这里的 13 点是采集点，不是 13 个可以随意互换的 `.gn` 文件。

`multipoint_flat_compare.py` 当前默认外部示例路径、`2048×2048`、`uint16` 和 720 角度；本项目 MHD 记录 `DimSize=2952 2340`、数组尺寸 `2340×2952`、`float32`。本地化实现放在 `template/test/gain/multipoint_gain.py`，拟合和应用都强校验这个几何尺寸及可用的采集元数据。它生成的是 JSON/NPY 本地模型，不是 SDK `.gn`；HDCBCT C++ 采集保存流程现已加载该模型并校正输出。`analyze_gain_mhd.py` 只负责已保存图像审计。

Correct 页已恢复 SDK 原生 Gain 生成入口。历史 SDK Gain 流程在每点曝光后读取 SDK `CenterValue`，与 `workdir\iDetectorConfig.ini` 中 2×2 `Gain2x2\Gain_n` 目标值比较。只有误差不超过 ±10%、SDK 未标记 `ImageQualityNG`，才会选择该点的第 0 张图；任何配置缺失、灰度超限、质量标记、命令失败或超时都会停止后续曝光并跳过 `.gn` 生成。超限后要先调整曝光计划再重新开始，不会在后台自动重拍。

这条门控依据官方 Mammo1012P SDK 示例的中心灰度目标及“小于 10%”检查提示实现；SDK 示例本身没有强制拒绝超限图像，HDCBCT 将它设成了本工程的硬门槛。它不保证等同于 iDetector 的绿色判定，也未复刻人工预览和 `Accept`/重拍交互。运行前仍需负责人审核曝光参数、平场和安全条件；需要现场调曝光或逐图重拍时，使用官方 iDetector 的 Factory Mode 流程。

Tomo 目标目录目前已有旧版 `workdir\Correct\Filter1Mode4\global_gain_2340x2952.gn`，大小 179,600,720 字节，SHA-256 为 `9C8689C93D3D77FFC958B08D5DC6B000F597FB1FC934325D1F14A90B65748DDA`。`workdir\Correct\raw\global_gain_2340x2952.gn` 与其 SHA-256 完全相同，可作为重做前回滚副本。SDK 生成会写入当前模板 subset；正式开始前仍需再次确认并保留该回滚副本。

2026-12-13 的实机流程已切换到 `Filter1Mode4 / Normal / 2x2`。A 方案首点实际启动后，在 70 kV / 50 µA / 100 ms 得到 SDK `CenterValue=296`，低于 `Gain2x2` 目标 1000，保护门控停止了流程；后续 12 点和 `Cmd_GainGeneration` 未执行。旧 `.gn` 未改写且仍为 `invalid`，不能当作新模板。继续曝光前需先确定能达到官方灰度目标的逐点参数。完整记录见 `gain_multipoint_workflow.md` 第 3.6 节。

`template/test/gain` 新增的记录工具不会替代 HDCBCT/SDK 的 Factory Mode。13 个点没有全部达到灰度范围并经审核、选择前，不应生成新 `.gn`。
