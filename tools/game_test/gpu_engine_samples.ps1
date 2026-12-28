param(
    [Parameter(Mandatory)][int] $GameProcessId,
    [Parameter(Mandatory)][string] $OutputPath
)

$ErrorActionPreference = 'Stop'
$filter = "Name LIKE 'pid_${GameProcessId}_%engtype_3D'"
while (Get-Process -Id $GameProcessId -ErrorAction SilentlyContinue) {
    $engines = @{}
    foreach ($counter in Get-CimInstance -ClassName Win32_PerfRawData_GPUPerformanceCounters_GPUEngine -Filter $filter) {
        $engines[$counter.Name] = [UInt64]$counter.RunningTime
    }
    if ($engines.Count) {
        $sample = @{
            qpc_ms = [Diagnostics.Stopwatch]::GetTimestamp() * 1000.0 / [Diagnostics.Stopwatch]::Frequency
            engines = $engines
        }
        Add-Content -LiteralPath $OutputPath -Encoding utf8 -Value ($sample | ConvertTo-Json -Compress)
    }
    Start-Sleep -Milliseconds 1000
}
