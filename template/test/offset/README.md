# Offset 4-1 测试候选

## 本地模型工作流（2026-12-17）

本地 Offset 采用 `metadata.json + offset_residual.npy`，数组为小端 float32 `(2340,2952)`。Correct 页“从暗场清单生成本地 Offset”会调用 `local_offset.py`，清单为 `mhd` 单列 CSV。拟合要求至少 16 帧、输入是 `DisplayOnly=0 / MET_FLOAT` 的同几何 Tomo_Manual 原始暗场，并必须明确确认 X 射线已关闭；输出按批次写入 `sessions/<batch>/offsetmodel/`，不覆盖活动 SDK 目录。

算法保存的是逐像素暗场均值相对全图中位数的残差，应用为 `input - residual`，避免任意改变全图亮度基线。拟合通过仅代表输入/稳定性检查通过，不代表硬件采集或横纹修正已验收。现有旧 `.off` 和 2026-12-11 候选不能当作本地输入；当前没有足够的已确认重复暗场，因此尚未产生本地 Offset 模型。

> 本文件记录的是旧 SDK `.off` 查找/兼容验证候选，不是正式本地 Offset 模板。当前本地模型须用新采集且确认无 X 射线的重复暗场帧生成；旧文件名副本和 SDK `valid` 状态都不能代替该流程。

目标模式：`Filter1Mode4-1 / AppMode=3 / ExpMode=3 / 2×2`  
SDK 目标目录：测试工作目录中的 `Correct/Filter1Mode4`

`offset_2340x2952_3_3000.off` 是 `offset_2340x2952_0_3000.off` 的逐字节副本，后者来自官方 iDetector 的 `Filter1Mode4` 归档。两个文件 SHA-256 均为：

```text
C01DAB1AB509B50458A98C5CBD6FE205C5DFEB5FF069D79E186251895DE5C14A
```

这个副本用于检查 SDK 在 4-1 下是否按 `_3_3000.off` 文件名加载模板，以及同一暗场数据能否用于该 Tomo Manual 读取模式。它不是在 `ExpMode=3` 下重新采集的 Offset，也不能仅凭文件名存在或 `valid` 状态判定效果通过。

本机 iRay 用户手册说明 Mammo1012P Tomo 支持生成 Pre-Offset，并要求生成前避开上次曝光残影；Tomo_Manual 主曝光对应 HW-PreOffset。仓库里的 SDK Offset 示例只演示 `AppMode=3 / ExpMode=0`，没有展示 4-1。HDCBCT 模板页已允许在精确的 4-1 配置下发出 `Cmd_OffsetGeneration`，输出隔离在当前选定的测试工作目录；这条路径需要从 SDK 日志和 validity 实测确认。

## 验收记录

| 项目 | 结果 |
|---|---|
| 4-1 属性读回 | 待实机 |
| `offset_2340x2952_3_3000.off` validity | 待实机 |
| SDK 日志实际加载路径 | 待实机 |
| 球管关闭及 Offset 完成事件 | 待实机 |
| 独立暗场行/列残差 | 待实机 |
| 与无校正图像的单变量对照 | 待实机 |

在这些项目完成前，候选只用于 `template/test/workdir` 中的工程验证。
