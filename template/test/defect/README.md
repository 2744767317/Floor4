# Defect 测试候选

## 本地模型工作流（2026-12-17）

本地 Defect 采用 `metadata.json + defect_mask.npy`，布尔数组 shape 为 `(2340,2952)`。Correct 页从两个 `mhd` 单列 CSV 清单读取重复暗场和平场，`local_defect.py` 要求每类至少 5 帧、未映射 float32 和相同模式几何；候选写入 `sessions/<batch>/defectmodel/`。脚本按跨帧持续异常生成候选掩膜并记录阈值、来源和 SHA-256；掩膜由应用器用八邻域中位数替换。

掩膜生成后必须审阅可视化、点/行/列计数、原图和修复图，再决定是否启用。脚本生成的候选不自动等于硬件质量合格。旧 `.dft` 只作兼容/参考，不能转换成有来源证明的本地 Defect。当前没有合格的本地暗场/平场成对数据，因此尚未产生或启用本地 Defect 模型。

> 本文件记录的是旧 SDK `.dft` 候选检查，不是正式本地 Defect 模板。当前本地缺陷模型须从同几何多帧暗场和平场重新建立；旧 DFT 的点数、线数或 SDK validity 都不能代替本地模型和图像验收。

目标几何：2340×2952，2×2，`Filter1Mode4` / 4-1 共用的 DFT。

| 文件 | 内容 | 用途 |
|---|---|---|
| `source/global_defect_2340x2952_before_line_edit.dft` | 历史备份：76,193 点、1 条水平线、25 条竖线和 25 条双读出线 | 保留原始来源；只读 |
| `global_defect_2340x2952_line_masks_removed.dft` | 去掉线及线坐标上的点后，保留 53 个孤立点；0 行线、0 列线 | 横纹诊断候选 |
| `global_defect_2340x2952_all_cleared.dft` | 0 点、0 行线、0 列线 | 仅作“缺陷校正关闭效果”的模板基线 |
| `../workdir/Correct/Filter1Mode4/global_defect_2340x2952.dft` | 去线候选的 SDK 文件名副本 | 测试工作目录实际加载文件 |
| `../../defect/dft_tools.ps1` | 官方 `FpdSys_MAM.dll` 检查/编辑工具 | `-ClearLines` 会删掉标记线及其行列上的点，保留其余点 |

原候选的 25 条竖线最小间隔为 64 像素。保存的 MHD/RAW 轴经过转置，竖线在预览中显示为横线；这与 12 月 15 日规则横纹的间距相符。去线候选按官方 DFT 接口重新读取的尺寸和掩膜数均正确，但目前没有 iDetector Local File 预览，也没有在硬件上做校正前后对照。

当前正式 `Filter1Mode4` DFT 以及 4-1 实际映射目录中的 DFT 已确认是全清版。因此，这个历史源文件不能被当作“本次采集已加载的 DFT”；测试时需确认 SDK 日志中的实际读取路径。此前校正关闭/开启帧差与 Offset 图样相关系数约 0.93，Offset 也要独立检查。

## 复核命令

```powershell
& '.\template\defect\dft_tools.ps1' -Action Inspect -InputDft `
  '.\template\test\defect\global_defect_2340x2952_line_masks_removed.dft', `
  '.\template\test\defect\global_defect_2340x2952_all_cleared.dft'
```

线标记操作应按官方 Local File 预览确认坐标后再执行。工具默认不覆盖源文件；`-ClearLines` 会同时删除线坐标上的点标记，因为历史 DFT 中这些点与整线标记重合。不能据“去线”推断探测器无坏点。
