# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run by limited.ps1: Performance and the higher graphics speed, switched on in
# the panel's own window, as a user does it: 1000 MHz, 900 with older firmware. Leaves both on; perf900 is only
# the first half: load.ps1 -High 1 (GPU automatic) is the load.
$src = (Get-Content C:\NovaTools\RkControl\app.ps1 -Raw); Invoke-Expression ($src.Substring(0, $src.IndexOf('$p = Start-Process')))
$p = Start-Process 'C:\Program Files\RkControl\RkControl.exe' -PassThru; Start-Sleep 3
$w = [A]::FindWindowW('RkControlWindow', 'RK3588 Control'); if ($w -eq [IntPtr]::Zero) { 'no window'; return }
[A]::Click($w, 101)
function T($what) { Start-Sleep 2; "$what | mode $([A]::Item($w,205)) | gpu $([A]::Item($w,203))"; & C:\NovaTools\RkControl\clocks.ps1 }
[A]::Pick($w, 205, 2); T 'performance'
[A]::Click($w, 200); T 'higher speed on'
[A]::Shot($w, 'C:\Users\Public\rkc-900.png')
$p.CloseMainWindow() | Out-Null
