[CmdletBinding()]
param([string]$PlatformAml)

$ErrorActionPreference = 'Stop'
if (-not $PlatformAml) { $PlatformAml = Join-Path $PSScriptRoot '..\..\..\..\build\a733-sdio-acpi\Platform.aml' }
$module = Import-Module (Join-Path $PSScriptRoot 'Sdc1Evidence.psm1') -Force -PassThru
$file = Get-Item -LiteralPath $PlatformAml
$hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash

# Inject responses only in this test process. Never read or change host tables.
& $module {
    param([byte[]]$table, [string]$hash)
    $state = @{ Calls = 0; Tests = 0; List = 'SSDTSSDT'; Table = $table }
    function Read-Sdc1AcpiBytes {
        param([switch]$List)
        if ($List) { return ,([Text.Encoding]::ASCII.GetBytes($state.List)) }
        $state.Calls++
        if ($null -eq $state.Table) { throw [ComponentModel.Win32Exception]::new(1168) }
        return ,$state.Table
    }

    function Check([string]$expected, [string]$reference = '') {
        $state.Calls = 0
        $info = Get-Sdc1AcpiEvidence -ExpectedDsdtSha256 $reference
        if ($info.Result -ne $expected) { throw "Expected $expected, got $($info | ConvertTo-Json -Compress)" }
        if ($state.Calls -ne [int]($expected -ne 'AMBIGUOUS')) { throw 'Unexpected DSDT read count' }
        if ($expected -in 'MATCH','MISMATCH','CAPTURED') {
            if ($info.DsdtSha256 -cne $hash -or $info.Length -ne $table.Length -or
                $info.OemId -cne 'OPI4PR' -or $info.OemTableId -cne 'A733DSDT' -or $info.OemRevision -ne 1) {
                throw 'Unexpected DSDT fingerprint or OEM fields'
            }
        } elseif ($info.DsdtSha256 -or $info.OemTableId) { throw 'Rejected DSDT still supplied evidence' }
        $state.Tests++
        return $info
    }

    $direct = Check 'CAPTURED'
    if ($direct.DsdtCount -ne 0 -or $direct.SsdtCount -ne 2) { throw 'Wrong unlisted DSDT counts' }
    $null = Check 'MATCH' $hash.ToLowerInvariant()
    $state.List = 'FACPDSDTSSDT'
    $listed = Check 'MATCH' $hash
    if ($listed.DsdtCount -ne 1 -or $listed.SsdtCount -ne 1) { throw 'Wrong listed DSDT counts' }
    $null = Check 'MISMATCH' ('0' * 64)
    $state.List = 'DSDTDSDT'
    $null = Check 'AMBIGUOUS' $hash
    $state.List = 'DSDT'
    $state.Table = [byte[]]::new(35)
    $null = Check 'INVALID_HEADER' $hash
    foreach ($index in 0, 4, 9) {
        $state.Table = $table.Clone()
        $state.Table[$index] = $state.Table[$index] -bxor 1
        if ($index -eq 9) { $null = Check 'INVALID_CHECKSUM' $hash }
        else { $null = Check 'INVALID_HEADER' $hash }
    }
    $state.List = 'FACPSSDT'
    $state.Table = $null
    $missing = Check 'UNAVAILABLE' $hash
    if ($missing.Win32Error -ne 1168 -or $missing.DsdtCount -ne 0) { throw 'Read failure lost diagnostic' }
    Write-Output "SDC1 DSDT: $($state.Tests) fingerprint checks passed, $($table.Length) bytes, SHA256=$hash"
} ([IO.File]::ReadAllBytes($file.FullName)) $hash
