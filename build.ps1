param(
    [switch]$Clean,
    [ValidateSet('all', 'shell', 'finder', 'monitor')]
    [string]$Target = 'all',
    [string]$OutputName = 'MacIslandDock.exe',
    [string]$ClangPath = '',
    [string]$ModSource = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcDir = Join-Path $root 'src'
$buildDir = Join-Path $root 'build'
$clang = if ($ClangPath) {
    $ClangPath
} elseif ($env:CLANG_PATH) {
    $env:CLANG_PATH
} else {
    'C:\Program Files\Windhawk\Compiler\bin\clang++.exe'
}
$manifestPath = Join-Path $srcDir 'app.manifest'
$embedPy = Join-Path $root 'tools\embed_manifest.py'

if (-not (Test-Path $buildDir)) {
    New-Item -ItemType Directory -Path $buildDir -Force | Out-Null
}

$commonFlags = @(
    '-x', 'c++', '-std=c++23', '-O2',
    '-target', 'x86_64-w64-mingw32',
    '-DUNICODE', '-D_UNICODE',
    '-DWINVER=0x0A00', '-D_WIN32_WINNT=0x0A00',
    '-D_WIN32_IE=0x0A00', '-DNTDDI_VERSION=0x0A000008',
    '-D__USE_MINGW_ANSI_STDIO=0', '-DWIN32_LEAN_AND_MEAN',
    '-Wno-pragma-pack', '-Wno-pragma-system-header-outside-header',
    "-ffile-prefix-map=$root=.",
    "-I$srcDir"
)

function Embed-AppManifest([string]$exePath) {
    if (Test-Path $manifestPath) {
        $env:PYTHONUTF8 = '1'
        python $embedPy $exePath $manifestPath
        if ($LASTEXITCODE -ne 0) { throw "Manifest embedding failed for $exePath" }
    }
}

function Compile-CppUnits([string[]]$relPaths, [string]$objSubdir) {
    $outSub = Join-Path $buildDir $objSubdir
    if (-not (Test-Path $outSub)) {
        New-Item -ItemType Directory -Path $outSub -Force | Out-Null
    }
    $objs = @()
    foreach ($rel in $relPaths) {
        $cpp = Join-Path $srcDir $rel
        $base = [System.IO.Path]::GetFileNameWithoutExtension($rel)
        $obj = Join-Path $outSub "$base.o"
        Write-Host "Compiling $rel..."
        & $clang @commonFlags -c $cpp -o $obj
        if ($LASTEXITCODE -ne 0) { throw "$rel compilation failed" }
        $objs += $obj
    }
    return $objs
}

if ($Target -eq 'all' -or $Target -eq 'shell') {
    $modSrc = if ($ModSource) {
        $ModSource
    } elseif ($env:MAC_ISLAND_SRC) {
        $env:MAC_ISLAND_SRC
    } else {
        'C:\ProgramData\Windhawk\ModsSource\mac-island-dock.wh.cpp'
    }
    if (-not (Test-Path $modSrc)) {
        throw "Upstream source not found at $modSrc. Install 'Mac Island & Dock' v3.4.1 in Windhawk or pass -ModSource / set MAC_ISLAND_SRC."
    }
    $prepPy = Join-Path $root 'tools\prepare_island_core.py'
    $genCpp = Join-Path $buildDir 'island_core_gen.cpp'
    if ($Clean -or -not (Test-Path $genCpp) -or
        ((Get-Item $modSrc).LastWriteTime -gt (Get-Item $genCpp).LastWriteTime) -or
        ((Get-Item $prepPy).LastWriteTime -gt (Get-Item $genCpp).LastWriteTime)) {
        Write-Host "Generating island_core_gen.cpp from v3.4.1..."
        $env:PYTHONUTF8 = '1'
        python $prepPy $modSrc
        if ($LASTEXITCODE -ne 0) { throw "prepare_island_core.py failed" }
    }

    $coreObj = Join-Path $buildDir 'island_core.o'
    $shimHdr = Join-Path $srcDir 'windhawk_api.h'
    $utilsHdr = Join-Path $srcDir 'windhawk_utils.h'
    $needCore = $Clean -or -not (Test-Path $coreObj)
    if (-not $needCore) {
        $objTime = (Get-Item $coreObj).LastWriteTime
        if (((Get-Item $genCpp).LastWriteTime -gt $objTime) -or
            ((Get-Item $shimHdr).LastWriteTime -gt $objTime) -or
            ((Get-Item $utilsHdr).LastWriteTime -gt $objTime)) {
            $needCore = $true
        }
    }
    if ($needCore) {
        Write-Host "Compiling island_core.o (C++23, ~30s)..."
        & $clang @commonFlags -DWH_MOD -include $shimHdr -c $genCpp -o $coreObj
        if ($LASTEXITCODE -ne 0) { throw "island_core.o compilation failed" }
    } else {
        Write-Host "island_core.o is up-to-date, skipping."
    }

    $shellObjs = @($coreObj) + (Compile-CppUnits @(
        'windhawk_shim.cpp', 'mac_glass_menu.cpp', 'standalone_dock.cpp', 'alt_tab.cpp',
        'desktop_icons.cpp', 'run_dialog.cpp', 'shell_host.cpp', 'main.cpp'
    ) 'shell_objs')

    $shellExe = Join-Path $buildDir $OutputName
    $shellLibs = @(
        '-mwindows', '-municode',
        '-lole32', '-loleaut32', '-lruntimeobject', '-lshell32', '-ldwmapi',
        '-lcomctl32', '-lgdi32', '-lmsimg32', '-ld2d1', '-ldwrite',
        '-ld3d11', '-ldxgi', '-ldcomp', '-lwindowscodecs', '-lpropsys', '-lpsapi',
        '-lwlanapi', '-luuid', '-lversion', '-lbthprops', '-ldxva2', '-lshlwapi',
        '-lwinhttp', '-lwinmm', '-liphlpapi', '-lshcore', '-lcomdlg32', '-limm32',
        '-lsetupapi', '-lcfgmgr32', '-luserenv', '-lbcrypt', '-luxtheme', '-luser32', '-ladvapi32'
    )
    Write-Host "Linking $shellExe..."
    & $clang -target x86_64-w64-mingw32 -static-libstdc++ -static-libgcc @shellObjs -o $shellExe @shellLibs
    if ($LASTEXITCODE -ne 0) { throw "Shell linking failed" }
    Embed-AppManifest $shellExe
    Write-Host "BUILD SUCCESS: $shellExe"
}

if ($Target -eq 'all' -or $Target -eq 'finder') {
    $finderObjs = Compile-CppUnits @(
        'finder\finder_shell.cpp', 'finder\finder_window.cpp', 'finder\main_finder.cpp'
    ) 'finder_objs'

    $finderOutName = if (Get-Process -Name 'MacFinder' -ErrorAction SilentlyContinue) { 'MacFinder_new.exe' } else { 'MacFinder.exe' }
    $finderExe = Join-Path $buildDir $finderOutName
    $finderLibs = @(
        '-mwindows', '-municode',
        '-lole32', '-loleaut32', '-lshell32', '-lshlwapi', '-ldwmapi',
        '-lcomctl32', '-lgdi32', '-ld2d1', '-ldwrite', '-lpropsys', '-lwindowscodecs',
        '-luuid', '-luxtheme', '-luser32', '-ladvapi32', '-lshcore'
    )
    Write-Host "Linking $finderExe..."
    & $clang -target x86_64-w64-mingw32 -static-libstdc++ -static-libgcc @finderObjs -o $finderExe @finderLibs
    if ($LASTEXITCODE -ne 0) { throw "MacFinder linking failed" }
    Embed-AppManifest $finderExe
    Write-Host "BUILD SUCCESS: $finderExe"
}

if ($Target -eq 'all' -or $Target -eq 'monitor') {
    $monObjs = Compile-CppUnits @(
        'monitor\perf_sampler.cpp', 'monitor\monitor_window.cpp', 'monitor\main_monitor.cpp'
    ) 'monitor_objs'

    $monOutName = if (Get-Process -Name 'MacActivityMonitor' -ErrorAction SilentlyContinue) { 'MacActivityMonitor_new.exe' } else { 'MacActivityMonitor.exe' }
    $monExe = Join-Path $buildDir $monOutName
    $monLibs = @(
        '-mwindows', '-municode',
        '-lole32', '-loleaut32', '-lshell32', '-ldwmapi',
        '-lcomctl32', '-lgdi32', '-ld2d1', '-ldwrite', '-ldxgi',
        '-lpdh', '-liphlpapi', '-lws2_32', '-lpsapi',
        '-luuid', '-luxtheme', '-luser32', '-ladvapi32', '-lshcore'
    )
    Write-Host "Linking $monExe..."
    & $clang -target x86_64-w64-mingw32 -static-libstdc++ -static-libgcc @monObjs -o $monExe @monLibs
    if ($LASTEXITCODE -ne 0) { throw "MacActivityMonitor linking failed" }
    Embed-AppManifest $monExe
    Write-Host "BUILD SUCCESS: $monExe"
}
