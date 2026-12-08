$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
if ((Test-Path (Join-Path $root 'MacIslandDock.exe')) -or (Test-Path (Join-Path $root 'MacIslandDock_new.exe'))) {
    $binDir = $root
} else {
    $binDir = Join-Path $root 'build'
}

$exe = Join-Path $binDir 'MacIslandDock.exe'
$newExe = Join-Path $binDir 'MacIslandDock_new.exe'

foreach ($pair in @(
    @{ Name = 'MacFinder'; Exe = 'MacFinder.exe'; NewExe = 'MacFinder_new.exe' },
    @{ Name = 'MacActivityMonitor'; Exe = 'MacActivityMonitor.exe'; NewExe = 'MacActivityMonitor_new.exe' }
)) {
    $dstPath = Join-Path $binDir $pair.Exe
    $srcPath = Join-Path $binDir $pair.NewExe
    if (Test-Path $srcPath) {
        if (Get-Process -Name $pair.Name -ErrorAction SilentlyContinue) {
            Write-Host "Stopping running $($pair.Name)..."
            Stop-Process -Name $pair.Name -Force -ErrorAction SilentlyContinue
            Start-Sleep -Milliseconds 300
        }
        Move-Item -Path $srcPath -Destination $dstPath -Force
        Write-Host ("Swapped in updated {0} ({1:N2} MiB)" -f $pair.Exe, ((Get-Item $dstPath).Length / 1MB))
    }
}

if (Get-Process -Name 'MacIslandDock' -ErrorAction SilentlyContinue) {
    Write-Host "Stopping running MacIslandDock..."
    if (Test-Path $exe) {
        & $exe --quit
    }
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 500
        if (-not (Get-Process -Name 'MacIslandDock' -ErrorAction SilentlyContinue)) { break }
    }
    if (Get-Process -Name 'MacIslandDock' -ErrorAction SilentlyContinue) {
        Stop-Process -Name 'MacIslandDock' -Force
        Start-Sleep -Milliseconds 500
    }
}

if (Test-Path $newExe) {
    Move-Item -Path $newExe -Destination $exe -Force
    Write-Host ("Swapped in updated MacIslandDock.exe ({0:N2} MiB)" -f ((Get-Item $exe).Length / 1MB))
}

Start-Process -FilePath $exe -ArgumentList '--shell', '--no-startup'
Write-Host "MacIslandDock.exe restarted in --shell mode."
