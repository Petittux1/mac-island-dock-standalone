param(
    [switch]$Preview,
    [switch]$Apply,
    [switch]$Undo,
    [switch]$Status
)

$ErrorActionPreference = 'Stop'

$backupDir = Join-Path $env:ProgramData 'MacIslandDock'
$backupFile = Join-Path $backupDir 'debloat-backup.json'

if (-not ($Preview -or $Apply -or $Undo -or $Status)) {
    $Preview = $true
}

$services = @(
    @{ Name = 'DiagTrack';        Desc = 'Connected User Experiences and Telemetry' },
    @{ Name = 'dmwappushservice'; Desc = 'WAP push message routing (telemetry helper)' },
    @{ Name = 'MapsBroker';       Desc = 'Downloaded Maps Manager' },
    @{ Name = 'RetailDemo';       Desc = 'Retail Demo Service' },
    @{ Name = 'WerSvc';           Desc = 'Windows Error Reporting Service' },
    @{ Name = 'Fax';              Desc = 'Fax Service' },
    @{ Name = 'DPS';              Desc = 'Diagnostic Policy Service' },
    @{ Name = 'WdiServiceHost';   Desc = 'Diagnostic Service Host' },
    @{ Name = 'WdiSystemHost';    Desc = 'Diagnostic System Host' },
    @{ Name = 'whesvc';           Desc = 'Windows Health and Optimized Experiences' },
    @{ Name = 'TrkWks';           Desc = 'Distributed Link Tracking Client' },
    @{ Name = 'WSAIFabricSvc';    Desc = 'Windows AI Fabric (Copilot+ / Recall)' }
)

$regPolicies = @(
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DataCollection'; Name = 'AllowTelemetry'; Value = 0; Desc = 'Telemetry to minimum' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DataCollection'; Name = 'DoNotShowFeedbackNotifications'; Value = 1; Desc = 'No feedback pop-ups' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\WindowsCopilot'; Name = 'TurnOffWindowsCopilot'; Value = 1; Desc = 'Turn off Windows Copilot' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\WindowsAI'; Name = 'DisableAIDataAnalysis'; Value = 1; Desc = 'Disable Recall AI snapshots' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\CloudContent'; Name = 'DisableWindowsConsumerFeatures'; Value = 1; Desc = 'No promoted/consumer apps' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\CloudContent'; Name = 'DisableCloudOptimizedContent'; Value = 1; Desc = 'No cloud-driven content' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\CloudContent'; Name = 'DisableSoftLanding'; Value = 1; Desc = 'No Windows tips and tricks' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\AdvertisingInfo'; Name = 'DisabledByGroupPolicy'; Value = 1; Desc = 'Disable advertising ID' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\System'; Name = 'EnableActivityFeed'; Value = 0; Desc = 'Disable Timeline / Activity Feed' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\System'; Name = 'PublishUserActivities'; Value = 0; Desc = 'Keep user activities local' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\GameDVR'; Name = 'AllowGameDVR'; Value = 0; Desc = 'Disable background GameDVR capture' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Edge'; Name = 'StartupBoostEnabled'; Value = 0; Desc = 'Disable Edge Startup Boost' },
    @{ Path = 'HKLM:\SOFTWARE\Policies\Microsoft\Edge'; Name = 'BackgroundModeEnabled'; Value = 0; Desc = 'Disable Edge background mode' },
    @{ Path = 'HKCU:\Software\Policies\Microsoft\Windows\Explorer'; Name = 'DisableSearchBoxSuggestions'; Value = 1; Desc = 'Disable web suggestions in search' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SilentInstalledAppsEnabled'; Value = 0; Desc = 'No silently installed apps' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'PreInstalledAppsEnabled'; Value = 0; Desc = 'No pre-installed promoted apps' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'OemPreInstalledAppsEnabled'; Value = 0; Desc = 'No OEM promoted apps' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SystemPaneSuggestionsEnabled'; Value = 0; Desc = 'No Start suggestions' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SubscribedContent-338388Value'; Value = 0; Desc = 'No Start suggestion feed' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SubscribedContent-338389Value'; Value = 0; Desc = 'No tips and suggestions' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SubscribedContent-353694Value'; Value = 0; Desc = 'No Settings suggestions' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'SubscribedContent-353696Value'; Value = 0; Desc = 'No Settings suggestions (2)' },
    @{ Path = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'; Name = 'RotatingLockScreenOverlayEnabled'; Value = 0; Desc = 'No lock screen spotlight ads' }
)

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-ServiceStartInfo([string]$Name) {
    $svcReg = "HKLM:\SYSTEM\CurrentControlSet\Services\$Name"
    if (-not (Test-Path $svcReg)) { return $null }
    $props = Get-ItemProperty -Path $svcReg -ErrorAction SilentlyContinue
    if ($null -eq $props -or $null -eq $props.Start) { return $null }
    $delayed = if ($null -ne $props.DelayedAutostart) { [int]$props.DelayedAutostart } else { 0 }
    return @{
        Name    = $Name
        Exists  = $true
        Start   = [int]$props.Start
        Delayed = $delayed
    }
}

function StartCodeToLabel([int]$code, [int]$delayed) {
    switch ($code) {
        0 { 'Boot' }
        1 { 'System' }
        2 { if ($delayed -eq 1) { 'Automatic (Delayed)' } else { 'Automatic' } }
        3 { 'Manual' }
        4 { 'Disabled' }
        default { "Unknown($code)" }
    }
}

function Get-RegValueInfo([string]$Path, [string]$Name) {
    if (-not (Test-Path $Path)) {
        return @{ Path = $Path; Name = $Name; Existed = $false; Kind = $null; Value = $null }
    }
    try {
        $key = Get-Item -Path $Path -ErrorAction Stop
        $valNames = $key.GetValueNames()
        if ($valNames -contains $Name) {
            $val = $key.GetValue($Name, $null, 'DoNotExpandEnvironmentNames')
            $kind = $key.GetValueKind($Name).ToString()
            return @{ Path = $Path; Name = $Name; Existed = $true; Kind = $kind; Value = $val }
        }
    } catch {}
    return @{ Path = $Path; Name = $Name; Existed = $false; Kind = $null; Value = $null }
}

if ($Status) {
    $applied = Test-Path $backupFile
    Write-Host ("Debloat status: " + $(if ($applied) { "APPLIED (backup: $backupFile)" } else { "NOT APPLIED (stock)" }))
    exit $(if ($applied) { 0 } else { 1 })
}

if ($Preview) {
    Write-Host "=== WinRust Debloat Preview (read-only, nothing modified) ==="
    Write-Host "`n[Services (12)]"
    foreach ($s in $services) {
        $info = Get-ServiceStartInfo $s.Name
        $cur = if ($info) { StartCodeToLabel $info.Start $info.Delayed } else { 'Not installed' }
        Write-Host ("  {0,-18} | Current={1,-20} | Target=Disabled  | {2}" -f $s.Name, $cur, $s.Desc)
    }
    Write-Host "`n[Registry Policies (23)]"
    foreach ($r in $regPolicies) {
        $info = Get-RegValueInfo $r.Path $r.Name
        $cur = if ($info.Existed) { "$($info.Value)" } else { '<absent>' }
        Write-Host ("  {0,-34} | Current={1,-10} | Target={2,-3} | {3}" -f $r.Name, $cur, $r.Value, $r.Desc)
    }
    Write-Host "`nRun with -Apply (as Admin) to apply & save full undo snapshot, or -Undo (as Admin) to restore."
    exit 0
}

if (-not (Test-IsAdmin)) {
    throw "Administrator privileges are required for -Apply or -Undo."
}

if ($Apply) {
    if (-not (Test-Path $backupDir)) {
        New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
    }
    if (Test-Path $backupFile) {
        Write-Host "Backup already exists at $backupFile (already applied). Run -Undo first if you want a fresh snapshot."
        exit 0
    }

    $svcBackups = @()
    foreach ($s in $services) {
        $info = Get-ServiceStartInfo $s.Name
        if ($info) { $svcBackups += $info }
    }

    $regBackups = @()
    foreach ($r in $regPolicies) {
        $regBackups += (Get-RegValueInfo $r.Path $r.Name)
    }

    $snapshot = [PSCustomObject]@{
        CreatedAt = (Get-Date).ToString('o')
        Services  = $svcBackups
        Registry  = $regBackups
    }
    $snapshot | ConvertTo-Json -Depth 5 | Set-Content -Path $backupFile -Encoding UTF8
    Write-Host "Saved full pre-debloat snapshot to $backupFile"

    $svcOk = 0
    foreach ($s in $services) {
        $info = Get-ServiceStartInfo $s.Name
        if (-not $info) { continue }
        try {
            Stop-Service -Name $s.Name -Force -ErrorAction SilentlyContinue
            & sc.exe config $s.Name start= disabled | Out-Null
            if ($LASTEXITCODE -eq 0) { $svcOk++ }
        } catch {
            Write-Warning "Failed disabling service $($s.Name): $($_.Exception.Message)"
        }
    }

    $regOk = 0
    foreach ($r in $regPolicies) {
        try {
            if (-not (Test-Path $r.Path)) {
                New-Item -Path $r.Path -Force | Out-Null
            }
            Set-ItemProperty -Path $r.Path -Name $r.Name -Value ([int]$r.Value) -Type DWord -Force
            $regOk++
        } catch {
            Write-Warning "Failed setting $($r.Path)\$($r.Name): $($_.Exception.Message)"
        }
    }

    Write-Host "Debloat applied: $svcOk/$($svcBackups.Count) services disabled, $regOk/$($regPolicies.Count) policies set."
    Write-Host "To completely revert: powershell -NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Undo"
    exit 0
}

if ($Undo) {
    if (-not (Test-Path $backupFile)) {
        Write-Host "No backup found at $backupFile. Nothing to undo."
        exit 0
    }

    $snapshot = Get-Content -Path $backupFile -Raw -Encoding UTF8 | ConvertFrom-Json

    $svcRestored = 0
    foreach ($sb in $snapshot.Services) {
        if (-not (Test-Path "HKLM:\SYSTEM\CurrentControlSet\Services\$($sb.Name)")) { continue }
        try {
            $mode = switch ([int]$sb.Start) {
                2 { if ([int]$sb.Delayed -eq 1) { 'delayed-auto' } else { 'auto' } }
                3 { 'demand' }
                4 { 'disabled' }
                default { 'demand' }
            }
            & sc.exe config $sb.Name start= $mode | Out-Null
            if ([int]$sb.Start -eq 2) {
                Start-Service -Name $sb.Name -ErrorAction SilentlyContinue
            }
            $svcRestored++
        } catch {
            Write-Warning "Failed restoring service $($sb.Name): $($_.Exception.Message)"
        }
    }

    $regRestored = 0
    foreach ($rb in $snapshot.Registry) {
        try {
            if ($rb.Existed) {
                if (-not (Test-Path $rb.Path)) {
                    New-Item -Path $rb.Path -Force | Out-Null
                }
                $vk = if ($rb.Kind) { $rb.Kind } else { 'DWord' }
                Set-ItemProperty -Path $rb.Path -Name $rb.Name -Value $rb.Value -Type $vk -Force
            } else {
                if (Test-Path $rb.Path) {
                    Remove-ItemProperty -Path $rb.Path -Name $rb.Name -ErrorAction SilentlyContinue
                }
            }
            $regRestored++
        } catch {
            Write-Warning "Failed restoring $($rb.Path)\$($rb.Name): $($_.Exception.Message)"
        }
    }

    Remove-Item -Path $backupFile -Force
    Write-Host "Debloat reverted cleanly: $svcRestored services restored, $regRestored registry values restored, backup cleared."
    exit 0
}
