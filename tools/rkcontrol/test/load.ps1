# SPDX-License-Identifier: BSD-2-Clause-Patent
# vkperf's heavy scene at one graphics speed: frames a second, clock, supply, heat.
param([int]$Gpu = 0, [int]$High = 0, [int]$Seconds = 15, [string]$Bench = 'C:\NovaTools\Test1\pkg14\tests-vk\vkperf.exe')
$here = Split-Path $MyInvocation.MyCommand.Path; $o = "$env:TEMP\rkc-load.txt"
$p = Start-Process $Bench -PassThru -WindowStyle Hidden -RedirectStandardOutput $o -RedirectStandardError "$o.err"
try { & "$here\clocks.ps1" -Gpu $Gpu -High $High -Seconds $Seconds } finally { if (-not $p.HasExited) { Stop-Process $p -Force; Start-Sleep 1 } }
'fps ' + ((Get-Content $o | Where-Object { $_ -match '^\d+,\d+,' } | Select-Object -Skip 2 | ForEach-Object { ($_ -split ',')[2] }) -join ' ')
Remove-Item $o, "$o.err" -ErrorAction SilentlyContinue
