# Gain 模板资料

本目录用于保存多点平场采集计划、离线质量分析脚本和后续 SDK `.gn` 候选的记录。

| 文件 | 用途 | 状态 |
|---|---|---|
| `multipoint_flat_compare.py` | 对多档平场做逐像素分段线性增益校正，并比较校正前后投影/重建 | 分析脚本；尚未适配本项目数据 |
| `analyze_gain_mhd.py` | 只读核对 MHD/RAW 元数据、像素质量、帧间差异并输出诊断图 | 已用于 2026-12-13 两组现场测试采集；ROI 排除仅供诊断 |
| `gain_preflight.ps1` | 只读检查 `[Gain]` 的点数、kV/uA、曝光时间、帧数和顺序 | 已验证；不连接设备、不曝光 |
| `gain_preflight_70kV_50uA_78_20261212.csv` | 当前 `CBCTcalib.ini` 13 点计划的只读预检 | 13 点有效、78 帧、粗略代理递增；未获曝光批准，非剂量验收 |
| `gain_multipoint_workflow.md` | 本项目 Gain 采集、分析、SDK 生成和验收流程 | 执行说明 |
| `gain_raw_analysis_20261213.md` | 12 月 13 日两组 60 kV/500 ms 采集审查 | 仅单次 Tomo Manual 采集；不构成 13 点 Gain 输入 |
| `gain_raw_frame_stats_20261213.csv`, `gain_raw_pair_comparison_20261213.csv`, `gain_raw_setting_comparison_20261213.csv` | 原始帧、同组重复性和两档设置的统计明细 | 由只读分析脚本生成 |
| `gain_mhd_diagnostic_20261213.png` | 两组帧的空间灰度和列均值诊断图 | 饱和边缘高亮；不建议据此裁切 |

当前 `CBCTcalib.ini` 的 Gain 计划为 13 个点，因此 Gain 是三类模板中“小版本/曝光点”最多的一类。这里的 13 点是采集点，不是 13 个可以随意互换的 `.gn` 文件。

`multipoint_flat_compare.py` 当前默认外部示例路径、`2048×2048`、`uint16` 和 720 角度；本项目常见保存 RAW 是 `2340×2952`、`float32`，所以这个研究用多点分段校正脚本必须完成本地化配置并先通过只读质量检查，不能直接运行或把输出改名为 `.gn`。`analyze_gain_mhd.py` 只负责已保存图像的只读审计，也不会生成 `.gn`。

当前 HDCBCT Gain 流程在每点曝光后读取 SDK `CenterValue`，与 `workdir\iDetectorConfig.ini` 中 2×2 `Gain2x2\Gain_n` 目标值比较。只有误差不超过 ±10%、SDK 未标记 `ImageQualityNG`，才会选择该点的第 0 张图；任何配置缺失、灰度超限、质量标记、命令失败或超时都会停止后续曝光并跳过 `.gn` 生成。超限后要先调整曝光计划再重新开始，不会在后台自动重拍。

这条门控依据官方 Mammo1012P SDK 示例的中心灰度目标及“小于 10%”检查提示实现；SDK 示例本身没有强制拒绝超限图像，HDCBCT 将它设成了本工程的硬门槛。它不保证等同于 iDetector 的绿色判定，也未复刻人工预览和 `Accept`/重拍交互。运行前仍需负责人审核曝光参数、平场和安全条件；需要现场调曝光或逐图重拍时，使用官方 iDetector 的 Factory Mode 流程。

Tomo 目标目录目前已有旧版 `workdir\Correct\Filter1Mode4\global_gain_2340x2952.gn`，大小 179,600,720 字节，SHA-256 为 `9C8689C93D3D77FFC958B08D5DC6B000F597FB1FC934325D1F14A90B65748DDA`。`workdir\Correct\raw\global_gain_2340x2952.gn` 与其 SHA-256 完全相同，可作为重做前回滚副本。SDK 生成会写入当前模板 subset；正式开始前仍需再次确认并保留该回滚副本。

2026-12-13 的实机流程已切换到 `Filter1Mode4 / Normal / 2x2`。A 方案首点实际启动后，在 70 kV / 50 µA / 100 ms 得到 SDK `CenterValue=296`，低于 `Gain2x2` 目标 1000，保护门控停止了流程；后续 12 点和 `Cmd_GainGeneration` 未执行。旧 `.gn` 未改写且仍为 `invalid`，不能当作新模板。继续曝光前需先确定能达到官方灰度目标的逐点参数。完整记录见 `gain_multipoint_workflow.md` 第 3.6 节。
