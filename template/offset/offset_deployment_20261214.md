# Offset 模板替换记录（2026-12-14）

## 来源与目标

- 来源：`D:\HDCBCT\doc\Tools\iDetector\x64\work_dir\Mammo1012P\Correct\Filter1Mode4\offset_2340x2952_0_3000.off`
- 来源目录：官方 iDetector 的 `Mammo1012P / Correct / Filter1Mode4`
- 来源文件时间：2026-12-14 15:46:50（本机时间）
- 目标：`D:\HDCBCT\workdir\Correct\Filter1Mode4\offset_2340x2952_0_3000.off`
- 归档副本：`D:\HDCBCT\template\offset\offset_2340x2952_0_3000_iDetector_20261214.off`
- 目标几何：`Filter1Mode4 / 2×2 / 2340×2952`
- 文件大小：13,816,400 字节

## 校验和回滚

| 文件 | SHA-256 |
|---|---|
| iDetector 来源、新版归档副本及替换后的活动文件 | `C01DAB1AB509B50458A98C5CBD6FE205C5DFEB5FF069D79E186251895DE5C14A` |
| 替换前活动文件备份 `deployment_20261214/offset_2340x2952_0_3000_before_replace.off` | `10AF58A1B3963FA48EE08A6AC7B0FB8CD305523BB98EB5D3EA29F065958382F5` |

复制后重新计算哈希，活动目标与 iDetector 来源一致；替换前备份与原活动文件一致。原有
`offset_baseline_before_regen_20261211_171521.off` 和 12-11 候选副本均保留。

## 验收边界

本记录只确认文件从 iDetector 工作目录复制到 HDCBCT 活动目录并完成字节级校验。此操作
没有重新读取探测器 SDK validity，也没有做独立暗场复测、校正效果比较或硬件下载/上传。
使用新版前，需在软件中重新初始化/刷新模板状态并确认 Offset validity；随后在获批条件下
做独立暗场对比。未通过前应保留回滚副本，并可将备份复制回目标路径恢复原活动文件。
