[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateRange(1, 2147483647)] [int] $ProcessId,
    [ValidateRange(1, 60)] [int] $Samples = 5,
    [ValidateRange(200, 10000)] [int] $IntervalMilliseconds = 500
)

$ErrorActionPreference = 'Stop'
for ($sample = 1; $sample -le $Samples; $sample++) {
    $processes = @(Get-CimInstance Win32_Process -Property Name,ProcessId,ParentProcessId)
    if (-not ($processes | Where-Object { $_.ProcessId -eq $ProcessId -and $_.Name -eq 'EasyMarkdown.exe' })) {
        throw "EasyMarkdown.exe ($ProcessId) is unavailable."
    }

    $owned = [System.Collections.Generic.HashSet[int]]::new()
    [void] $owned.Add($ProcessId)
    do {
        $previousCount = $owned.Count
        foreach ($process in $processes) {
            if ($owned.Contains($process.ParentProcessId)) {
                [void] $owned.Add($process.ProcessId)
            }
        }
    } while ($owned.Count -ne $previousCount)

    $counters = @(Get-CimInstance Win32_PerfFormattedData_PerfProc_Process -Property IDProcess,WorkingSetPrivate,PrivateBytes |
        Where-Object { $owned.Contains($_.IDProcess) })
    $measured = [System.Collections.Generic.HashSet[int]]::new()
    foreach ($counter in $counters) { [void] $measured.Add($counter.IDProcess) }
    if (-not $measured.Contains($ProcessId)) {
        throw "Memory counters for EasyMarkdown.exe ($ProcessId) are unavailable."
    }

    [pscustomobject]@{
        Sample = $sample
        ProcessCount = $counters.Count
        WebView2Processes = @($processes | Where-Object { $_.Name -eq 'msedgewebview2.exe' -and $measured.Contains($_.ProcessId) }).Count
        MissingCounters = $owned.Count - $measured.Count
        PrivateWorkingSetMiB = [math]::Round(($counters | Measure-Object -Property WorkingSetPrivate -Sum).Sum / 1MB, 2)
        PrivateCommitMiB = [math]::Round(($counters | Measure-Object -Property PrivateBytes -Sum).Sum / 1MB, 2)
    }

    if ($sample -lt $Samples) { Start-Sleep -Milliseconds $IntervalMilliseconds }
}
