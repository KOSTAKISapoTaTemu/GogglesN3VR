# SPDX-License-Identifier: GPL-3.0-or-later
<#
Swaps in a downloaded N3Hub after the app has closed (src/openn3display/update.py).

The app writes a job file and starts this script, detached and hidden. The script:
  1. writes "ready", then waits up to wait_timeout s for the old app's processes to end;
  2. stops adb.exe started from inside the app folder (never any other adb);
  3. renames <app> to <app>.prev and <app>.new to <app>, retrying while files are in use,
     and puts <app>.prev back if the second rename fails;
  4. starts the new app and waits for its "healthy" file (written once its window is drawn).
     If the new app ends first, or doesn't answer in health_timeout s, it moves the new app
     to <app>.failed, puts <app>.prev back and starts the old app;
  5. writes result.json for the app to show on its next start.
mode "recover" only moves <app>.prev back to an empty <app> and starts it.
Windows PowerShell 5.1. Paths are used literally: brackets and spaces are fine.
#>
param([Parameter(Mandatory = $true)][string]$Job)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$Utf8 = New-Object System.Text.UTF8Encoding($false)
$J = [System.IO.File]::ReadAllText($Job, $Utf8) | ConvertFrom-Json

function Get-Opt([string]$Name, $Default) {
    if ($J.PSObject.Properties.Name -contains $Name -and $null -ne $J.$Name) { return $J.$Name }
    return $Default
}

$State = [string]$J.state_dir
$Mode = [string](Get-Opt 'mode' 'update')
$Kind = [string]$J.kind
$Target = [string]$J.target
$New = [string]$J.new
$Prev = [string]$J.prev
$Failed = [string]$J.failed
$Exe = [string]$J.exe
$OldExe = [string](Get-Opt 'old_exe' $Exe)
$Version = [string]$J.version
$OldVersion = [string](Get-Opt 'old_version' '')
$Pids = @(Get-Opt 'pids' @())
$PidNames = @(Get-Opt 'pid_names' @())
$WaitTimeout = [int](Get-Opt 'wait_timeout' 60)
$HealthTimeout = [int](Get-Opt 'health_timeout' 180)
$Retries = [int](Get-Opt 'retries' 40)
$RetryMs = [int](Get-Opt 'retry_ms' 500)

$LogPath = [System.IO.Path]::Combine($State, 'swap.log')
$HealthyPath = [System.IO.Path]::Combine($State, 'healthy')

function Write-Log([string]$Text) {
    $line = '{0} {1}{2}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff'), $Text, [Environment]::NewLine
    try { [System.IO.File]::AppendAllText($LogPath, $line, $Utf8) } catch { }
}

function Write-Result([string]$Status, [string]$Message) {
    $data = [ordered]@{
        status      = $Status
        version     = $Version
        old_version = $OldVersion
        message     = $Message
        time        = (Get-Date).ToString('o')
    }
    $path = [System.IO.Path]::Combine($State, 'result.json')
    $tmp = $path + '.tmp'
    [System.IO.File]::WriteAllText($tmp, ($data | ConvertTo-Json), $Utf8)
    if ([System.IO.File]::Exists($path)) { [System.IO.File]::Delete($path) }
    [System.IO.File]::Move($tmp, $path)
    Write-Log "Result: $Status. $Message"
}

function Test-Exists([string]$Path) {
    return ([System.IO.Directory]::Exists($Path) -or [System.IO.File]::Exists($Path))
}

function Test-Alive([int]$Id) {
    $p = Get-Process -Id $Id -ErrorAction SilentlyContinue
    if (-not $p) { return $false }
    # A number that Windows gave to another program since is not the app any more.
    if ($PidNames.Count -gt 0 -and -not ($PidNames -contains $p.ProcessName)) { return $false }
    try { return (-not $p.HasExited) } catch { return $true }  # can't tell: keep waiting
}

function Wait-AppExit {
    $deadline = (Get-Date).AddSeconds($WaitTimeout)
    while ((Get-Date) -lt $deadline) {
        $alive = @($Pids | Where-Object { Test-Alive ([int]$_) })
        if ($alive.Count -eq 0) { return $true }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

function Stop-OwnAdb([string]$Root) {
    # Only adb.exe from inside the app folder: an adb from Android Studio or the SDK is left alone.
    $prefix = $Root.TrimEnd('\') + '\'
    foreach ($p in @(Get-Process -Name 'adb' -ErrorAction SilentlyContinue)) {
        $path = $null
        try { $path = $p.Path } catch { }
        if ($path -and $path.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
            Write-Log "Stopping $path (PID $($p.Id))."
            try { $p.Kill(); [void]$p.WaitForExit(5000) } catch { Write-Log "Could not stop PID $($p.Id): $($_.Exception.Message)" }
        }
    }
}

function Move-WithRetry([string]$From, [string]$To) {
    for ($i = 1; $i -le $Retries; $i++) {
        try {
            if ([System.IO.Directory]::Exists($From)) { [System.IO.Directory]::Move($From, $To) }
            else { [System.IO.File]::Move($From, $To) }
            Write-Log "Moved $From -> $To."
            return $true
        } catch {
            Write-Log "Moving $From -> $To failed (try $i of $Retries): $($_.Exception.Message)"
            if ($i -lt $Retries) { Start-Sleep -Milliseconds $RetryMs }
        }
    }
    return $false
}

function Start-App([string]$Path) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Path
    $psi.WorkingDirectory = $env:USERPROFILE
    $psi.UseShellExecute = $false
    $psi.EnvironmentVariables['PYINSTALLER_RESET_ENVIRONMENT'] = '1'
    Write-Log "Starting $Path."
    return [System.Diagnostics.Process]::Start($psi)
}

function Start-AppQuietly([string]$Path) {
    try { [void](Start-App $Path) } catch { Write-Log "Could not start $Path`: $($_.Exception.Message)" }
}

function Test-Healthy {
    if (-not [System.IO.File]::Exists($HealthyPath)) { return $false }
    try { return ([System.IO.File]::ReadAllText($HealthyPath).Trim() -eq $Version) } catch { return $false }
}

function Wait-Healthy($Proc) {
    $deadline = (Get-Date).AddSeconds($HealthTimeout)
    while ((Get-Date) -lt $deadline) {
        if (Test-Healthy) { return 'healthy' }
        if ($Proc.HasExited) {
            Start-Sleep -Milliseconds 300
            if (Test-Healthy) { return 'healthy' }
            return 'exited'
        }
        Start-Sleep -Milliseconds 250
    }
    return 'timeout'
}

function Stop-Tree($Proc) {
    if ($Proc.HasExited) { return }
    Write-Log "Stopping the new app (PID $($Proc.Id))."
    # A single-file app is a starter with the app as its child: end both.
    # No 2>&1: with ErrorActionPreference Stop, PowerShell 5.1 would turn taskkill's stderr into an error.
    $null = & "$env:SystemRoot\System32\taskkill.exe" /PID $Proc.Id /T /F
    [void]$Proc.WaitForExit(10000)
}

function Undo-Swap([string]$Why) {
    if ($Kind -eq 'portable') { Stop-OwnAdb $Target }
    if (Test-Exists $Failed) {
        try {
            if ([System.IO.Directory]::Exists($Failed)) { [System.IO.Directory]::Delete($Failed, $true) }
            else { [System.IO.File]::Delete($Failed) }
        } catch { Write-Log "Could not remove the earlier $Failed`: $($_.Exception.Message)" }
    }
    if (-not (Move-WithRetry $Target $Failed)) {
        Write-Result 'failed' "$Why The new version is still in use, so the old one couldn't be put back. It is in $Prev."
        return
    }
    if (-not (Move-WithRetry $Prev $Target)) {
        if (Move-WithRetry $Failed $Target) {
            Write-Result 'failed' "$Why The old version couldn't be put back; it is in $Prev."
        } else {
            Write-Result 'failed' "$Why Neither version could be put back. The old one is in $Prev, the new one in $Failed."
        }
        return
    }
    Write-Result 'rolled_back' $Why
    Start-AppQuietly $OldExe
}

try {
    [System.IO.File]::WriteAllText([System.IO.Path]::Combine($State, 'ready'), "$PID", $Utf8)
    Write-Log "Helper started ($Mode, $Kind): $Target, version $OldVersion -> $Version."

    if (-not (Wait-AppExit)) {
        Write-Result 'failed' "The app didn't close within $WaitTimeout s. Nothing was changed."
        exit 1
    }

    if ($Mode -eq 'recover') {
        if (Test-Exists $Target) { Write-Result 'failed' "$Target is there again. Nothing was moved."; exit 1 }
        if (-not (Move-WithRetry $Prev $Target)) { Write-Result 'failed' "$Prev couldn't be moved back."; exit 1 }
        Write-Result 'recovered' "The app is back in $Target."
        Start-AppQuietly $Exe
        exit 0
    }

    if (-not (Test-Exists $New)) { Write-Result 'failed' 'The new version is missing. Nothing was changed.'; Start-AppQuietly $OldExe; exit 1 }
    if (Test-Exists $Prev) { Write-Result 'failed' "$Prev is in the way. Nothing was changed."; Start-AppQuietly $OldExe; exit 1 }
    if ($Kind -eq 'portable') { Stop-OwnAdb $Target }

    if (-not (Move-WithRetry $Target $Prev)) {
        Write-Result 'failed' 'Files in the app folder stayed in use. Nothing was changed.'
        Start-AppQuietly $OldExe
        exit 1
    }
    if (-not (Move-WithRetry $New $Target)) {
        if (Move-WithRetry $Prev $Target) {
            Write-Result 'failed' 'The new version could not be moved into place. Nothing was changed.'
            Start-AppQuietly $OldExe
        } else {
            Write-Result 'failed' "The new version could not be moved into place, and the old one is in $Prev."
        }
        exit 1
    }

    if ([System.IO.File]::Exists($HealthyPath)) { [System.IO.File]::Delete($HealthyPath) }
    $proc = $null
    try { $proc = Start-App $Exe } catch { Write-Log "Could not start the new app: $($_.Exception.Message)" }
    # Not $state: PowerShell names ignore case, and $State is the state folder.
    $outcome = if ($proc) { Wait-Healthy $proc } else { 'exited' }
    if ($outcome -eq 'healthy') {
        Write-Result 'updated' "Version $Version is running. The previous version is kept in $Prev."
        exit 0
    }
    if ($outcome -eq 'timeout') {
        Stop-Tree $proc
        Undo-Swap "Version $Version didn't open its window within $HealthTimeout s."
    } else {
        if ($proc) { [void]$proc.WaitForExit(10000) }
        Undo-Swap "Version $Version closed before its window opened."
    }
    exit 1
} catch {
    Write-Log "Error: $($_.Exception.Message)"
    if ($Mode -ne 'recover' -and -not (Test-Exists $Target) -and (Test-Exists $Prev)) {
        if (Move-WithRetry $Prev $Target) { Start-AppQuietly $OldExe }
    }
    try { Write-Result 'failed' "The update helper stopped: $($_.Exception.Message)" } catch { }
    exit 1
} finally {
    try { if ([System.IO.File]::Exists($Job)) { [System.IO.File]::Delete($Job) } } catch { }
    Write-Log "Helper finished."
}
