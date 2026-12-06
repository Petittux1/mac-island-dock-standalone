param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('app', 'shell', 'stock')]
    [string]$Mode
)

$ErrorActionPreference = 'Stop'
$exe = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\MacIslandDock.exe'
if (-not (Test-Path $exe)) {
    throw "MacIslandDock.exe not found at $exe. Run build.ps1 first."
}

$winlogonKey = 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'

switch ($Mode) {
    'app' {
        if (Test-Path $winlogonKey) {
            Remove-ItemProperty -Path $winlogonKey -Name 'Shell' -ErrorAction SilentlyContinue
        }
        Set-ItemProperty -Path $runKey -Name 'MacIslandDock' -Type String -Value "`"$exe`" --hide-taskbar"
        Write-Host "Mode APP configure: demarrage avec Windows stock + MacIslandDock --hide-taskbar (Winlogon\Shell restaure)."
    }
    'shell' {
        Remove-ItemProperty -Path $runKey -Name 'MacIslandDock' -ErrorAction SilentlyContinue
        if (-not (Test-Path $winlogonKey)) {
            New-Item -Path $winlogonKey -Force | Out-Null
        }
        Set-ItemProperty -Path $winlogonKey -Name 'Shell' -Type String -Value "`"$exe`" --shell"
        Write-Host "Mode SHELL configure: HKCU\...\Winlogon\Shell = `"$exe`" --shell. Reconnexion ou redemarrage requis."
        Write-Host "Secours en cas de besoin: Ctrl+Shift+Echap -> Fichier -> Executer une nouvelle tache -> explorer.exe"
    }
    'stock' {
        if (Test-Path $winlogonKey) {
            Remove-ItemProperty -Path $winlogonKey -Name 'Shell' -ErrorAction SilentlyContinue
        }
        Remove-ItemProperty -Path $runKey -Name 'MacIslandDock' -ErrorAction SilentlyContinue
        Write-Host "Mode STOCK restaure: Windows 11 explorer.exe par defaut."
    }
}
