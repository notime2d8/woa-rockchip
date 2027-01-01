# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run by limited.ps1: the three profiles, picked in the panel's own window. The
# cores' speeds at rest from Windows' counter, and what a below-normal load of
# 1 s on one little and one big core reaches.
param([switch]$FromWindows, [switch]$Little)
$src = (Get-Content C:\NovaTools\RkControl\app.ps1 -Raw); Invoke-Expression ($src.Substring(0, $src.IndexOf('$p = Start-Process')))
Add-Type 'using System; using System.Diagnostics; using System.Threading; using System.Runtime.InteropServices; public static class C { [DllImport("kernel32.dll")] static extern IntPtr GetCurrentThread(); [DllImport("kernel32.dll")] static extern UIntPtr SetThreadAffinityMask(IntPtr h, UIntPtr m); public static double Rate(int cpu) { double best = 0; Thread t = new Thread(() => { SetThreadAffinityMask(GetCurrentThread(), (UIntPtr)(1u << cpu)); Stopwatch all = Stopwatch.StartNew(); ulong x = 1; while (all.ElapsedMilliseconds < 1000) { Stopwatch w = Stopwatch.StartNew(); for (int i = 0; i < 2000000; i++) x = x * 6364136223846793005UL + 1; best = Math.Max(best, 2 / w.Elapsed.TotalSeconds); } if (x == 0) best = 0; }); t.Priority = ThreadPriority.BelowNormal; t.Start(); t.Join(); return best; } }'
$src = Get-Content C:\NovaTools\RkControl\clocks.ps1 -Raw; Invoke-Expression ($src.Substring($src.IndexOf('Add-Type'), $src.IndexOf('function Show') - $src.IndexOf('Add-Type')))
$p = Start-Process 'C:\Program Files\RkControl\RkControl.exe' -PassThru; Start-Sleep 3
$w = [A]::FindWindowW('RkControlWindow', 'RK3588 Control'); if ($w -eq [IntPtr]::Zero) { 'no window'; return }
[A]::Click($w, 101)
function M($what) {
    Start-Sleep 1
    $c = (Get-Counter '\Processor Information(*)\Actual Frequency').CounterSamples | ? { $_.InstanceName -match '^0,\d' } | sort InstanceName | % { [int]$_.CookedValue }
    '{0,-22} rest MHz {1} | busy M/s little {2:0} big {3:0} | GPU {4} MHz' -f $what, ($c -join ' '), [C]::Rate(1), [C]::Rate(5), [RkClock]::Status()[7]
}
if ($Little) {    # every limit of the little cores: 1008, 1200, 1416, 1608; the counter while both kinds are busy
    [A]::Pick($w, 205, 2)
    foreach ($i in 1..4) { [A]::Pick($w, 202, $i); M "little limit $i" }
} elseif (-not $FromWindows) {
M 'balanced'
[A]::Pick($w, 205, 0); M 'powersave'
[A]::Pick($w, 205, 2); M 'performance'; [A]::Shot($w, 'C:\Users\Public\rkc-2.png')
[A]::Pick($w, 201, 3); M 'performance, big 1608'
[A]::Pick($w, 205, 0); M 'powersave, big 1608'
} else {
# As Windows' own Settings does it, without the panel: the driver has to notice.
Add-Type 'using System; using System.Runtime.InteropServices; public static class O { [DllImport("powrprof.dll")] public static extern uint PowerSetActiveOverlayScheme(ref Guid g); }'
$g = [Guid]'ded574b5-45a0-4f42-8737-46345c09c238'; [O]::PowerSetActiveOverlayScheme([ref]$g) | Out-Null; Start-Sleep 2; M 'Windows: performance'
$g = [Guid]'961cc777-2547-4f9d-8174-7d86181b8a7a'; [O]::PowerSetActiveOverlayScheme([ref]$g) | Out-Null; Start-Sleep 2; M 'Windows: efficiency'
[A]::Pick($w, 201, 3); M 'efficiency, big 1608'
}
[A]::Click($w, 206); M 'back to normal'
$p.CloseMainWindow() | Out-Null
