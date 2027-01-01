# SPDX-License-Identifier: BSD-2-Clause-Patent
# Installs RK3588 Control and its clock driver, or takes both off again.
#   Install-RkControl.ps1             (as administrator)
#   Install-RkControl.ps1 -Remove
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:ProgramFiles 'RkControl'
# In the start menu and on everyone's desktop.
$links = @((Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\RK3588 Control.lnk'),
           (Join-Path ([Environment]::GetFolderPath('CommonDesktopDirectory')) 'RK3588 Control.lnk'))
$id = 'ACPI\RKCP0C10'

function Get-Package { Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'rkclock.inf' } }

Get-Process RkControl -ErrorAction SilentlyContinue | Stop-Process -Force
if ($Remove) {
    $exe = Join-Path $dir 'RkControl.exe'
    if (Test-Path $exe) { Start-Process $exe '--profiles-off' -Wait }
    $sub = '54533251-82be-4824-96c1-47b60b740d00'
    foreach ($s in '75b0ae3f-bce0-45a7-8c89-c9611c25e100', '75b0ae3f-bce0-45a7-8c89-c9611c25e101') {
        foreach ($plan in (powercfg /list | Select-String '[0-9a-f-]{36}').Matches.Value) {
            powercfg /setacvalueindex $plan $sub $s 0
            powercfg /setdcvalueindex $plan $sub $s 0
        }
    }
    powercfg /setactive scheme_current
    foreach ($p in Get-Package) { pnputil /delete-driver $p.Driver /uninstall | Out-Host }
    Remove-Item ($links + $dir) -Recurse -Force -ErrorAction SilentlyContinue
    'Removed.'
    return
}

$here = $PSScriptRoot
pnputil /add-driver (Join-Path $here 'rkclock.inf') /install | Out-Host
if ($LASTEXITCODE -notin 0, 259, 3010) { throw "pnputil: $LASTEXITCODE" }
New-Item -ItemType Directory $dir -Force | Out-Null
Copy-Item (Join-Path $here 'RkControl.exe'), (Join-Path $here 'LICENSE') $dir -Force
$setup = Start-Process (Join-Path $dir 'RkControl.exe') '--profiles-on' -Wait -PassThru
if ($setup.ExitCode) { 'The Powersave and Performance profiles could not be set up.' }
$shell = New-Object -ComObject WScript.Shell
foreach ($link in $links) {
    $s = $shell.CreateShortcut($link)
    $s.TargetPath = Join-Path $dir 'RkControl.exe'
    $s.Description = 'Speeds and temperatures of this computer'
    $s.Save()
}
$dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object InstanceId -like "$id*"
if ($dev) { "Clock device: $($dev.Status)" } else { 'This firmware has no clock control: only the processor speeds can be set.' }
