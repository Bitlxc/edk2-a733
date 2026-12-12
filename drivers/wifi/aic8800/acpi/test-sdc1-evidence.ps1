$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'Sdc1Evidence.psm1') -Force

function Node($Id, $Parent, $HardwareIds, $Status = 8, $Problem = 0, $Service = $null) {
    [pscustomobject]@{
        InstanceId = $Id; Parent = $Parent; HardwareIds = $HardwareIds
        DevNodeStatus = $Status; ProblemCode = $Problem; Service = $Service
    }
}

function Check($Expected, $Nodes, $Hid = 'TSTF0001', $Service = 'TestSmhc') {
    $actual = Get-Sdc1Stage -Nodes $Nodes -HostHid $Hid -ExpectedService $Service
    if ($actual -ne $Expected) { throw "Expected $Expected, got $actual" }
}

# All identifiers except the expected SD card IDs are synthetic fixtures.
$root = Node 'HTREE\ROOT\0' $null $null
$hostNode = Node 'ACPI\TSTF0001\0' $root.InstanceId 'ACPI\TSTF0001' 8 0 'TestSmhc'
$otherHost = Node 'ACPI\TSTF0002\0' $root.InstanceId 'ACPI\TSTF0002' 8 0 'OtherSmhc'
$bridge = Node 'SD\CARD\0' $hostNode.InstanceId 'SD\CARD'
$fn1 = Node 'SD\VID_C8A1&PID_0082\0' $bridge.InstanceId 'SD\VID_C8A1&PID_0082' 0 28
$fn2 = Node 'SD\VID_C8A1&PID_0182\0' $hostNode.InstanceId 'SD\VID_C8A1&PID_0182' 0 28
$unrelated = Node 'SD\VID_C8A1&PID_0182\1' $otherHost.InstanceId 'SD\VID_C8A1&PID_0182'
$duplicate = Node 'SD\VID_C8A1&PID_0082\1' $hostNode.InstanceId 'SD\VID_C8A1&PID_0082'

Check 'BASELINE_ONLY' @($root) '' ''
Check 'HOST_NOT_ENUMERATED' @($root, $otherHost, $unrelated)
Check 'HOST_AMBIGUOUS' @($root, $hostNode, (Node 'ACPI\TSTF0001\1' $root.InstanceId $null))
Check 'HOST_SERVICE_UNVERIFIED' @($root, $hostNode) 'TSTF0001' ''
Check 'HOST_SERVICE_MISMATCH' @($root, $hostNode) 'TSTF0001' 'OtherSmhc'
Check 'HOST_DRIVER_NOT_INSTALLED' @((Node $hostNode.InstanceId $root.InstanceId $hostNode.HardwareIds 0 28))
Check 'HOST_NOT_STARTED' @((Node $hostNode.InstanceId $root.InstanceId $hostNode.HardwareIds 8 10 'TestSmhc'))
Check 'HOST_STATUS_UNAVAILABLE' @((Node $hostNode.InstanceId $root.InstanceId $hostNode.HardwareIds $null 0 'TestSmhc'))
Check 'HOST_HARDWARE_ID_UNAVAILABLE' @((Node $hostNode.InstanceId $root.InstanceId $null 8 0 'TestSmhc'))
Check 'HOST_HARDWARE_ID_MISMATCH' @((Node $hostNode.InstanceId $root.InstanceId 'ACPI\TSTF0002' 8 0 'TestSmhc'))
Check 'HOST_HARDWARE_ID_MISMATCH' @((Node $hostNode.InstanceId $root.InstanceId 'ACPI\VEN_TSTF&DEV_00010' 8 0 'TestSmhc'))
Check 'SDIO_FUNCTIONS_NOT_FOUND' @($root, $hostNode)
Check 'SDIO_FUNCTION_1_NOT_FOUND' @($root, $hostNode, $fn2)
Check 'SDIO_FUNCTION_2_NOT_FOUND' @($root, $hostNode, $bridge, $fn1, $otherHost, $unrelated)
Check 'SDIO_FUNCTIONS_AMBIGUOUS' @($root, $hostNode, $bridge, $fn1, $fn2, $duplicate)
Check 'SDIO_FUNCTIONS_ENUMERATED' @($root, $hostNode, $bridge, $fn1, $fn2, $otherHost, $unrelated)
$hostNode.HardwareIds = @('ACPI\VEN_TSTF&DEV_0001&REV_0001', 'ACPI\VEN_TSTF&DEV_0001')
Check 'SDIO_FUNCTIONS_ENUMERATED' @($root, $hostNode, $bridge, $fn1, $fn2)
Check 'PNP_SNAPSHOT_INCONSISTENT' @($root, $hostNode, $bridge, $fn1, $fn2, $bridge)
$fn2.HardwareIds = @('SD\VID_C8A1&PID_0182', 'SD\VID_C8A1&PID_0082')
Check 'SDIO_TOPOLOGY_UNVERIFIED' @($root, $hostNode, $bridge, $fn1, $fn2)
$fn2.HardwareIds = 'SD\VID_C8A1&PID_0182'
Check 'SDIO_TOPOLOGY_UNVERIFIED' @($root, $hostNode, $fn1, $fn2)
$bridge.Parent = $bridge.InstanceId
Check 'SDIO_TOPOLOGY_UNVERIFIED' @($root, $hostNode, $bridge, $fn1, $fn2)
$fn2.HardwareIds = 'SD\VID_C8A1&PID_0182&FN_2'
Check 'SDIO_TOPOLOGY_UNVERIFIED' @($root, $hostNode, $fn2)

$expandedHost = Node 'acpi\ven_tstf&dev_0001&subsys_tstf0002&rev_0001\0' $root.InstanceId 'ACPI\VEN_TSTF&DEV_0001' 8 0 'TestSmhc'
$fn1.Parent = $expandedHost.InstanceId
$fn2.Parent = $expandedHost.InstanceId
$fn2.HardwareIds = 'SD\VID_C8A1&PID_0182'
Check 'SDIO_FUNCTIONS_ENUMERATED' @($root, $expandedHost, $fn1, $fn2)
Check 'HOST_AMBIGUOUS' @($root, $hostNode, $expandedHost)
Check 'HOST_NOT_ENUMERATED' @((Node 'ACPI\VEN_TSTF&DEV_00010\0' $root.InstanceId $expandedHost.HardwareIds 8 0 'TestSmhc'))
Check 'HOST_NOT_ENUMERATED' @((Node 'ACPI\VEN_TSTF&DEV_0001&UNKNOWN_0001\0' $root.InstanceId $expandedHost.HardwareIds 8 0 'TestSmhc'))
Check 'HOST_DRIVER_NOT_INSTALLED' @((Node 'ACPI\VEN_TSTF&DEV_0001\0' $root.InstanceId $expandedHost.HardwareIds 0 28))
$expandedHost.HardwareIds = 'ACPI\TSTF0002'
Check 'HOST_HARDWARE_ID_MISMATCH' @($root, $expandedHost, $fn1, $fn2)
Check 'HOST_DRIVER_NOT_INSTALLED' @((Node 'ACPI\VEN_TST&DEV_0001\0' $root.InstanceId 'ACPI\TST0001' 0 28)) 'TST0001'

Write-Output 'SDC1 evidence: 29 synthetic classification checks passed.'
