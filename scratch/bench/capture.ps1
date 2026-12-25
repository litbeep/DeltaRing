# Saves a picture of each bench instance's game window (PrintWindow, so nothing on the visible desktop is captured).
# Window handles only work on the desktop that owns them, so the script re-runs itself on the hidden desktop.
param([Parameter(Mandatory)] [string]$Out, [string]$Tag = 'shot', [string]$OnDesktopLog = '')
$ErrorActionPreference = 'Stop'

if (-not $OnDesktopLog) {
    . (Join-Path $PSScriptRoot 'hidden-desktop.ps1')
    New-Item -ItemType Directory -Force $Out | Out-Null
    $log = Join-Path ([IO.Path]::GetTempPath()) "dr_capture_$PID.txt"
    $line = '"{0}" -NoProfile -ExecutionPolicy Bypass -File "{1}" -Out "{2}" -Tag "{3}" -OnDesktopLog "{4}"' -f (Get-Process -Id $PID).Path, $PSCommandPath, $Out, $Tag, $log
    $procId = Start-OnHiddenDesktop -CommandLine $line -WorkDir $PSScriptRoot
    Wait-Process -Id $procId -Timeout 30 -ErrorAction SilentlyContinue
    if (Test-Path $log) { Get-Content $log; Remove-Item $log -Force } else { throw 'The capture helper wrote nothing.' }
    return
}
try {
    Add-Type -AssemblyName System.Drawing
    Add-Type @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class DrCap {
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint f);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool EnumWindows(EP cb, IntPtr l);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
  [DllImport("user32.dll")] static extern int GetClassName(IntPtr h, StringBuilder b, int m);
  public struct RECT { public int L, T, R, B; }
  delegate bool EP(IntPtr h, IntPtr l);
  public static IntPtr Find(uint pid) { IntPtr f = IntPtr.Zero; EnumWindows((h,l)=>{ uint p; GetWindowThreadProcessId(h, out p); if (p!=pid) return true; var sb=new StringBuilder(256); GetClassName(h,sb,256); if (sb.ToString()=="UnrealWindow"){f=h;return false;} return true;}, IntPtr.Zero); return f; }
}
"@
    $lines = foreach ($s in (Get-Content -Raw (Join-Path $PSScriptRoot 'state.json') | ConvertFrom-Json)) {
        $h = [DrCap]::Find([uint32]$s.Pid)
        if ($h -eq [IntPtr]::Zero) { "instance $($s.Index): no window"; continue }
        $r = New-Object DrCap+RECT; [void][DrCap]::GetClientRect($h, [ref]$r)
        $w = $r.R - $r.L; $ht = $r.B - $r.T
        if ($w -le 0 -or $ht -le 0) { "instance $($s.Index): empty window"; continue }
        $bmp = New-Object System.Drawing.Bitmap $w, $ht
        $g = [System.Drawing.Graphics]::FromImage($bmp); $hdc = $g.GetHdc()
        $ok = [DrCap]::PrintWindow($h, $hdc, 3)   # PW_CLIENTONLY | PW_RENDERFULLCONTENT
        $g.ReleaseHdc($hdc); $g.Dispose()
        $f = Join-Path $Out "$Tag-$($s.Index).png"; $bmp.Save($f, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
        "$f ${w}x$ht ok=$ok"
    }
    $lines | Set-Content $OnDesktopLog
} catch { "ERROR $_" | Set-Content $OnDesktopLog }
