# SPDX-License-Identifier: BSD-2-Clause-Patent
# Every core but the first at work for up to 45 s: temperatures and speeds, stopped at 194 F.
# The load runs below normal priority and each thread ends itself on its own
# clock, so it can neither starve Windows nor outlive a reading that hangs.
# (The first version ran at High priority and was stopped only after a counter
# read: the counter's service got no core, and the Nova hung on 2026-12-23.)
param([ValidateRange(5, 45)][int]$Seconds = 45)
Add-Type 'using System; using System.Diagnostics; using System.Threading; using System.Runtime.InteropServices; public static class Q { [DllImport("kernel32.dll")] static extern IntPtr GetCurrentThread(); [DllImport("kernel32.dll")] static extern UIntPtr SetThreadAffinityMask(IntPtr h, UIntPtr m); static volatile bool s; public static void Go(int seconds) { s = false; Stopwatch w = Stopwatch.StartNew(); for (int c = 1; c < Environment.ProcessorCount; c++) { int k = c; Thread t = new Thread(() => { SetThreadAffinityMask(GetCurrentThread(), (UIntPtr)(1u << k)); double x = 1; while (!s && w.ElapsedMilliseconds < seconds * 1000L) for (int i = 0; i < 1000000; i++) x = x * 1.0000001 + 0.5; }); t.IsBackground = true; t.Priority = ThreadPriority.BelowNormal; t.Start(); } } public static void Stop() { s = true; } }'
function Z { (Get-Counter '\Thermal Zone Information(*)\High Precision Temperature').CounterSamples | sort InstanceName | % { [math]::Round(($_.CookedValue / 10 - 273.15) * 1.8 + 32) } }
'zones chip, big, big, little, centre, GPU, NPU in F'; "rest $((Z) -join ' ')"
$end = (Get-Date).AddSeconds($Seconds - 3)
[Q]::Go($Seconds)
try { while ((Get-Date) -lt $end) { Start-Sleep 3; $z = Z; $f = (Get-Counter '\Processor Information(*)\Actual Frequency').CounterSamples | ? InstanceName -match '^0,\d' | sort InstanceName | % { [int]$_.CookedValue }; "$($z -join ' ')  MHz $($f -join ' ')"; if (($z | measure -Max).Maximum -ge 194) { 'stopped: hot'; break } } } finally { [Q]::Stop() }
