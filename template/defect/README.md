# Defect 模板资料

本目录存放目标探测器 `2340×2952` 的 DFT 候选、来源记录以及检查/编辑工具。

| 文件 | 用途 | 状态 |
|---|---|---|
| `defect_candidate_2340x2952_20261211.dft` | 原计划中的候选本体 | **当前缺失**；需从已确认源 DFT 重新导出 |
| `defect_candidate_2340x2952_20261211.provenance.md` | 候选来源、尺寸、统计和哈希 | 审计记录，不能替代 DFT 本体 |
| `defect_candidate_2340x2952_cleared_20261211.dft` | 清空点/行/列标记的候选 | 仅用于复核；不代表探测器没有缺陷 |
| `defect_candidate_2340x2952_cleared_20261211.provenance.md` | 清空版的生成和 iDetector 预览记录 | 审计记录 |
| `dft_dimension_report_20261211.csv` | 已检查 DFT 的尺寸和缺陷计数 | 检查报告 |
| `dft_tools.ps1` | 通过官方 DLL 检查或生成候选 DFT | 只写 `template`，默认不覆盖源文件 |

## 使用边界

- 当前目录没有把 `workdir\Correct` 中的正式 DFT 移入；这些文件仍由软件运行目录管理。
- `dft_tools.ps1` 不连接探测器、不曝光，也不执行 Download/Upload；生成后必须用 iDetector Local File 预览复核。
- 白点、白线和白边必须来自已确认的探测器缺陷，不能为了消除图像伪影而盲目扩大缺陷区域。

详细操作见上级目录的 Defect 章节。
