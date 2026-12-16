[CmdletBinding()]
param(
    [ValidateSet('Inspect', 'Edit')]
    [string]$Action = 'Inspect',

    [Parameter(Mandatory = $true)]
    [string[]]$InputDft,

    [string]$OutputDft,
    [string[]]$Point = @(),
    [string[]]$DeletePoint = @(),
    [int[]]$HorizontalLine = @(),
    [int[]]$DeleteHorizontalLine = @(),
    [int[]]$VerticalLine = @(),
    [int[]]$DeleteVerticalLine = @(),
    [ValidateRange(0, 64)]
    [int]$TopRows = 0,
    [ValidateRange(0, 64)]
    [int]$BottomRows = 0,
    [ValidateRange(0, 64)]
    [int]$LeftCols = 0,
    [ValidateRange(0, 64)]
    [int]$RightCols = 0,
    [int]$ExpectedWidth = 2340,
    [int]$ExpectedHeight = 2952,
    [switch]$Apply,
    [switch]$ClearAll,
    # Remove pixels marked on any horizontal/vertical line, then clear line maps.
    [switch]$ClearLines,
    [switch]$Force
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$sdkDir = 'D:\HDCBCT\doc\Tools\iDetector\x64'
$fpdSysDll = Join-Path $sdkDir 'FpdSys_MAM.dll'
if (-not (Test-Path -LiteralPath $fpdSysDll)) {
    throw "FpdSys_MAM.dll not found: $fpdSysDll"
}

$nativeSource = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public sealed class DftSummary {
    public string Path { get; set; }
    public int ReturnCode { get; set; }
    public int Width { get; set; }
    public int Height { get; set; }
    public int PointCount { get; set; }
    public int RowCount { get; set; }
    public int ColCount { get; set; }
    public int Col2Count { get; set; }
}

public static class DftNative {
    [DllImport("D:\\HDCBCT\\doc\\Tools\\iDetector\\x64\\FpdSys_MAM.dll", CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
    private static extern int OpenDefectTemplateFile(
        string path, out IntPtr handler, out ushort width, out ushort height,
        out IntPtr points, out IntPtr rows, out IntPtr cols, out IntPtr cols2);

    [DllImport("D:\\HDCBCT\\doc\\Tools\\iDetector\\x64\\FpdSys_MAM.dll", CallingConvention = CallingConvention.Cdecl)]
    private static extern int SaveDefectTemplateFile(IntPtr handler);

    [DllImport("D:\\HDCBCT\\doc\\Tools\\iDetector\\x64\\FpdSys_MAM.dll", CallingConvention = CallingConvention.Cdecl)]
    private static extern int CloseDefectTemplateFile(IntPtr handler);

    private static DftSummary Summary(string path, int ret, ushort width, ushort height,
        IntPtr points, IntPtr rows, IntPtr cols, IntPtr cols2) {
        var result = new DftSummary { Path = path, ReturnCode = ret, Width = width, Height = height };
        if (ret != 0) return result;
        byte[] pointMap = new byte[width * height];
        byte[] rowMap = new byte[height];
        byte[] colMap = new byte[width];
        byte[] col2Map = cols2 == IntPtr.Zero ? null : new byte[width];
        if (points != IntPtr.Zero) Marshal.Copy(points, pointMap, 0, pointMap.Length);
        if (rows != IntPtr.Zero) Marshal.Copy(rows, rowMap, 0, rowMap.Length);
        if (cols != IntPtr.Zero) Marshal.Copy(cols, colMap, 0, colMap.Length);
        if (col2Map != null) Marshal.Copy(cols2, col2Map, 0, col2Map.Length);
        foreach (byte value in pointMap) if (value != 0) result.PointCount++;
        foreach (byte value in rowMap) if (value != 0) result.RowCount++;
        foreach (byte value in colMap) if (value != 0) result.ColCount++;
        if (col2Map != null) foreach (byte value in col2Map) if (value != 0) result.Col2Count++;
        return result;
    }

    public static DftSummary Inspect(string path) {
        IntPtr handler, points, rows, cols, cols2;
        ushort width, height;
        int ret = OpenDefectTemplateFile(path, out handler, out width, out height,
            out points, out rows, out cols, out cols2);
        if (ret != 0) return Summary(path, ret, width, height, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        try { return Summary(path, ret, width, height, points, rows, cols, cols2); }
        finally { CloseDefectTemplateFile(handler); }
    }

    public static DftSummary RemoveLineDefects(string path) {
        IntPtr handler, points, rows, cols, cols2;
        ushort width, height;
        int ret = OpenDefectTemplateFile(path, out handler, out width, out height,
            out points, out rows, out cols, out cols2);
        if (ret != 0) return Summary(path, ret, width, height, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        try {
            if (points == IntPtr.Zero || rows == IntPtr.Zero || cols == IntPtr.Zero)
                throw new InvalidOperationException("DFT file did not return the expected row/column maps.");
            bool[] defectiveRows = new bool[height];
            bool[] defectiveColumns = new bool[width];
            for (int y = 0; y < height; y++) defectiveRows[y] = Marshal.ReadByte(rows, y) != 0;
            for (int x = 0; x < width; x++)
                defectiveColumns[x] = Marshal.ReadByte(cols, x) != 0 ||
                    (cols2 != IntPtr.Zero && Marshal.ReadByte(cols2, x) != 0);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    if (defectiveRows[y] || defectiveColumns[x])
                        Marshal.WriteByte(points, y * width + x, 0);
                }
            }
            for (int i = 0; i < height; i++) Marshal.WriteByte(rows, i, 0);
            for (int i = 0; i < width; i++) Marshal.WriteByte(cols, i, 0);
            if (cols2 != IntPtr.Zero) for (int i = 0; i < width; i++) Marshal.WriteByte(cols2, i, 0);
            int saveRet = SaveDefectTemplateFile(handler);
            if (saveRet != 0) throw new InvalidOperationException("SaveDefectTemplateFile returned " + saveRet);
            return Summary(path, 0, width, height, points, rows, cols, cols2);
        }
        finally { CloseDefectTemplateFile(handler); }
    }

    private static int ParseCoordinate(string text, string label, int maximum) {
        if (text == null) throw new ArgumentException(label + " is null");
        int value;
        if (!Int32.TryParse(text.Trim(), out value) || value < 0 || value >= maximum)
            throw new ArgumentException(label + " must be an integer in [0," + (maximum - 1) + "]: " + text);
        return value;
    }

    private static void SetPoint(IntPtr map, ushort width, ushort height, string text, byte value) {
        string[] parts = text.Split(new char[] { ',', ':', ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length != 2) throw new ArgumentException("Point must be x,y: " + text);
        int x = ParseCoordinate(parts[0], "Point x", width);
        int y = ParseCoordinate(parts[1], "Point y", height);
        Marshal.WriteByte(map, y * width + x, value);
    }

    private static void SetLine(IntPtr map, ushort limit, int coordinate, byte value, string label) {
        if (map == IntPtr.Zero) throw new InvalidOperationException(label + " map is unavailable in this DFT file");
        if (coordinate < 0 || coordinate >= limit) throw new ArgumentException(label + " is out of bounds: " + coordinate);
        Marshal.WriteByte(map, coordinate, value);
    }

    public static DftSummary Edit(string path, string[] pointsToAdd, string[] pointsToDelete,
        int[] rowsToAdd, int[] rowsToDelete, int[] colsToAdd, int[] colsToDelete,
        int topRows, int bottomRows, int leftCols, int rightCols, bool clearAll) {
        IntPtr handler, points, rows, cols, cols2;
        ushort width, height;
        int ret = OpenDefectTemplateFile(path, out handler, out width, out height,
            out points, out rows, out cols, out cols2);
        if (ret != 0) return Summary(path, ret, width, height, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        try {
            if (points == IntPtr.Zero || rows == IntPtr.Zero || cols == IntPtr.Zero)
                throw new InvalidOperationException("DFT file did not return the expected point/row/column maps.");
            if (clearAll) {
                for (int i = 0; i < width * height; i++) Marshal.WriteByte(points, i, 0);
                for (int i = 0; i < height; i++) Marshal.WriteByte(rows, i, 0);
                for (int i = 0; i < width; i++) Marshal.WriteByte(cols, i, 0);
                if (cols2 != IntPtr.Zero) for (int i = 0; i < width; i++) Marshal.WriteByte(cols2, i, 0);
            }
            foreach (string item in pointsToAdd ?? new string[0]) SetPoint(points, width, height, item, 1);
            foreach (string item in pointsToDelete ?? new string[0]) SetPoint(points, width, height, item, 0);
            foreach (int y in rowsToAdd ?? new int[0]) SetLine(rows, height, y, 1, "HorizontalLine");
            foreach (int y in rowsToDelete ?? new int[0]) SetLine(rows, height, y, 0, "DeleteHorizontalLine");
            foreach (int x in colsToAdd ?? new int[0]) SetLine(cols, width, x, 1, "VerticalLine");
            foreach (int x in colsToDelete ?? new int[0]) SetLine(cols, width, x, 0, "DeleteVerticalLine");
            for (int y = 0; y < topRows; y++) SetLine(rows, height, y, 1, "TopRows");
            for (int y = height - bottomRows; y < height; y++) if (y >= 0) SetLine(rows, height, y, 1, "BottomRows");
            for (int x = 0; x < leftCols; x++) SetLine(cols, width, x, 1, "LeftCols");
            for (int x = width - rightCols; x < width; x++) if (x >= 0) SetLine(cols, width, x, 1, "RightCols");
            int saveRet = SaveDefectTemplateFile(handler);
            if (saveRet != 0) throw new InvalidOperationException("SaveDefectTemplateFile returned " + saveRet);
            return Summary(path, 0, width, height, points, rows, cols, cols2);
        }
        finally { CloseDefectTemplateFile(handler); }
    }
}
'@

if (-not ('DftNative' -as [type])) {
    Add-Type -TypeDefinition $nativeSource -Language CSharp
}

function Show-Summary {
    param([DftSummary]$Summary)
    [PSCustomObject]@{
        Path = $Summary.Path
        Result = $Summary.ReturnCode
        Dimensions = "$($Summary.Width)x$($Summary.Height)"
        Expected = "${ExpectedWidth}x${ExpectedHeight}"
        SizeMatch = ($Summary.Width -eq $ExpectedWidth -and $Summary.Height -eq $ExpectedHeight)
        DefectPoints = $Summary.PointCount
        HorizontalLines = $Summary.RowCount
        VerticalLines = $Summary.ColCount
        SecondColumnMap = $Summary.Col2Count
    }
}

if ($Action -eq 'Inspect') {
    foreach ($path in $InputDft) {
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "DFT file not found: $path" }
        Show-Summary ([DftNative]::Inspect((Resolve-Path -LiteralPath $path).Path))
    }
    return
}

if ($InputDft.Count -ne 1) { throw 'Edit requires exactly one -InputDft file.' }
if (-not $OutputDft) { throw 'Edit requires a separate -OutputDft path.' }
if (-not $Apply) { throw 'Edit is write-protected by default. Add -Apply after checking the planned coordinates.' }

$sourcePath = (Resolve-Path -LiteralPath $InputDft[0]).Path
$outputFull = [IO.Path]::GetFullPath($OutputDft)
if ([StringComparer]::OrdinalIgnoreCase.Equals($sourcePath, $outputFull)) {
    throw 'OutputDft must be different from InputDft; the source file is never overwritten.'
}
if ((Test-Path -LiteralPath $outputFull) -and -not $Force) {
    throw "Output already exists. Choose a new candidate path or add -Force: $outputFull"
}
$parent = Split-Path -Parent $outputFull
if ($parent -and -not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent | Out-Null }
Copy-Item -LiteralPath $sourcePath -Destination $outputFull -Force

$summary = [DftNative]::Inspect($outputFull)
if ($summary.ReturnCode -ne 0) { throw "Cannot open copied DFT; return code $($summary.ReturnCode)" }
if ($summary.Width -ne $ExpectedWidth -or $summary.Height -ne $ExpectedHeight) {
    throw "Dimension mismatch: $($summary.Width)x$($summary.Height); expected ${ExpectedWidth}x${ExpectedHeight}."
}

if ($ClearLines) {
    Write-Verbose "Clearing all DFT line marks and their associated point marks before applying requested edits."
    $clearedLines = [DftNative]::RemoveLineDefects($outputFull)
    Write-Verbose "After removing line defects and line-associated point marks: points=$($clearedLines.PointCount), horizontal=$($clearedLines.RowCount), vertical=$($clearedLines.ColCount), second-column=$($clearedLines.Col2Count)"
    if ($clearedLines.ReturnCode -ne 0) { throw "Cannot clear DFT line maps; return code $($clearedLines.ReturnCode)" }
}

$edited = [DftNative]::Edit($outputFull, $Point, $DeletePoint, $HorizontalLine, $DeleteHorizontalLine,
    $VerticalLine, $DeleteVerticalLine, $TopRows, $BottomRows, $LeftCols, $RightCols,
    [bool]$ClearAll)
if ($edited.ReturnCode -ne 0) { throw "DFT edit failed; return code $($edited.ReturnCode)" }
Show-Summary $edited
Write-Output "Candidate saved: $outputFull"
if ($ClearLines) { Write-Output 'Line maps and points on flagged rows/columns were removed; unrelated point marks were retained.' }
