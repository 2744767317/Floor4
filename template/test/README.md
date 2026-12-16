# 三类 SDK 模板隔离工作目录

创建日期：2026-12-16  
目标：Mammo1012P，Tomo 2×2，2340×2952  
工作目录：`template/test/workdir`

本目录保留旧 SDK 模板流程的隔离工作目录和候选文件，也存放本地 Gain 实验数据。当前产品目标已改为 Offset、Defect、Gain 全部重做为 HDCBCT 本地 JSON/NPY 模型；本目录的 `.off/.dft/.gn` 仅供明确选择的 SDK 兼容验证，不是正式模板目标。正式 `workdir/Correct` 不作为测试生成目标。测试工作目录的 `config.ini` 默认校正选项为 `0`。

此处 SDK 模板路径和 validity 说明只适用于显式开启兼容选项时。iDetector 导出的原生 `.off/.dft/.gn` 可以由 iRay SDK 原样读取，但不自动成为 HDCBCT 本地模型。当前已有本地 JSON/NPY Gain 仍是实验模型；本地 Offset/Defect 模型和统一应用链尚未完成。

## 当前候选

| 项目 | 测试文件 | 来源和当前状态 |
|---|---|---|
| Offset 4-1 | `workdir/Correct/Filter1Mode4/offset_2340x2952_3_3000.off` | 由官方 iDetector 的 `_0_3000.off` 按字节复制并改成 SDK 在 4-1 下查找的文件名；两文件 SHA-256 相同。它不是 4-1 暗场采集产物。将由 SDK 在隔离目录重新生成。 |
| Offset Normal | `workdir/Correct/Filter1Mode4/offset_2340x2952_0_3000.off` | 官方 iDetector 归档版，保留为旧文件来源记录；新的模板在隔离目录里生成。 |
| Defect 去线候选 | `workdir/Correct/Filter1Mode4/global_defect_2340x2952.dft` | 从历史 2340×2952 DFT 生成：删除其 1 条水平线、25 条竖线、25 条双读出列线及这些线上对应的点标记，保留 53 个不在这些线上的点。它是旧候选；新的 DFT 将由 SDK 采集生成。 |
| Defect 全清候选 | `defect/global_defect_2340x2952_all_cleared.dft` | 0 点/0 线，用作诊断基线；没有坏点/坏线校正能力。 |
| Gain | `workdir/Correct/Filter1Mode4/global_gain_2340x2952.gn` | 隔离目录尚无新 SDK `.gn`。两份本地 JSON/NPY Gain 模型是独立实验模型，不属于 SDK 模板；SDK 原生 Gain 计划已接回 Correct 页，但首点历史实测未达目标灰度，重新曝光前必须复核计划。 |

### 解释图像中的规则横纹

21:48 采集预览里的规则横纹间距与历史 DFT 的 25 条竖线（最小间隔 64 像素）相符；保存图像的坐标轴经过转置，竖线会显示成横线。但该次 4-1 使用路径中的活动 DFT 经 iRay 接口检查为全空，且先前两帧差值与 Offset 图样相关系数约 0.93。因此，旧 DFT 线标记和 4-1 Offset 缺失/不匹配都要分开对照；本候选不能证明其中任一项就是该次横纹的唯一原因。

## 当前 SDK 生成流程

Correct 页按以下顺序生成自有模板：

1. 选择 `template/test/workdir`，初始化探测器并按模板要求激活目标模式。
2. SDK Offset：在目标 4-1 模式运行暗场命令，不启动 X-ray。
3. SDK Defect：切到 Tomo Normal / 2×2 / Filter1Mode4，按两份已对齐的 INI 计划，通过 HDCBCT 的 X-ray 控制逐点曝光并由 SDK 生成 DFT。
4. SDK Gain：保持 Tomo Normal / 2×2 / Filter1Mode4，逐点检查 CenterValue 与 SDK 目标灰度；全部通过后由 SDK 生成原生 GN。
5. 回到实际采集模式刷新 validity，再勾选需要的 SDK Offset、Defect、Gain 组合；单帧每帧保存一对 MHD/RAW，连续采集按帧保存对应文件对。

正式采集只接受 SDK 对当前模式报告为 `valid` 的模板。SDK 三个选项现在是独立复选框，可按需组合；本地 Gain 实验模型保持单独选择，因为训练时 SDK 校正关闭。

## 4-1 Offset 生成入口

软件模板页的 Offset 检查允许 `AppMode=3 / ExpMode=3 / Binning=2×2 / Filter1Mode4-1`，并要求探测器 Ready、无采集或预览。Offset 命令为探测器暗场生成，不要求初始化 X-Ray 控制器；操作时仍应确认球管输出关闭。应用会阻止将新模板直接写入正式 `D:\HDCBCT\workdir`，请使用本目录。

官方 Mammo1012P Offset 示例展示的是 Tomo Normal；本机 SDK 对 4-1 命令的接受情况仍需实机确认。若 SDK 拒绝或 validity 未变为 `valid`，保留日志和旧候选，不把 `_0` 文件认作新采集的 Offset。

## 两份采集计划

模板页用 `CBCTcalib.ini` 控制 HDCBCT 实际发送给光源的电压、电流、曝光时间和帧数；SDK 用 `iDetectorConfig.ini` 的 Defect 灰度目标和 Gain2x2 目标灰度/帧数。测试工作目录中的两份文件已做结构性对齐：Defect 的点电压、曝光窗和帧数一致；Gain 的逐点曝光窗和帧数一致。它们仍是待实机确认的计划参数，不表示曝光剂量已经批准或这些点已达到目标灰度。

历史 Gain 首点记录为 CenterValue 296、SDK 目标 1000，因此当前计划不能直接视为可用。Correct 页会在曝光前显示该记录并要求操作者复核；SDK 逐点灰度门控失败时会停止后续点，不生成不完整的 `.gn`。

## 2026-12-16 活动目录部署记录

用户要求直接替换活动模板后采集对照。本次先把活动文件备份到
`workdir/Correct/_backup_before_template_rebuild_20261216/Filter1Mode4`，然后部署：

- Offset：新增活动文件 `workdir/Correct/Filter1Mode4/offset_2340x2952_3_3000.off`。隔离目录中的 HDCBCT 连接到探测器后切换到 `Filter1Mode4-1 / ModeIndex 7`，SDK 将该文件报告为 `offset:valid`。其内容仍与 Normal `_0_3000.off` 字节相同；这验证了 4-1 的文件名查找和 SDK validity，不代表已经采集了新的 4-1 暗场 Offset。
- Defect：将 53 个孤立点、0 条行线/列线的候选复制为活动 `global_defect_2340x2952.dft`。原活动 DFT 为 0 点/0 线。候选通过本地 iRay 接口检查，但本次设备日志中的 `defect:absent` 出现在默认校正关闭时；活动候选尚未通过 SDK 有效性回读或图像对照。
- Gain：隔离目录暂无新 SDK `.gn`；活动旧文件未改动。Gain 计划首点曾低于目标灰度。当前正式目标是本地 JSON/NPY 模型；现有本地 Gain 仍属实验模型，本地 Offset/Defect 尚待实现。SDK `.gn` 只作显式兼容验证。

截至记录时，探测器初始化成功、模式为 `Filter1Mode4-1`，球管回读为 `0 kV / 0 µA`；尚未执行模板对照采集。Windows Defender 防火墙权限对话框阻挡了后续 UI 操作，需由现场用户自行处理后才能继续。观察到的横黑线还不能归因于活动 DFT 线掩码：替换前活动 DFT 本身是 0 线，因此需要在相同曝光和显示窗设置下比较 Offset/Defect 开关，并保存原始 MHD 与 SDK 日志。

## 审阅前检查

- `workdir/config.ini` 默认校正选项为 `0`，默认 subset 为 `Filter1Mode4-1`。
- `MammoApplicationMode.ini` 把 4-1 映射到 `Correct/Filter1Mode4`；文件路径与 SDK 日志里的 Normal 校正目录一致。
- 此处 Offset `_3` 和 `_0` 文件内容完全相同；两者状态要分别在相应 ExpMode 下读取。
- 此处 Defect 去线版是候选，不等同于从新采集重新生成的厂家 DFT。
- 不把 Python 模型改名为 `.gn`，不覆盖活动正式目录；Gain 的 SDK 原生 `.gn` 尚未生成。

详细记录见 `offset/README.md`、`defect/README.md` 和 `gain/README.md`。

本地 Gain 试验区保留十档 Python 采集、拟合和离线 MHD 应用功能。当前正式目标是本地 JSON/NPY 三模板；本地 Gain 目前仍属实验模型，本地 Offset/Defect 流程尚未实现。SDK `.off/.dft/.gn` 只是采集页默认关闭的兼容选项；文件兼容与 SDK validity 均不等于本地模型已生成或图像质量通过。
