# SPDX-License-Identifier: BSD-2-Clause-Patent
# The chip's own count of each cluster's clock next to a timed loop (cpuclk.exe,
# one core at a time) and Windows' number, at several limits of the big cores.
# In balanced; one core busy, about 35 seconds. Ends without a limit.
param([string]$Loop = "$(Split-Path $MyInvocation.MyCommand.Path)\cpuclk.exe")
$here = Split-Path $MyInvocation.MyCommand.Path
& "$here\clocks.ps1" | Out-Null
$k = 'HKLM:\SYSTEM\CurrentControlSet\Control\Power\User\PowerSchemes'
function Limit($mhz) { powercfg /setacvalueindex scheme_current $proc $max $mhz; powercfg /setactive scheme_current; Start-Sleep -Milliseconds 700 }
$proc = '54533251-82be-4824-96c1-47b60b740d00'; $max = '75b0ae3f-bce0-45a7-8c89-c9611c25e101'
try {
    foreach ($m in 0, 2208, 2016, 1800, 1608, 1416) {
        Limit $m
        $o = "$env:TEMP\cpunow.txt"; $p = Start-Process $Loop -PassThru -WindowStyle Hidden -RedirectStandardOutput $o
        $top = 0, 0, 0
        while (-not $p.HasExited) { $c = [RkClock]::Cpu(); 0..2 | % { if ($c[$_] -gt $top[$_]) { $top[$_] = $c[$_] } }; Start-Sleep -Milliseconds 20 }
        $t = Get-Content $o | % { if ($_ -match '^core ([046]): +(\d+)') { $Matches[2] } }
        "limit $m | chip, highest: $($top -join ' ') | timed, cores 0 4 6: $($t -join ' ')"
    }
} finally { Limit 0; Remove-Item $o -ErrorAction SilentlyContinue }
