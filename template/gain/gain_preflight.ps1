[CmdletBinding()]
param(
    [string]$ConfigPath = 'D:\HDCBCT\workdir\CBCTcalib.ini',
    [string]$OutputCsv
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $ConfigPath -PathType Leaf)) {
    throw "Gain configuration file not found: $ConfigPath"
}

function Read-IniSection {
    param(
        [string[]]$Lines,
        [string]$SectionName
    )

    $section = @{}
    $inside = $false
    foreach ($line in $Lines) {
        $trimmed = $line.Trim()
        if ([string]::IsNullOrWhiteSpace($trimmed) -or $trimmed.StartsWith(';') -or $trimmed.StartsWith('#')) {
            continue
        }
        if ($trimmed -match '^\[(.+)\]$') {
            $inside = $Matches[1].Trim() -ieq $SectionName
            continue
        }
        if ($inside -and $trimmed -match '^([^=]+)=(.*)$') {
            $section[$Matches[1].Trim()] = $Matches[2].Trim()
        }
    }
    return $section
}

function Read-PositiveInt {
    param(
        [hashtable]$Section,
        [string]$Key,
        [System.Collections.Generic.List[string]]$Errors
    )

    $value = 0
    if (-not $Section.ContainsKey($Key) -or -not [int]::TryParse($Section[$Key], [ref]$value) -or $value -le 0) {
        $Errors.Add("$Key must be a positive integer")
        return 0
    }
    return $value
}

$lines = Get-Content -LiteralPath $ConfigPath
$gain = Read-IniSection -Lines $lines -SectionName 'Gain'
$errors = [System.Collections.Generic.List[string]]::new()
$warnings = [System.Collections.Generic.List[string]]::new()

$number = Read-PositiveInt -Section $gain -Key 'Number' -Errors $errors
$rows = [System.Collections.Generic.List[object]]::new()
$previousDoseProxy = 0.0
$previousCurrent = 0
$voltageSet = [System.Collections.Generic.HashSet[int]]::new()

for ($i = 1; $i -le $number; $i++) {
    $v = Read-PositiveInt -Section $gain -Key "Voltage_$i" -Errors $errors
    $c = Read-PositiveInt -Section $gain -Key "Current_$i" -Errors $errors
    $t = Read-PositiveInt -Section $gain -Key "MainExpTime_$i" -Errors $errors
    $f = Read-PositiveInt -Section $gain -Key "FrameNumber_$i" -Errors $errors
    $doseProxy = [double]$c * [double]$t
    [void]$voltageSet.Add($v)

    if ($i -gt 1 -and $doseProxy -le $previousDoseProxy) {
        $warnings.Add("Point $i dose proxy ($doseProxy uA*ms) is not above point $($i - 1) ($previousDoseProxy uA*ms)")
    }
    if ($i -gt 1 -and $c -lt $previousCurrent) {
        $warnings.Add("Point $i tube current ($c uA) is below point $($i - 1) ($previousCurrent uA); verify this is intentional")
    }
    $doseTrend = if ($i -eq 1) { 'BASELINE' } elseif ($doseProxy -gt $previousDoseProxy) { 'INCREASING' } else { 'NON_MONOTONIC' }

    $rows.Add([pscustomobject]@{
        Point = $i
        Voltage_kV = $v
        Current_uA = $c
        Exposure_ms = $t
        Frames = $f
        DoseProxy_uA_ms = $doseProxy
        DoseProxyTrend = $doseTrend
        Status = if ($v -gt 0 -and $c -gt 0 -and $t -gt 0 -and $f -gt 0) { 'OK' } else { 'INVALID' }
    })
    $previousDoseProxy = $doseProxy
    $previousCurrent = $c
}

if ($voltageSet.Count -gt 1) {
    $warnings.Add("The plan uses multiple tube-voltage values: $($voltageSet -join ', '); confirm the approved calibration protocol")
}

if ($OutputCsv) {
    $parent = Split-Path -Parent $OutputCsv
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $rows | Export-Csv -LiteralPath $OutputCsv -Encoding UTF8
}

[pscustomobject]@{
    ConfigPath = (Resolve-Path -LiteralPath $ConfigPath).Path
    PointCount = $number
    ValidPoints = @($rows | Where-Object Status -eq 'OK').Count
    VoltageValues_kV = ($voltageSet -join ', ')
    TotalFramesPlanned = [int](($rows | Measure-Object -Property Frames -Sum).Sum)
    FirstDoseProxy_uA_ms = if ($rows.Count) { $rows[0].DoseProxy_uA_ms } else { 0 }
    LastDoseProxy_uA_ms = if ($rows.Count) { $rows[$rows.Count - 1].DoseProxy_uA_ms } else { 0 }
    Errors = ($errors -join '; ')
    Warnings = ($warnings -join '; ')
    OutputCsv = if ($OutputCsv) { (Resolve-Path -LiteralPath $OutputCsv).Path } else { '' }
}

if ($errors.Count -gt 0) {
    exit 2
}
