# SPDX-License-Identifier: BSD-2-Clause-Patent
# Reads, or walks through, rkclock's speeds. Ends with the defaults.
#   clocks.ps1          one reading
#   clocks.ps1 -Walk    every speed of both, two seconds each
#   clocks.ps1 -Gpu 900 -High 1 -Npu 0 -Seconds 60    one setting, watched
param([switch]$Walk, [int]$Gpu = -1, [int]$Npu = 300, [int]$High = 0, [int]$Seconds = 0, [switch]$Keep)
$ErrorActionPreference = 'Stop'
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class RkClock {
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] static extern int CM_Get_Device_Interface_ListW(ref Guid g, string id, char[] b, int n, int f);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(IntPtr h, uint c, int[] i, int il, int[] o, int ol, out int r, IntPtr v);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  static IntPtr Open() {
    Guid g = new Guid("3e0c5b7a-6d21-4f0e-9c55-7b1a2d94e6f3"); char[] b = new char[512];
    if (CM_Get_Device_Interface_ListW(ref g, null, b, 512, 0) != 0 || b[0] == 0) throw new Exception("no clock device");
    IntPtr h = CreateFileW(new string(b, 0, Array.IndexOf(b, '\0')), 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h == new IntPtr(-1)) throw new Exception("open: " + Marshal.GetLastWin32Error());
    return h;
  }
  public static int[] Status() { IntPtr h = Open(); int[] o = new int[22]; int r; bool ok = DeviceIoControl(h, 0x226000, null, 0, o, 88, out r, IntPtr.Zero); int e = Marshal.GetLastWin32Error(); CloseHandle(h); if (!ok) throw new Exception("status: " + e); return o; }
  public static int[] Heat() { IntPtr h = Open(); int[] o = new int[3]; int r; bool ok = DeviceIoControl(h, 0x226008, null, 0, o, 12, out r, IntPtr.Zero); int e = Marshal.GetLastWin32Error(); CloseHandle(h); if (!ok) throw new Exception("heat: " + e); return o; }
  public static int[] Cpu() { IntPtr h = Open(); int[] o = new int[3]; int r; bool ok = DeviceIoControl(h, 0x226010, null, 0, o, 12, out r, IntPtr.Zero); int e = Marshal.GetLastWin32Error(); CloseHandle(h); if (!ok) throw new Exception("cpu: " + e); return o; }
  public static void Trip(int c) { IntPtr h = Open(); int r; bool ok = DeviceIoControl(h, 0x22A00C, new int[] { c }, 4, null, 0, out r, IntPtr.Zero); int e = Marshal.GetLastWin32Error(); CloseHandle(h); if (!ok) throw new Exception("trip: " + e); }
  public static void Set(int high, int gpu, int npu) { IntPtr h = Open(); int r; bool ok = DeviceIoControl(h, 0x22A004, new int[] { 16, high, gpu, npu }, 16, null, 0, out r, IntPtr.Zero); int e = Marshal.GetLastWin32Error(); CloseHandle(h); if (!ok) throw new Exception("set: " + e); }
}
'@
function Show($what) {
    $s = [RkClock]::Status()
    $f = { param($m) if ($m -le -1000000) { '-' } else { '{0:0}F' -f ($m * 0.0018 + 32) } }
    '{0,-10} GPU want {1} cap {2} set {3} now {4} MHz {5} uV {6} | NPU want {7} cap {8} set {9} now {10} MHz {11} uV {12} | high {13} back {14} offered {15}{16}' -f $what,
        $s[4], $s[5], $s[6], $s[7], $s[8], (& $f $s[20]), $s[10], $s[11], $s[12], $s[13], $s[14], (& $f $s[21]), $s[1], $s[2], $s[3], $s[9]
}
Show 'start'
try {
    if ($Walk) {
        foreach ($m in 300, 400, 600, 750, 800, 900, 1000, 300, 900, 750) { [RkClock]::Set(1, $m, 300); Start-Sleep 2; Show "GPU $m" }
        foreach ($m in 300, 400, 600, 750, 300) { [RkClock]::Set(1, 0, $m); Start-Sleep 2; Show "NPU $m" }
        foreach ($bad in @(@(0, 1000, 0), @(1, 700, 0), @(1, 0, 800), @(2, 0, 0))) {
            try { [RkClock]::Set($bad[0], $bad[1], $bad[2]); "NOT REFUSED: $bad" } catch { "refused: $bad" }
        }
    } elseif ($Gpu -ge 0) {
        [RkClock]::Set($High, $Gpu, $Npu)
        for ($t = 0; $t -le $Seconds; $t += 5) { Show "$t s"; if ($t -lt $Seconds) { Start-Sleep 5 } }
    }
} finally { if (($Walk -or $Gpu -ge 0) -and -not $Keep) { [RkClock]::Set(0, 0, 300); Start-Sleep 1; Show 'end' } }
