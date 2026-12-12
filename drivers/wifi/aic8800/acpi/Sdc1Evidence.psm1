function Get-Sdc1HardwareIds {
    param([string]$HostHid)
    if ($HostHid -notmatch '^(?:[A-Z]{3}[0-9A-F]{4}|[A-Z0-9]{4}[0-9A-F]{4})$') { return }
    $vendorLength = $HostHid.Length - 4
    'ACPI\' + $HostHid
    'ACPI\VEN_' + $HostHid.Substring(0, $vendorLength) + '&DEV_' + $HostHid.Substring($vendorLength)
}

function Test-Sdc1InstanceId {
    param([string]$InstanceId, [string[]]$HostHardwareIds)
    $parts = $InstanceId -split '\\'
    if ($parts.Count -ne 3 -or -not $parts[2]) { return $false }
    $deviceId = $parts[0] + '\' + $parts[1]
    if ($HostHardwareIds -contains $deviceId) { return $true }
    if ($deviceId -match '^(ACPI\\VEN_[A-Z0-9]{3,4}&DEV_[0-9A-F]{4})(?:&SUBSYS_[A-Z0-9]{7,8})?(?:&REV_[0-9A-F]{4})?$') {
        return ($HostHardwareIds -contains $Matches[1])
    }
    return $false
}

function Get-Sdc1Stage {
    param([object[]]$Nodes, [string]$HostHid, [string]$ExpectedService)

    if (-not $HostHid) { return 'BASELINE_ONLY' }
    $hostHardwareIds = @(Get-Sdc1HardwareIds $HostHid)
    $hosts = @($Nodes | Where-Object { Test-Sdc1InstanceId $_.InstanceId $hostHardwareIds })
    if ($hosts.Count -eq 0) { return 'HOST_NOT_ENUMERATED' }
    if ($hosts.Count -ne 1) { return 'HOST_AMBIGUOUS' }
    $sdc = $hosts[0]
    if (-not $sdc.HardwareIds) { return 'HOST_HARDWARE_ID_UNAVAILABLE' }
    if (-not @($sdc.HardwareIds | Where-Object { $hostHardwareIds -contains $_ }).Count) {
        return 'HOST_HARDWARE_ID_MISMATCH'
    }
    if ($null -eq $sdc.DevNodeStatus -or $null -eq $sdc.ProblemCode) { return 'HOST_STATUS_UNAVAILABLE' }
    if ([uint32]$sdc.ProblemCode -eq 28 -and -not $sdc.Service) { return 'HOST_DRIVER_NOT_INSTALLED' }
    if (([uint32]$sdc.DevNodeStatus -band 8) -eq 0 -or [uint32]$sdc.ProblemCode -ne 0) { return 'HOST_NOT_STARTED' }
    if (-not $ExpectedService -or -not $sdc.Service) { return 'HOST_SERVICE_UNVERIFIED' }
    if ($sdc.Service -ne $ExpectedService) { return 'HOST_SERVICE_MISMATCH' }

    $index = @{}
    foreach ($node in $Nodes) {
        if ($index.ContainsKey($node.InstanceId)) { return 'PNP_SNAPSHOT_INCONSISTENT' }
        $index[$node.InstanceId] = $node
    }
    $matched = @(0, 0)
    $unknown = $false
    foreach ($node in $Nodes) {
        if ($node.InstanceId -notmatch '^SD\\VID_C8A1&PID_(0082|0182)(?:&[^\\]+)?\\') { continue }
        $product = $Matches[1]
        $id = 'SD\VID_C8A1&PID_' + $product
        $seen = @{}
        $parent = $node.Parent
        while ($parent -and $parent -ne 'HTREE\ROOT\0' -and
               $index.ContainsKey($parent) -and -not $seen.ContainsKey($parent)) {
            if ($parent -eq $sdc.InstanceId) {
                if (@($node.HardwareIds).Count -ne 1 -or $node.HardwareIds -notcontains $id) { $unknown = $true }
                elseif ($product -eq '0082') { $matched[0]++ } else { $matched[1]++ }
                break
            }
            $seen[$parent] = $true
            $parent = $index[$parent].Parent
        }
        if ($parent -ne $sdc.InstanceId -and $parent -ne 'HTREE\ROOT\0') { $unknown = $true }
    }
    if ($matched[0] -gt 1 -or $matched[1] -gt 1) { return 'SDIO_FUNCTIONS_AMBIGUOUS' }
    if ($unknown) { return 'SDIO_TOPOLOGY_UNVERIFIED' }
    if ($matched[0] -eq 1 -and $matched[1] -eq 1) { return 'SDIO_FUNCTIONS_ENUMERATED' }
    if ($matched[0] -eq 1) { return 'SDIO_FUNCTION_2_NOT_FOUND' }
    if ($matched[1] -eq 1) { return 'SDIO_FUNCTION_1_NOT_FOUND' }
    return 'SDIO_FUNCTIONS_NOT_FOUND'
}

function Read-Sdc1AcpiBytes {
    param([switch]$List)
    if (-not ('Sdc1.Firmware' -as [type])) {
        Add-Type -ErrorAction Stop -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
namespace Sdc1 {
    public static class Firmware {
        [DllImport("kernel32.dll", ExactSpelling=true, SetLastError=true)]
        static extern uint EnumSystemFirmwareTables(uint provider, [Out] byte[] data, uint size);
        [DllImport("kernel32.dll", ExactSpelling=true, SetLastError=true)]
        static extern uint GetSystemFirmwareTable(uint provider, uint id, [Out] byte[] data, uint size);
        public static uint Read(bool list, byte[] data) {
            const uint Acpi = 0x41435049, Dsdt = 0x54445344; // provider 'ACPI', little-endian table ID
            uint size = data == null ? 0 : (uint)data.Length;
            uint n = list ? EnumSystemFirmwareTables(Acpi, data, size) : GetSystemFirmwareTable(Acpi, Dsdt, data, size);
            if (n == 0) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return n;
        }
    }
}
"@
    }
    $size = [Sdc1.Firmware]::Read($List.IsPresent, $null)
    if (($List -and ($size -gt 64KB -or ($size % 4))) -or $size -gt 4MB) { throw 'Unexpected ACPI size' }
    $bytes = [byte[]]::new($size)
    if ([Sdc1.Firmware]::Read($List.IsPresent, $bytes) -ne $size) { throw 'ACPI size changed' }
    return ,$bytes
}

function Get-Sdc1AcpiEvidence {
    param([string]$ExpectedDsdtSha256)
    $ErrorActionPreference = 'Stop'
    $info = [ordered]@{
        Result = 'UNAVAILABLE'; DsdtCount = $null; SsdtCount = $null
        ExpectedDsdtSha256 = $ExpectedDsdtSha256; DsdtSha256 = $null
        OemId = $null; OemTableId = $null; OemRevision = $null; Length = $null
    }
    try {
        $ids = Read-Sdc1AcpiBytes -List
        $info.DsdtCount = $info.SsdtCount = 0
        for ($i = 0; $i -lt $ids.Length; $i += 4) {
            switch -CaseSensitive ([Text.Encoding]::ASCII.GetString($ids, $i, 4)) {
                'DSDT' { $info.DsdtCount++ }
                'SSDT' { $info.SsdtCount++ }
            }
        }
        # The firmware provider can return the DSDT even when its enumeration
        # omits it. Keep that count separate; never select among duplicates.
        if ($info.DsdtCount -gt 1) { $info.Result = 'AMBIGUOUS'; return $info }
        $data = Read-Sdc1AcpiBytes
        if ($data.Length -lt 36 -or [Text.Encoding]::ASCII.GetString($data, 0, 4) -cne 'DSDT' -or
            [BitConverter]::ToUInt32($data, 4) -ne $data.Length) {
            $info.Result = 'INVALID_HEADER'; return $info
        }
        $sum = 0
        foreach ($b in $data) { $sum = ($sum + $b) -band 255 }
        if ($sum) { $info.Result = 'INVALID_CHECKSUM'; return $info }
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $digest = [BitConverter]::ToString($sha.ComputeHash($data)).Replace('-', '') }
        finally { $sha.Dispose() }
        $info.Length = $data.Length
        $info.OemId = [Text.Encoding]::ASCII.GetString($data, 10, 6).TrimEnd([char[]]@(0, 32))
        $info.OemTableId = [Text.Encoding]::ASCII.GetString($data, 16, 8).TrimEnd([char[]]@(0, 32))
        $info.OemRevision = [BitConverter]::ToUInt32($data, 24)
        $info.DsdtSha256 = $digest
        $info.Result = if (-not $ExpectedDsdtSha256) { 'CAPTURED' }
                       elseif ($ExpectedDsdtSha256 -eq $digest) { 'MATCH' }
                       else { 'MISMATCH' }
    } catch {
        # Optional evidence must never suppress a usable PnP snapshot.
        $info.Result = 'UNAVAILABLE'
        $info['ErrorType'] = $_.Exception.GetBaseException().GetType().Name
        if ($_.Exception.GetBaseException() -is [ComponentModel.Win32Exception]) {
            $info['Win32Error'] = $_.Exception.GetBaseException().NativeErrorCode
        }
    }
    return $info
}

Export-ModuleMember -Function Get-Sdc1Stage, Get-Sdc1HardwareIds, Test-Sdc1InstanceId, Get-Sdc1AcpiEvidence
