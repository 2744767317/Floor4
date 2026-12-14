# 清空版 Defect 候选模板记录

生成日期：2026-12-11  
目标：`Filter1Mode4 / 2×2 / 2340×2952`

## 输入与输出

输入：

```text
D:\HDCBCT\template\defect\defect_candidate_2340x2952_20261211.dft
```

输出：

```text
D:\HDCBCT\template\defect\defect_candidate_2340x2952_cleared_20261211.dft
```

处理方式：通过官方 `FpdSys_MAM.dll` 打开 DFT，清零点图、水平行图、垂直列图和双读出第二列图，然后通过官方 `SaveDefectTemplateFile` 保存为新文件。输入文件没有覆盖。

## 官方接口复核结果

```text
Result = 0
Width = 2340
Height = 2952
Defect points = 0
Horizontal lines = 0
Vertical lines = 0
Second column map = 0
```

输出大小：6,916,400 字节  
输出 SHA-256：`0EA2B7D596476363CE1CC223EC726E4D83608C1481271320EF9157A9C2419A3D`

## iDetector 预览复核

已在官方 iDetector 的 Local File 页面加载该清空版文件。预览区域为全黑，未再看到原候选文件中的竖白线和白点；左侧显示 `Width=2340`、`Height=2952`。

## 重要边界

该文件是“清空版”候选，不是重新识别后的完整缺陷模板。它的缺陷图全为 0，等价于暂时不标记任何坏点/坏线。因此：

1. 它可以用于确认白线/白点确实来自 DFT 缺陷标记；
2. 它不能直接证明探测器没有坏点或坏线；
3. 在正式部署前，仍需用独立平场/暗场检查图像质量，并由负责人决定是保留清空版，还是从校准曝光重新生成合理的 Defect 模板；
4. 本次没有执行 `Download to FPD`，没有修改探测器内部模板。
