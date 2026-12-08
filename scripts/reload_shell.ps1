$ErrorActionPreference = 'Stop'

$buildDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'build'
$exe = Join-Path $buildDir 'MacIslandDock.exe'
$newExe = Join-Path $buildDir 'MacIslandDock_new.exe'

foreach ($pair in @(
    @{ Name = 'MacFinder'; Exe = 'MacFinder.exe'; NewExe = 'MacFinder_new.exe' },
    @{ Name = 'MacActivityMonitor'; Exe = 'MacActivityMonitor.exe'; NewExe = 'MacActivityMonitor_new.exe' }
)) {
    $dstPath = Join-Path $buildDir $pair.Exe
    $srcPath = Join-Path $buildDir $pair.NewExe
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
