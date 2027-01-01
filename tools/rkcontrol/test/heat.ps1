# SPDX-License-Identifier: BSD-2-Clause-Patent
# The firmware's slowdown of a hot processor, without heating the board: its
# trip is lowered below the present temperature and put back. About 50 s.
# rkclock 1.0.0.9 and later take the request only after, as administrator:
#   reg add HKLM\SYSTEM\CurrentControlSet\Services\rkclock\Parameters /v TestTrip /t REG_DWORD /d 1 /f
# (no restart needed; delete the value afterwards).
$src = Get-Content (Join-Path $PSScriptRoot 'clocks.ps1') -Raw
Invoke-Expression ($src.Substring($src.IndexOf('Add-Type'), $src.IndexOf('function Show') - $src.IndexOf('Add-Type')))
function Row($what) {
    $f = (Get-Counter '\Processor Information(*)\Actual Frequency').CounterSamples | ? InstanceName -match '^0,\d' | sort InstanceName | % { [int]$_.CookedValue }
    $h = [RkClock]::Heat(); $m = [RkClock]::Status()[15..21] | % { [math]::Round($_ / 1000) }
    '{0,-16} allowed little {1} big {2} trip {3} C | sensors C {4} | MHz {5}' -f $what, $h[0], $h[1], $h[2], ($m -join ' '), ($f -join ' ')
}
foreach ($bad in 86, 29) { try { [RkClock]::Trip($bad); "NOT REFUSED: $bad" } catch { "refused: $bad C" } }
$cool = ([RkClock]::Status()[16..18] | measure -Minimum).Minimum / 1000
Row 'normal'
try {
    [RkClock]::Trip([Math]::Max(30, [int]$cool - 3)); foreach ($i in 1..5) { Row "a bit too hot $i" }
    [RkClock]::Trip([Math]::Max(30, [int]$cool - 13)); Start-Sleep 1; Row 'far too hot'
} finally { [RkClock]::Trip(85) }
foreach ($i in 1..9) { Start-Sleep 3; Row "cool again $i" }
