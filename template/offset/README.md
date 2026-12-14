# Offset 模板资料

本目录只存放目标探测器 `Filter1Mode4 / 2×2 / 2340×2952` 的 Offset 候选、回滚基线和暗场离线分析结果。

| 文件 | 用途 | 状态 |
|---|---|---|
| `offset_2340x2952_0_3000.off` | 由 SDK `Cmd_OffsetGeneration` 生成的受控副本 | SDK 候选；仍需 validity 和独立暗场验收 |
| `offset_baseline_before_regen_20261211_171521.off` | 重做前的回滚基线 | 只读保留，不作为新模板 |
| `offset_candidate_average_darkframes_20261211.raw` | 三组候选暗场的逐像素平均，`float32` | 离线分析候选，不是 `.off` |
| `offset_candidate_average_darkframes_20261211.mhd` | 上述 RAW 的 MetaImage 描述 | 随 RAW 使用 |
| `offset_candidate_average_darkframes_20261211.stats.txt` | 输入组和平均结果统计 | 审计记录 |

## 使用边界

- `.off` 是 SDK 专用容器；不能把 `.raw` 改名为 `.off`，也不能把离线平均直接部署到 `workdir\Correct`。
- 只有 SDK validity、尺寸/subset/binning、独立暗场复测和回滚记录均通过后，才可申请替换活动模板。
- 三组暗场中 `2026-12-02_10-01-41` 与另外两组均值明显偏离，合并平均结果只能用于比较，不代表正式 Offset。

详细流程见上级目录的 `探测器三类模板重新制作事项与流程.md`。
