param([string]$WdkVersion = '10.0.26100.0')
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
$output = Join-Path $repo 'build\aic-sdio-function-probe'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = (& $vswhere -latest -products '*' -property installationPath | Select-Object -First 1)
if (!$vs) { throw 'Visual Studio Build Tools not found.' }
$devcmd = Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
$kitRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
$wdk = Join-Path $kitRoot "Include\$WdkVersion"
$wdkLib = Join-Path $kitRoot "Lib\$WdkVersion\km\arm64"
$kmdfInclude = Join-Path $kitRoot 'Include\wdf\kmdf\1.33'
$kmdfLib = Join-Path $kitRoot 'Lib\wdf\kmdf\arm64\1.33'
$inf2cat = Join-Path $kitRoot "bin\$WdkVersion\x86\Inf2Cat.exe"
if (!(Test-Path -LiteralPath (Join-Path $wdk 'km\ntddsd.h'))) { throw "WDK ntddsd.h not found: $wdk" }
$includes = "/I`"$wdk\km`" /I`"$wdk\shared`""
$netIncludes = "$includes /I`"$kmdfInclude`" /I`"$wdk\km\netcx\kmdf\adapter\2.5`" /I`"$wdk\shared\netcx\shared\1.0`" /DNET_VERSION_MAJOR=2 /DNET_VERSION_MINOR=5"
$netRings = Join-Path $PSScriptRoot 'aic_netcx_rings.cpp'
$netRingsTest = Join-Path $PSScriptRoot 'test_netcx_rings.cpp'
$netRingsExe = Join-Path $output 'test_netcx_rings.exe'
$netRingsObject = Join-Path $output 'aic_netcx_rings-arm64.obj'
$netSdio = Join-Path $PSScriptRoot 'aic_netcx_sdio.cpp'
$netSdioTest = Join-Path $PSScriptRoot 'test_netcx_sdio.cpp'
$netSdioObject = Join-Path $output 'aic_netcx_sdio-arm64.obj'
$netRxQueue = Join-Path $PSScriptRoot 'aic_netcx_rx_queue.cpp'
$netRxQueueObject = Join-Path $output 'aic_netcx_rx_queue-arm64.obj'
$netTxQueue = Join-Path $PSScriptRoot 'aic_netcx_tx_queue.cpp'
$netTxQueueObject = Join-Path $output 'aic_netcx_tx_queue-arm64.obj'
$netDataPath = Join-Path $PSScriptRoot 'aic_netcx_data_path.cpp'
$netQueueService = Join-Path $PSScriptRoot 'aic_netcx_queue_service.cpp'
$netDataWorker = Join-Path $PSScriptRoot 'aic_netcx_data_worker.cpp'
$netDataLoopTest = Join-Path $PSScriptRoot 'test_netcx_data_loop.cpp'
$netDataLoopExe = Join-Path $output 'test_netcx_data_loop.exe'
$wifiStation = Join-Path $PSScriptRoot 'aic_wificx_station.cpp'
$wifiScanRequest = Join-Path $PSScriptRoot 'aic_wificx_scan_request.cpp'
$wifiScanD0 = Join-Path $PSScriptRoot 'aic_wificx_scan_d0.cpp'
$sdioBuffers = Join-Path $PSScriptRoot 'aic_sdio_buffers.cpp'
$sdioBuffersTest = Join-Path $PSScriptRoot 'test_sdio_buffers.cpp'
$sdioBuffersExe = Join-Path $output 'test_sdio_buffers.exe'
$wifiAssoc = Join-Path $PSScriptRoot 'aic_wificx_assoc.cpp'
$wifiAssocPublish = Join-Path $PSScriptRoot 'aic_wificx_assoc_publish.cpp'
$wifiAssocTest = Join-Path $PSScriptRoot 'test_wificx_assoc.cpp'
$wifiAssocExe = Join-Path $output 'test_wificx_assoc.exe'
$wifiCaps = Join-Path $PSScriptRoot 'aic_wificx_caps.cpp'
$wifiCapsPublish = Join-Path $PSScriptRoot 'aic_wificx_caps_publish.cpp'
$wifiCapsTest = Join-Path $PSScriptRoot 'test_wificx_caps.cpp'
$wifiCapsExe = Join-Path $output 'test_wificx_caps.exe'
$wifiGateTest = Join-Path $PSScriptRoot 'test_wificx_d0_gate.cpp'
$wifiGateExe = Join-Path $output 'test_wificx_d0_gate.exe'
$wifiD0Test = Join-Path $PSScriptRoot 'test_wificx_d0_sequence.cpp'
$wifiD0Exe = Join-Path $output 'test_wificx_d0_sequence.exe'
$wifiIncludes = "$netIncludes /I`"$wdk\km\wificx\1.0`""
$wifiLinkCheck = Join-Path $output 'aic_d80_wlan-entrycheck-arm64.sys'
$wifiDriver = Join-Path $PSScriptRoot 'aic_wlan_driver.cpp'
$wifiPlatform = Join-Path $PSScriptRoot 'aic_wlan_platform_unavailable.cpp'
$src = Join-Path $PSScriptRoot 'aic_sdio_probe.c'
$test = Join-Path $PSScriptRoot 'test_probe.c'
$bootDir = (Resolve-Path (Join-Path $PSScriptRoot '..\boot_protocol')).Path
$bootSource = Join-Path $bootDir 'aic_d80_boot.c'
$firmwareSource = Join-Path $bootDir 'aic_d80_firmware.c'
$bootTest = Join-Path $bootDir 'test_boot.c'
$bssSource = Join-Path $PSScriptRoot 'aic_wificx_bss.c'
$bssTest = Join-Path $PSScriptRoot 'test_wificx_bss.c'
$bssExe = Join-Path $output 'aic_wificx_bss_test.exe'
$bssObject = Join-Path $output 'aic_wificx_bss-arm64.obj'
$scanSource = Join-Path $PSScriptRoot 'aic_wificx_scan.c'
$scanObject = Join-Path $output 'aic_wificx_scan-arm64.obj'
$connectSource = Join-Path $PSScriptRoot 'aic_wificx_connect.c'
$connectObject = Join-Path $output 'aic_wificx_connect-arm64.obj'
$patchTableTest = Join-Path $bootDir 'test_patch_table.py'
$firmwareDir = (Resolve-Path (Join-Path $PSScriptRoot '..\firmware\u02')).Path
$embeddedU02 = Join-Path $output 'aic_u02_assets.generated.c'
$embeddedU02Object = Join-Path $output 'aic_u02_assets-arm64.obj'
$embeddedU02License = Join-Path $output 'LICENSE.aic'
$patchTable = Join-Path $firmwareDir 'fw_patch_table_8800d80_u02.bin'
$fmacImage = Join-Path $firmwareDir 'fmacfw_8800d80_u02.bin'
$adidImage = Join-Path $firmwareDir 'fw_adid_8800d80_u02.bin'
$btPatchImage = Join-Path $firmwareDir 'fw_patch_8800d80_u02.bin'
$bootExe = Join-Path $output 'aic_d80_boot_test.exe'
$bootObject = Join-Path $output 'aic_d80_boot-arm64.obj'
$firmwareObject = Join-Path $output 'aic_d80_firmware-arm64.obj'
$bootLib = Join-Path $output 'aic_d80_boot-arm64.lib'
$testExe = Join-Path $output 'aic_sdio_probe_test.exe'
$driverObject = Join-Path $output 'aic_sdio_probe-arm64.obj'
$driverLib = Join-Path $output 'aic_sdio_probe-arm64.lib'
$pnpSource = Join-Path $PSScriptRoot 'aic_sdio_driver.c'
$pnpObject = Join-Path $output 'aic_sdio_driver-arm64.obj'
$package = Join-Path $output 'package-arm64'
New-Item -ItemType Directory -Force -Path $package | Out-Null
$driverName = 'AicD80SdioProbe'
$pnpBinary = Join-Path $package "$driverName.sys"
$infSource = Join-Path $PSScriptRoot "$driverName.inf"
$inf = Join-Path $package "$driverName.inf"
$catalog = Join-Path $package "$driverName.cat"
Push-Location $output
try {
    & (Join-Path $firmwareDir 'verify.ps1') -OutputC $embeddedU02
    & python $patchTableTest $patchTable
    if ($LASTEXITCODE -ne 0) { throw 'U02 patch-table asset test failed.' }

    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $includes /Fe`"$sdioBuffersExe`" `"$sdioBuffers`" `"$sdioBuffersTest`" && `"$sdioBuffersExe`""
    if ($LASTEXITCODE -ne 0) { throw "SDIO buffer test failed: $LASTEXITCODE" }

    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $netIncludes /I`"$PSScriptRoot`" /Fe`"$testExe`" `"$src`" `"$test`" `"$bootSource`" `"$firmwareSource`" `"$bssSource`" `"$scanSource`" `"$connectSource`" `"$netRings`" `"$netSdio`" `"$netDataPath`" `"$netSdioTest`" `"$embeddedU02`" && `"$testExe`" `"$patchTable`" `"$fmacImage`" `"$adidImage`" `"$btPatchImage`""
    if ($LASTEXITCODE -ne 0) { throw "SD bus probe test failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $includes /Fo`"$driverObject`" `"$src`" && lib /nologo /machine:arm64 /out:`"$driverLib`" `"$driverObject`""
    if ($LASTEXITCODE -ne 0) { throw "SD bus probe ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /TC /W4 /WX /O2 /Fe`"$bootExe`" `"$bootSource`" `"$firmwareSource`" `"$bootTest`" && `"$bootExe`" `"$patchTable`" `"$fmacImage`" `"$adidImage`" `"$btPatchImage`""
    if ($LASTEXITCODE -ne 0) { throw "D80 boot protocol test failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /O2 /Zl /Fo`"$bootObject`" `"$bootSource`" && cl /nologo /c /TC /kernel /W4 /WX /O2 /Zl /Fo`"$firmwareObject`" `"$firmwareSource`" && lib /nologo /machine:arm64 /out:`"$bootLib`" `"$bootObject`" `"$firmwareObject`""
    if ($LASTEXITCODE -ne 0) { throw "D80 boot protocol ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /TC /W4 /WX /O2 /Fe`"$bssExe`" `"$bssSource`" `"$bssTest`" `"$bootSource`" && `"$bssExe`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx BSS TLV mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /O2 /Zl /Fo`"$bssObject`" `"$bssSource`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx BSS TLV ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $includes /Fo`"$scanObject`" `"$scanSource`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx scan worker ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $includes /Fo`"$connectObject`" `"$connectSource`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx connect admission ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $wifiIncludes /Fe`"$wifiAssocExe`" `"$wifiAssoc`" `"$wifiCaps`" `"$wifiAssocTest`" `"$bootSource`" && `"$wifiAssocExe`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx association wire mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $wifiIncludes /Fe`"$wifiCapsExe`" `"$wifiCaps`" `"$wifiCapsTest`" `"$bootSource`" && `"$wifiCapsExe`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx capability profile mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /O2 /Fe`"$wifiGateExe`" `"$wifiGateTest`" && `"$wifiGateExe`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx D0 ownership gate mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $includes /Fe`"$wifiD0Exe`" `"$wifiD0Test`" && `"$wifiD0Exe`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx D0 sequence mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $netIncludes /Fe`"$netDataLoopExe`" `"$netDataLoopTest`" && `"$netDataLoopExe`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx worker loop mock failed: $LASTEXITCODE" }
    foreach ($file in $wifiAssoc, $wifiAssocPublish, $wifiCaps, $wifiCapsPublish) {
        $object = Join-Path $output (([IO.Path]::GetFileNameWithoutExtension($file)) + '-arm64.obj')
        & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $wifiIncludes /Fo`"$object`" `"$file`""
        if ($LASTEXITCODE -ne 0) { throw "WiFiCx association ARM64 build failed: $file ($LASTEXITCODE)" }
    }
    & cmd.exe /d /c "call `"$devcmd`" -arch=x64 -host_arch=x64 >nul && cl /nologo /W4 /WX /wd4324 /O2 /D_AMD64_ $netIncludes /Fe`"$netRingsExe`" `"$netRings`" `"$netRingsTest`" && `"$netRingsExe`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx ring mock failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Oi /Zl /D_ARM64_ $netIncludes /Fo`"$netRingsObject`" `"$netRings`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx ring ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Oi /Zl /D_ARM64_ $netIncludes /Fo`"$netSdioObject`" `"$netSdio`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx SDIO handoff ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /Fo`"$netRxQueueObject`" `"$netRxQueue`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx RX queue ARM64 build failed: $LASTEXITCODE" }
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /Fo`"$netTxQueueObject`" `"$netTxQueue`""
    if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx TX queue ARM64 build failed: $LASTEXITCODE" }
    foreach ($file in @($netDataPath, $netQueueService, $netDataWorker, $sdioBuffers)) {
        $object = Join-Path $output (([IO.Path]::GetFileNameWithoutExtension($file)) + '-arm64.obj')
        & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /Fo`"$object`" `"$file`""
        if ($LASTEXITCODE -ne 0) { throw "NetAdapterCx data round build failed ($file): $LASTEXITCODE" }
    }
    $wifiStationObject = Join-Path $output 'aic_wificx_station-arm64.obj'
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /I`"$wdk\km\wificx\1.0`" /Fo`"$wifiStationObject`" `"$wifiStation`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx station ARM64 build failed: $LASTEXITCODE" }
    $wifiScanRequestObject = Join-Path $output 'aic_wificx_scan_request-arm64.obj'
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /I`"$wdk\km\wificx\1.0`" /Fo`"$wifiScanRequestObject`" `"$wifiScanRequest`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx scan request ARM64 build failed: $LASTEXITCODE" }
    $wifiScanD0Object = Join-Path $output 'aic_wificx_scan_d0-arm64.obj'
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $netIncludes /I`"$wdk\km\wificx\1.0`" /Fo`"$wifiScanD0Object`" `"$wifiScanD0`""
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx scan device ARM64 build failed: $LASTEXITCODE" }

    $compile = "cl /nologo /c /TC /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $includes /I`"$kmdfInclude`" /Fo`"$pnpObject`" `"$pnpSource`""
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && $compile"
    if ($LASTEXITCODE -ne 0) { throw "SDIO KMDF ARM64 compile failed: $LASTEXITCODE" }

    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /TC /kernel /W4 /WX /O2 /Zl /I`"$PSScriptRoot`" /Fo`"$embeddedU02Object`" `"$embeddedU02`""
    if ($LASTEXITCODE -ne 0) { throw "Embedded U02 ARM64 build failed: $LASTEXITCODE" }
    Copy-Item -LiteralPath (Join-Path $firmwareDir 'LICENSE.aic') -Destination $embeddedU02License -Force

    $entryObjects = foreach ($file in @($wifiDriver, $wifiPlatform)) {
        $object = Join-Path $output (([IO.Path]::GetFileNameWithoutExtension($file)) + '-arm64.obj')
        & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && cl /nologo /c /kernel /W4 /WX /wd4324 /O2 /Zl /D_ARM64_ $wifiIncludes /Fo`"$object`" `"$file`"" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "WLAN entry validation ARM64 build failed ($file): $LASTEXITCODE" }
        $object
    }
    # Offline image with a real KMDF entry point, a fail-closed platform, and no INF.
    $wlanSources = @($wifiAssoc, $wifiAssocPublish, $wifiCaps, $wifiCapsPublish, $netDataPath, $netQueueService, $netDataWorker, $sdioBuffers)
    $wlanObjects = @($bssObject, $scanObject, $connectObject, $netRingsObject, $netSdioObject,
                      $netRxQueueObject, $netTxQueueObject, $wifiStationObject, $wifiScanRequestObject,
                      $wifiScanD0Object, $driverObject, $bootObject, $firmwareObject, $embeddedU02Object) + $entryObjects
    foreach ($file in $wlanSources) {
        $wlanObjects += Join-Path $output (([IO.Path]::GetFileNameWithoutExtension($file)) + '-arm64.obj')
    }
    $wlanLibraries = @(
        "$wdkLib\wificx\1.0\wificxstub.lib", "$wdkLib\netcx\kmdf\adapter\2.5\netadaptercxstub.lib",
        "$kmdfLib\WdfDriverEntry.lib", "$kmdfLib\WdfLdr.lib", "$wdkLib\BufferOverflowFastFailK.lib",
        "$kitRoot\Lib\$WdkVersion\um\arm64\arm64rt.lib", "$wdkLib\ntoskrnl.lib", "$wdkLib\hal.lib", "$wdkLib\sdbus.lib"
    )
    $wlanInputs = ($wlanObjects + $wlanLibraries | ForEach-Object { '"' + $_ + '"' }) -join ' '
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && link /nologo /driver /entry:FxDriverEntry /machine:arm64 /subsystem:native /nodefaultlib /opt:noref /wx /out:`"$wifiLinkCheck`" $wlanInputs"
    if ($LASTEXITCODE -ne 0) { throw "WiFiCx WLAN ARM64 link check failed: $LASTEXITCODE" }
    Write-Output 'WiFiCx WLAN ARM64 KMDF entry link check passed (platform unavailable, no installation package).'

    $linkArgs = @(
        '/nologo', '/driver', '/subsystem:native', '/entry:FxDriverEntry', '/machine:arm64', '/nodefaultlib',
        "/out:`"$pnpBinary`"", "`"$pnpObject`"", "`"$driverLib`"", "`"$bootLib`"",
        "`"$kmdfLib\WdfDriverEntry.lib`"", "`"$kmdfLib\WdfLdr.lib`"", "`"$wdkLib\BufferOverflowFastFailK.lib`"",
        "`"$wdkLib\ntoskrnl.lib`"", "`"$wdkLib\hal.lib`"", "`"$wdkLib\wmilib.lib`"", "`"$wdkLib\sdbus.lib`""
    )
    & cmd.exe /d /c "call `"$devcmd`" -arch=arm64 -host_arch=x64 >nul && link $($linkArgs -join ' ')"
    if ($LASTEXITCODE -ne 0) { throw "SDIO KMDF ARM64 link failed: $LASTEXITCODE" }

    Copy-Item -LiteralPath $infSource -Destination $inf -Force
    & $inf2cat "/driver:$package" '/os:10_GE_ARM64' '/uselocaltime'
    if ($LASTEXITCODE -ne 0) { throw "SDIO INF/CAT validation failed: $LASTEXITCODE" }
    Get-Item -LiteralPath $driverLib, $bootLib, $pnpBinary, $inf, $catalog | Select-Object FullName, Length
} finally { Pop-Location }
