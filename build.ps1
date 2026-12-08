param(
    [switch]$Clean,
    [string]$OutputName = 'MacIslandDock.exe'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcDir = Join-Path $root 'src'
$buildDir = Join-Path $root 'build'
$clang = 'C:\Program Files\Windhawk\Compiler\bin\clang++.exe'
$compilerBin = 'C:\Program Files\Windhawk\Compiler\x86_64-w64-mingw32\bin'

if (-not (Test-Path $buildDir)) {
    New-Item -ItemType Directory -Path $buildDir -Force | Out-Null
}

# 1. Regenerate island_core_gen.cpp if missing or older than source mod
$modSrc = 'C:\ProgramData\Windhawk\ModsSource\mac-island-dock.wh.cpp'
$prepPy = Join-Path $root 'tools\prepare_island_core.py'
$genCpp = Join-Path $buildDir 'island_core_gen.cpp'
if ($Clean -or -not (Test-Path $genCpp) -or
    ((Get-Item $modSrc).LastWriteTime -gt (Get-Item $genCpp).LastWriteTime) -or
    ((Get-Item $prepPy).LastWriteTime -gt (Get-Item $genCpp).LastWriteTime)) {
    Write-Host "Generating island_core_gen.cpp from v3.4.1..."
    $env:PYTHONUTF8 = '1'
    python $prepPy
    if ($LASTEXITCODE -ne 0) { throw "prepare_island_core.py failed" }
}

$commonFlags = @(
    '-x', 'c++', '-std=c++23', '-O2',
    '-target', 'x86_64-w64-mingw32',
    '-DUNICODE', '-D_UNICODE',
    '-DWINVER=0x0A00', '-D_WIN32_WINNT=0x0A00',
    '-D_WIN32_IE=0x0A00', '-DNTDDI_VERSION=0x0A000008',
    '-D__USE_MINGW_ANSI_STDIO=0', '-DWIN32_LEAN_AND_MEAN',
    '-Wno-pragma-pack', '-Wno-pragma-system-header-outside-header',
    "-I$srcDir"
)

# 2. Compile island_core.o incrementally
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

# 3. Compile standalone C++ units
$units = @('windhawk_shim', 'standalone_dock', 'alt_tab', 'desktop_icons', 'run_dialog', 'shell_host', 'main')
$objs = @($coreObj)
foreach ($u in $units) {
    $cpp = Join-Path $srcDir "$u.cpp"
    $obj = Join-Path $buildDir "$u.o"
    Write-Host "Compiling $u.cpp..."
    & $clang @commonFlags -c $cpp -o $obj
    if ($LASTEXITCODE -ne 0) { throw "$u.cpp compilation failed" }
    $objs += $obj
}

# 4. Link executable
$exePath = Join-Path $buildDir $OutputName
$libs = @(
    '-mwindows', '-municode',
    '-lole32', '-loleaut32', '-lruntimeobject', '-lshell32', '-ldwmapi',
    '-lcomctl32', '-lgdi32', '-lmsimg32', '-ld2d1', '-ldwrite',
    '-ld3d11', '-ldxgi', '-ldcomp', '-lwindowscodecs', '-lpropsys', '-lpsapi',
    '-lwlanapi', '-luuid', '-lversion', '-lbthprops', '-ldxva2', '-lshlwapi',
    '-lwinhttp', '-lwinmm', '-liphlpapi', '-lshcore', '-lcomdlg32', '-limm32',
    '-lsetupapi', '-lcfgmgr32', '-luserenv', '-lbcrypt', '-luxtheme', '-luser32', '-ladvapi32'
)
Write-Host "Linking $exePath..."
& $clang -target x86_64-w64-mingw32 -static-libstdc++ -static-libgcc @objs -o $exePath @libs
if ($LASTEXITCODE -ne 0) { throw "Linking failed" }

# 5. Embed ComCtl32 v6 + PerMonitorV2 application manifest
$manifestPath = Join-Path $srcDir 'app.manifest'
$embedPy = Join-Path $root 'tools\embed_manifest.py'
if (Test-Path $manifestPath) {
    $env:PYTHONUTF8 = '1'
    python $embedPy $exePath $manifestPath
    if ($LASTEXITCODE -ne 0) { throw "Manifest embedding failed" }
}

Write-Host "BUILD SUCCESS: $exePath"
