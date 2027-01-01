# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run by limited.ps1: opens the panel as the signed-in user, works its
# controls as a mouse would, and saves pictures of its own window only.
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
$p = Start-Process 'C:\Program Files\RkControl\RkControl.exe' -PassThru; Start-Sleep 4
$w = [A]::FindWindowW('RkControlWindow', 'RK3588 Control'); if ($w -eq [IntPtr]::Zero) { "no window; exited $($p.HasExited)"; return }
function S($what) { Start-Sleep 2; "$what | big $([A]::Item($w,201)) | gpu $([A]::Item($w,203)) | npu $([A]::Item($w,204)) | mode $([A]::Item($w,205))"; & C:\NovaTools\RkControl\clocks.ps1 }
[A]::Shot($w, 'C:\Users\Public\rkc-0.png')
[A]::Click($w, 101); S 'start'
[A]::Click($w, 200); S 'switch on'
[A]::Pick($w, 203, 6); [A]::Pick($w, 204, 1); [A]::Pick($w, 201, 3); S '900, 400, 1608'
[A]::Shot($w, 'C:\Users\Public\rkc-1.png')
[A]::Click($w, 206); S 'back to normal'
$p.CloseMainWindow() | Out-Null; $p.WaitForExit(5000)
