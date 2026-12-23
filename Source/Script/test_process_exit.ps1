# Checks that Project64 never stays running: after a normal close, a stuck
# close, a crash, or a forgotten unattended test copy. Also that a new copy
# clears away an older one stuck with no window.
# Usage: test_process_exit.ps1 <folder with Project64.exe>
param([Parameter(Mandatory = $true)][string]$Folder)

$Exe = Join-Path (Resolve-Path $Folder) "Project64.exe"
$Log = Join-Path (Split-Path $Exe) "Logs\netplay-events.log"
$script:Failures = 0

function Start-Copy([hashtable]$Switches) {
    foreach ($Name in $Switches.Keys) { Set-Item "env:$Name" $Switches[$Name] }
    $Copy = Start-Process $Exe -PassThru
    $null = $Copy.Handle # keeps the exit code readable
    foreach ($Name in $Switches.Keys) { Remove-Item "env:$Name" }
    return $Copy
}

function Wait-Window($Copy) {
    for ($i = 0; $i -lt 40 -and -not $Copy.HasExited; $i++) {
        $Copy.Refresh()
        if ($Copy.MainWindowHandle -ne 0) { return $true }
        Start-Sleep -Milliseconds 500
    }
    return $false
}

function Check([string]$Name, [bool]$Ok, [string]$Detail) {
    Write-Host ("{0}  {1}  {2}" -f $(if ($Ok) { "ok  " } else { "FAIL" }), $Name, $Detail)
    if (-not $Ok) { $script:Failures++ }
}

# True if it is gone in time; the log must have the wanted line
function Check-Gone([string]$Name, $Copy, [int]$Seconds, [string]$WantedLine) {
    $Watch = [Diagnostics.Stopwatch]::StartNew()
    $Gone = $Copy.WaitForExit($Seconds * 1000)
    $Took = [int]$Watch.Elapsed.TotalSeconds
    if (-not $Gone) { $Copy.Kill(); $Copy.WaitForExit() }
    $Last = if (Test-Path $Log) { (Get-Content $Log -Tail 1) } else { "(no log)" }
    $Noted = $WantedLine -eq "" -or $Last -match $WantedLine
    Check $Name ($Gone -and $Noted) "gone: $Gone after $Took s, exit code $($Copy.ExitCode), log: $Last"
}

$Copy = Start-Copy @{}
$Shown = Wait-Window $Copy
Start-Sleep 2
$null = $Copy.CloseMainWindow()
Check "start screen opens" $Shown ""
Check-Gone "normal close" $Copy 15 ""
Check "normal close exit code" ($Copy.ExitCode -eq 0) "$($Copy.ExitCode)"

$Copy = Start-Copy @{ PJ64_EXIT_TEST = "hang" }
$null = Wait-Window $Copy
Start-Sleep 2
$null = $Copy.CloseMainWindow()
Check-Gone "stuck close" $Copy 45 "closing got stuck"

Check-Gone "crash" (Start-Copy @{ PJ64_EXIT_TEST = "crash" }) 30 "app: crashed, code C0000005 at Project64.exe"
Check-Gone "abort" (Start-Copy @{ PJ64_EXIT_TEST = "abort" }) 30 "app: crashed, abort"
Check-Gone "forgotten test copy" (Start-Copy @{ PJ64_NETPLAY_AUTO = "host"; PJ64_NETPLAY_MAX_SECONDS = "5" }) 60 ""

$Old = Start-Copy @{ PJ64_EXIT_TEST = "leftover" }
Start-Sleep 2
$New = Start-Copy @{}
$Gone = $Old.WaitForExit(20000)
Check "leftover cleared by a new copy" ($Gone -and (Wait-Window $New)) "gone: $Gone"
if (-not $Gone) { $Old.Kill() }
# A copy with a window is never ended without asking
$Second = Start-Copy @{}
Start-Sleep 10
Check "open copy left alone" (-not $New.HasExited) ""
if (-not $Second.HasExited) { $Second.Kill() }
$null = $New.CloseMainWindow()
Check-Gone "close after that" $New 15 ""

$Left = @(Get-Process Project64 -ErrorAction SilentlyContinue)
Check "nothing left running" ($Left.Count -eq 0) "$($Left.Count) left"
if ($script:Failures -ne 0) { Write-Host "$($script:Failures) failed"; exit 1 }
