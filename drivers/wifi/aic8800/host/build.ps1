param([switch]$ValidatePackage)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
$null = New-Item -Path (Join-Path $repoRoot 'build') -ItemType Directory -Force
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw "vswhere not found: $vswhere" }
$vsRoot = (& $vswhere -latest -products '*' -property installationPath).Trim()
if (-not $vsRoot) { throw 'Visual Studio Build Tools installation not found.' }

$msvcRoot = Join-Path $vsRoot 'VC\Tools\MSVC'
$msvc = Get-ChildItem -LiteralPath $msvcRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
if (-not $msvc) { throw "MSVC toolset not found under $msvcRoot" }
$toolBin = Join-Path $msvc.FullName 'bin\Hostx64\arm64'
$hostCl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$cl = Join-Path $toolBin 'cl.exe'
$link = Join-Path $toolBin 'link.exe'
$vsDevCmd = Join-Path $vsRoot 'Common7\Tools\VsDevCmd.bat'

$kitsRoot = 'C:\Program Files (x86)\Windows Kits\10'
$wdkIncludeRoot = Join-Path $kitsRoot 'Include'
$wdkLibRoot = Join-Path $kitsRoot 'Lib'
$wdk = Get-ChildItem -LiteralPath $wdkIncludeRoot -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName 'km\sdport.h') } |
    Sort-Object Name -Descending | Select-Object -First 1
if (-not $wdk) { throw "WDK sdport.h not found under $wdkIncludeRoot" }
$wdkVersion = $wdk.Name
$includeRoot = $wdk.FullName
$libRoot = Join-Path (Join-Path $wdkLibRoot $wdkVersion) 'km\arm64'

$hostDir = $PSScriptRoot
$source = Join-Path $hostDir 'a733_smhc.c'
$object = Join-Path $repoRoot 'build\a733_smhc-arm64.obj'
$driver = Join-Path $repoRoot 'build\a733_smhc-prototype.sys'
$privatePdb = Join-Path $repoRoot 'build\a733_smhc-prototype.pdb'
$testDir = Join-Path $hostDir 'tests'
$testCompile = Join-Path $testDir 'protocol_compile.c'
$runtimeTest = Join-Path $testDir 'protocol_runtime_test.c'
$runtimeExe = Join-Path $repoRoot 'build\a733_protocol_runtime_test.exe'
$mockTest = Join-Path $testDir 'test_sdport_mock.c'
$mockExe = Join-Path $repoRoot 'build\a733_sdport_mock_test.exe'
$mockInclude = Join-Path $testDir 'mock_wdk'
$testObject = Join-Path $repoRoot 'build\a733_smhc-protocol-arm64.obj'

foreach ($path in @($cl, $hostCl, $link, $source, $testCompile, $runtimeTest, $mockTest, (Join-Path $mockInclude 'ntddk.h'), (Join-Path $libRoot 'sdport.lib'))) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Required build input missing: $path" }
}

Push-Location $repoRoot
try {
    python -m unittest discover -s $testDir -v
    if ($LASTEXITCODE -ne 0) { throw 'AIC8800/SMHC unit tests failed.' }

    $nativeCommand = 'call "' + $vsDevCmd + '" -arch=x64 -host_arch=x64 >nul && "' + $hostCl + '" /nologo /W4 /WX /O2 /Fe"' + $runtimeExe + '" "' + $runtimeTest + '" && "' + $runtimeExe + '"'
    & cmd.exe /d /c $nativeCommand
    if ($LASTEXITCODE -ne 0) { throw "Native protocol behavior test failed with exit code $LASTEXITCODE" }

    $mockCommand = 'call "' + $vsDevCmd + '" -arch=x64 -host_arch=x64 >nul && "' + $hostCl + '" /nologo /W4 /WX /wd4152 /O2 /I"' + $mockInclude + '" /Fe"' + $mockExe + '" "' + $mockTest + '" && "' + $mockExe + '"'
    & cmd.exe /d /c $mockCommand
    if ($LASTEXITCODE -ne 0) { throw "SDPORT mock test failed with exit code $LASTEXITCODE" }

    # Emit ARM64 atomics inline. This standalone WDK link omits the compiler runtime.
    $compileArgs = @(
        '/nologo', '/c', '/TC', '/kernel', '/forceInterlockedFunctions-', '/W4', '/WX', '/wd4324', '/O2', '/Zl', '/Zi', '/D_ARM64_',
        "/I`"$($includeRoot)\km`"", "/I`"$($includeRoot)\shared`"",
        "/I`"$($includeRoot)\ucrt`"", "/I`"$($includeRoot)\um`"",
        "/I`"$hostDir`"", "/Fo`"$object`"", "/Fd`"$($repoRoot)\build\a733_smhc-arm64.pdb`"",
        "`"$source`""
    )
    $compileCommand = "`"$cl`" " + ($compileArgs -join ' ')
    $testArgs = @(
        '/nologo', '/c', '/TC', '/W4', '/WX', '/O2',
        "/Fo`"$testObject`"", "`"$testCompile`""
    )
    $testCommand = "`"$cl`" " + ($testArgs -join ' ')
    $linkCommand = "`"$link`" /nologo /driver /subsystem:native /entry:DriverEntry /machine:arm64 /nodefaultlib /debug:full /incremental:no /opt:ref /opt:icf /pdb:`"$privatePdb`" /pdbaltpath:%_PDB% /out:`"$driver`" `"$object`" `"$($libRoot)\ntoskrnl.lib`" `"$($libRoot)\hal.lib`" `"$($libRoot)\sdport.lib`""
    $command = "call `"$vsDevCmd`" -arch=arm64 -host_arch=x64 >nul && $compileCommand && $testCommand && $linkCommand"
    & cmd.exe /d /c $command
    if ($LASTEXITCODE -ne 0) { throw "ARM64 compile/link failed with exit code $LASTEXITCODE" }
    if (-not (Test-Path -LiteralPath $driver)) { throw 'Linker returned success but did not produce the .sys image.' }

    Get-Item -LiteralPath $driver, $privatePdb | Select-Object FullName, Length

    if ($ValidatePackage) {
        $inf2cat = Join-Path $kitsRoot "bin\$wdkVersion\x86\Inf2Cat.exe"
        if (-not (Test-Path -LiteralPath $inf2cat -PathType Leaf)) { throw "Inf2Cat not found: $inf2cat" }
        $template = Join-Path $hostDir 'A733SmhcValidation.inf'
        $modelEntries = @(Select-String -LiteralPath $template -Pattern '^\s*%DeviceDesc%\s*=')
        if ($modelEntries.Count -ne 1 -or
            $modelEntries[0].Line -cne '%DeviceDesc%=Host,ROOT\A733SDC1PACKAGEVALIDATION') {
            throw 'Offline INF must only target its synthetic root validation ID.'
        }

        # Isolate each catalog run so a stale catalog cannot pass the check.
        $packageDir = Join-Path $repoRoot ('build\a733-sdhost-catalog-validation\' + [Guid]::NewGuid().ToString('N'))
        $null = New-Item -Path $packageDir -ItemType Directory
        Copy-Item -LiteralPath $template -Destination $packageDir
        $packagedDriver = Join-Path $packageDir 'A733SmhcValidation.sys'
        Copy-Item -LiteralPath $driver -Destination $packagedDriver
        & $inf2cat "/driver:$packageDir" '/os:10_GE_ARM64' '/uselocaltime'
        if ($LASTEXITCODE -ne 0) { throw "Offline Inf2Cat validation failed: $LASTEXITCODE" }
        $catalog = Join-Path $packageDir 'A733SmhcValidation.cat'
        if (-not (Test-Path -LiteralPath $catalog -PathType Leaf)) { throw 'Inf2Cat did not generate a catalog.' }
        Write-Output "A733_SDHOST_CATALOG_VALIDATION=$packageDir"
    }
}
finally {
    Pop-Location
}
