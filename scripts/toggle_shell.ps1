param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('app', 'shell', 'stock')]
    [string]$Mode
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$candidates = @(
    (Join-Path $root 'MacIslandDock.exe'),
    (Join-Path $root 'build\MacIslandDock.exe')
)
$exe = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $exe) {
    throw "MacIslandDock.exe was not found next to scripts\ or under build\. Extract the release package or run build.ps1 first."
}

$winlogonKey = 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'

switch ($Mode) {
    'app' {
        if (Test-Path $winlogonKey) {
            Remove-ItemProperty -Path $winlogonKey -Name 'Shell' -ErrorAction SilentlyContinue
        }
        Set-ItemProperty -Path $runKey -Name 'MacIslandDock' -Type String -Value "`"$exe`" --hide-taskbar"
        Write-Host "APP mode configured: boots with stock Windows Explorer + MacIslandDock --hide-taskbar (Winlogon\Shell restored)."
    }
    'shell' {
        Remove-ItemProperty -Path $runKey -Name 'MacIslandDock' -ErrorAction SilentlyContinue
        if (-not (Test-Path $winlogonKey)) {
            New-Item -Path $winlogonKey -Force | Out-Null
        }
        Set-ItemProperty -Path $winlogonKey -Name 'Shell' -Type String -Value "`"$exe`" --shell"
        Write-Host "SHELL mode configured: HKCU\...\Winlogon\Shell = `"$exe`" --shell."
        Write-Host "Sign out and sign back in (or reboot) to apply."
        Write-Host "Emergency recovery: press Ctrl+Shift+Esc -> Taskmgr.exe -> File -> Run new task -> explorer.exe"
    }
    'stock' {
        if (Test-Path $winlogonKey) {
            Remove-ItemProperty -Path $winlogonKey -Name 'Shell' -ErrorAction SilentlyContinue
        }
        Remove-ItemProperty -Path $runKey -Name 'MacIslandDock' -ErrorAction SilentlyContinue
        Write-Host "STOCK mode restored: default Windows 11 explorer.exe shell. Sign out and sign back in (or reboot) if currently in shell mode."
    }
}
