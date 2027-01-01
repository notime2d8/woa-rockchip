# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run by limited.ps1: the Graphics and Help pages as the signed-in user, with
# pictures of the panel's own window only. Nothing is saved: Apply asks Windows.
# Expects a setting for rkctest.exe (graphics.ps1 makes it).
Add-Type -ReferencedAssemblies System.Drawing @'
using System; using System.Drawing; using System.Runtime.InteropServices;
public static class A {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, int m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r); struct R { public int a, b, c, d; }
  public static void Click(IntPtr w, int id) { SendMessageW(GetDlgItem(w, id), 0xF5, IntPtr.Zero, IntPtr.Zero); }
  public static void Pick(IntPtr w, int id, int i) { IntPtr c = GetDlgItem(w, id); SendMessageW(c, 0x14E, (IntPtr)i, IntPtr.Zero); SendMessageW(w, 0x111, (IntPtr)(id | 9 << 16), c); }
  public static string Item(IntPtr w, int id) { IntPtr c = GetDlgItem(w, id); int i = (int)SendMessageW(c, 0x147, IntPtr.Zero, IntPtr.Zero); IntPtr b = Marshal.AllocHGlobal(200); SendMessageW(c, 0x148, (IntPtr)i, b); string s = Marshal.PtrToStringUni(b); Marshal.FreeHGlobal(b); return s + " of " + SendMessageW(c, 0x146, IntPtr.Zero, IntPtr.Zero); }
  public static void Shot(IntPtr w, string p) { R r; GetWindowRect(w, out r); using (Bitmap b = new Bitmap(r.c - r.a, r.d - r.b)) { using (Graphics g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(w, dc, 2); g.ReleaseHdc(dc); } b.Save(p); } }
}
'@
$x = 'C:\Program Files\RkControl\RkControl.exe'
$n = Start-Process $x '--graphics-set "|PAN_GS=0"' -Wait -PassThru; "without administrator rights: exit $($n.ExitCode) (1: Windows refused)"
$p = Start-Process $x -PassThru; Start-Sleep 3
$w = [A]::FindWindowW('RkControlWindow', 'RK3588 Control'); if ($w -eq [IntPtr]::Zero) { "no window; exited $($p.HasExited)"; return }
[A]::Click($w, 101); Start-Sleep 1; "speeds: gpu $([A]::Item($w,203)) | npu $([A]::Item($w,204)) | mode $([A]::Item($w,205))"
[A]::Click($w, 102); Start-Sleep 1
"program: $([A]::Item($w,500))"; "all: " + ((504..508 | ForEach-Object { [A]::Item($w, $_) }) -join ' | ')
$count = [int](([A]::Item($w, 500)) -split ' of ')[-1]
for ($i = 1; $i -lt $count; $i++) { [A]::Pick($w, 500, $i); Start-Sleep -Milliseconds 300; if ([A]::Item($w, 500) -like 'rkctest.exe*') { break } }
"program: $([A]::Item($w,500))"; "own: " + ((504..508 | ForEach-Object { [A]::Item($w, $_) }) -join ' | ')
[A]::Shot($w, 'C:\Users\Public\rkc-graphics.png')
[A]::Click($w, 104); Start-Sleep 1; [A]::Shot($w, 'C:\Users\Public\rkc-help.png')
$p.CloseMainWindow() | Out-Null; "closed: $($p.WaitForExit(5000))"
