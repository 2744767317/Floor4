# Offset 模板资料

> 当前目标已调整：本软件正式 Offset 将改为本地 JSON/NPY 暗场模型。此目录里的 `.off`、SDK 部署和历史平均结果仅作来源/回滚/参考资料；本地 Offset 采集、拟合、应用和质量验收流程尚未完成。不得把现存 SDK `.off` 当成本地 Offset 已重做或已达标。

本目录只存放目标探测器 `Filter1Mode4 / 2×2 / 2340×2952` 的 Offset 候选、回滚基线和暗场离线分析结果。

| 文件 | 用途 | 状态 |
|---|---|---|
| `offset_2340x2952_0_3000_iDetector_20261214.off` | 2026-12-14 从官方 iDetector `Mammo1012P/Correct/Filter1Mode4` 目录归档的新版 Offset | 已复制到软件活动路径；SDK validity 和独立暗场验收待复核 |
| `deployment_20261214/offset_2340x2952_0_3000_before_replace.off` | 替换前软件活动目录中的 Offset | 2026-12-14 回滚备份，只读保留 |
| `offset_2340x2952_0_3000.off` | 2026-12-11 根工程 `Cmd_OffsetGeneration` 输出的受控副本 | 旧版候选，已被 12-14 文件替换；保留用于比较 |
| `offset_baseline_before_regen_20261211_171521.off` | 重做前的回滚基线 | 只读保留，不作为新模板 |
| `offset_candidate_average_darkframes_20261211.raw` | 三组候选暗场的逐像素平均，`float32` | 离线分析候选，不是 `.off` |
| `offset_candidate_average_darkframes_20261211.mhd` | 上述 RAW 的 MetaImage 描述 | 随 RAW 使用 |
| `offset_candidate_average_darkframes_20261211.stats.txt` | 输入组和平均结果统计 | 审计记录 |
| `offset_deployment_20261214.md` | 新版替换路径、SHA-256 与验收边界 | 操作记录 |

## 使用边界

- `.off` 是 SDK 专用容器；不能把 `.raw` 改名为 `.off`，也不能把离线平均直接部署到 `workdir\Correct`。
- 新版已按用户指示复制到 `workdir/Correct/Filter1Mode4/offset_2340x2952_0_3000.off`；文件复制成功不等于 SDK validity 或暗场效果验收通过。使用前需重读 SDK validity 并做独立暗场复测/效果对比。
- 替换前活动文件已另存到 `deployment_20261214/`；新版归档副本保留在本目录，可用于复核和恢复。
- 三组暗场中 `2026-12-02_10-01-41` 与另外两组均值明显偏离，合并平均结果只能用于比较，不代表正式 Offset。
- 4-1 文件名匹配候选和隔离 SDK 工作目录位于 `template/test`。其中 `_3_3000.off` 是官方 `_0_3000.off` 的字节副本，只用于验证 4-1 的查找路径；不是新采集模板，validity 和效果仍待实机验收。

详细流程见上级目录的 `探测器三类模板重新制作事项与流程.md`。
