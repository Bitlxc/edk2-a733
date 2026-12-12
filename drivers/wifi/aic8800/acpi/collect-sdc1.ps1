[CmdletBinding()]
param(
    [ValidatePattern('^(?:[A-Z]{3}[0-9A-F]{4}|[A-Z0-9]{4}[0-9A-F]{4})$')]
    [string]$HostHid,
    [ValidatePattern('^[A-Za-z0-9_.-]+$')]
    [string]$ExpectedService,
    [string]$OutputDirectory = (Join-Path $env:TEMP 'a733-sdc1-evidence'),
    [ValidatePattern('^[A-Fa-f0-9]{64}\z')]
    [string]$ExpectedDsdtSha256
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'Sdc1Evidence.psm1')
Import-Module PnpDevice
$keys = [ordered]@{
    HardwareIds   = 'DEVPKEY_Device_HardwareIds'
    Parent        = 'DEVPKEY_Device_Parent'
    Service       = 'DEVPKEY_Device_Service'
    ProblemCode   = 'DEVPKEY_Device_ProblemCode'
    DevNodeStatus = 'DEVPKEY_Device_DevNodeStatus'
}

$devices = @{}
foreach ($device in Get-PnpDevice -PresentOnly) { $devices[$device.InstanceId] = $device }
$records = @{}

function Read-Node([string]$InstanceId) {
    $record = [ordered]@{ InstanceId = $InstanceId; Class = $devices[$InstanceId].Class }
    $missing = @()
    foreach ($key in $keys.Keys) {
        try {
            $property = Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName $keys[$key]
            $record[$key] = $property.Data
        } catch {
            $record[$key] = $null
            $missing += $key
        }
    }
    $record['Unavailable'] = $missing
    return [pscustomobject]$record
}

function Read-HostResources([string]$InstanceId) {
    $result = [ordered]@{ InstanceId = $InstanceId; ExitCode = $null; Output = @() }
    $tool = Join-Path ([Environment]::SystemDirectory) 'pnputil.exe'
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        $result.Output = @('System PnPUtil not available.')
        return $result
    }

    # Preserve native diagnostics without letting a failed optional query
    # prevent the PnP snapshot from being written (including in PS 5.1).
    $ErrorActionPreference = 'Continue'
    $PSNativeCommandUseErrorActionPreference = $false
    try {
        $raw = @(& $tool /enum-devices /instanceid $InstanceId /resources 2>&1)
        $result.ExitCode = $LASTEXITCODE
        $result.Output = @($raw | ForEach-Object { $_.ToString() })
    } catch {
        $result.Output = @($_.ToString())
    }
    return $result
}

$hostHardwareIds = @(Get-Sdc1HardwareIds $HostHid)
$seeds = @($devices.Keys | Where-Object {
    $_ -match '^SD\\' -or $devices[$_].Class -eq 'SDHost' -or
        (Test-Sdc1InstanceId $_ $hostHardwareIds)
})
foreach ($seed in $seeds) {
    $id = $seed
    while ($id -and $id -ne 'HTREE\ROOT\0' -and $devices.ContainsKey($id) -and -not $records.ContainsKey($id)) {
        $records[$id] = Read-Node $id
        $id = $records[$id].Parent
    }
}

$nodes = @($records.Values | Sort-Object InstanceId)
$stage = Get-Sdc1Stage -Nodes $nodes -HostHid $HostHid -ExpectedService $ExpectedService
$hostResources = $null
if ($HostHid) {
    $hostCandidates = @($nodes | Where-Object { Test-Sdc1InstanceId $_.InstanceId $hostHardwareIds })
    if ($hostCandidates.Count -eq 1) { $hostResources = Read-HostResources $hostCandidates[0].InstanceId }
}
$acpi = Get-Sdc1AcpiEvidence -ExpectedDsdtSha256 $ExpectedDsdtSha256
$report = [ordered]@{
    CapturedAt = [DateTimeOffset]::Now.ToString('o')
    WindowsVersion = [Environment]::OSVersion.Version.ToString()
    ExpectedHostHid = $HostHid
    ExpectedHostService = $ExpectedService
    Result = $stage
    Acpi = $acpi
    HostCandidateResources = $hostResources
    Nodes = $nodes
}
$null = New-Item -Path $OutputDirectory -ItemType Directory -Force
$file = Join-Path $OutputDirectory ('sdc1-' + [Guid]::NewGuid().ToString('N') + '.json')
[IO.File]::WriteAllText($file, ($report | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
Write-Output "SDC1_RESULT=$stage"
Write-Output "SDC1_DSDT=$($acpi.Result)"
Write-Output "SDC1_EVIDENCE=$file"
