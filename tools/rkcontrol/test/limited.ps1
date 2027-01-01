# SPDX-License-Identifier: BSD-2-Clause-Patent
# Runs one command as the signed-in user without administrator rights and
# shows what it printed: what the panel itself may do.
param([Parameter(Mandatory=$true)][string]$Command)
$dir = 'C:\Users\Public\rkc'; New-Item -ItemType Directory $dir -Force | Out-Null
$user = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $user) { throw 'nobody is signed in' }
"& { $Command } *>&1 | Out-File '$dir\out.txt'; 'done' | Out-File '$dir\done.txt'" | Set-Content "$dir\run.ps1"
Remove-Item "$dir\out.txt", "$dir\done.txt" -ErrorAction SilentlyContinue
$a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File $dir\run.ps1"
$p = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
Register-ScheduledTask rkc-limited -Action $a -Principal $p -Force | Out-Null
try { Start-ScheduledTask rkc-limited; for ($i = 0; $i -lt 50 -and -not (Test-Path "$dir\done.txt"); $i++) { Start-Sleep 1 }; Get-Content "$dir\out.txt" }
finally { Unregister-ScheduledTask rkc-limited -Confirm:$false; Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue }
