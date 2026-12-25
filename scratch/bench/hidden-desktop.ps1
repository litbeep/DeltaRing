# Dot-source helper: run programs on a Windows desktop that is never shown, so their windows can't take the keyboard
# focus or mouse from whoever is using the PC. Adapted from IronBlight-MP scripts/hidden-desktop.ps1.
# A new process inherits this process's environment. The desktop lives as long as any process runs on it.

if (-not ('DrBenchDesktop' -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class DrBenchDesktop {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct STARTUPINFO { public int cb; public string lpReserved; public string lpDesktop; public string lpTitle; public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags; public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
    [StructLayout(LayoutKind.Sequential)]
    public struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr CreateDesktop(string name, IntPtr device, IntPtr devmode, int flags, uint access, IntPtr sa);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr OpenDesktop(string name, int flags, bool inherit, uint access);
    [DllImport("user32.dll", SetLastError = true)] public static extern bool CloseDesktop(IntPtr h);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool CreateProcess(string app, string cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);

    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumDesktopWindows(IntPtr desk, EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder b, int max);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);

    /// <summary>"hwnd|pid|class" for each visible top-level window on the named desktop.</summary>
    public static List<string> Windows(string desktop) {
        var res = new List<string>();
        IntPtr d = OpenDesktop(desktop, 0, false, 0x0040 /*DESKTOP_ENUMERATE*/ | 0x0001 /*READOBJECTS*/);
        if (d == IntPtr.Zero) return res;
        try {
            EnumDesktopWindows(d, (h, l) => {
                if (!IsWindowVisible(h)) return true;
                uint pid; GetWindowThreadProcessId(h, out pid);
                var sb = new StringBuilder(256); GetClassName(h, sb, 256);
                res.Add(h.ToInt64() + "|" + pid + "|" + sb);
                return true;
            }, IntPtr.Zero);
        } finally { CloseDesktop(d); }
        return res;
    }
}
"@
}

function Start-OnHiddenDesktop {
    param(
        [Parameter(Mandatory)] [string] $CommandLine,
        [Parameter(Mandatory)] [string] $WorkDir,
        [string] $Desktop = 'deltaring_bench'
    )
    $desk = [DrBenchDesktop]::CreateDesktop($Desktop, [IntPtr]::Zero, [IntPtr]::Zero, 0, 0x10000000, [IntPtr]::Zero)
    if ($desk -eq [IntPtr]::Zero) { throw "Could not make the desktop '$Desktop' (Windows error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))." }
    try {
        $si = New-Object DrBenchDesktop+STARTUPINFO
        $si.cb = [Runtime.InteropServices.Marshal]::SizeOf($si)
        $si.lpDesktop = "WinSta0\$Desktop"
        $pi = New-Object DrBenchDesktop+PROCESS_INFORMATION
        if (-not [DrBenchDesktop]::CreateProcess([NullString]::Value, $CommandLine, [IntPtr]::Zero, [IntPtr]::Zero, $false, 0, [IntPtr]::Zero, $WorkDir, [ref]$si, [ref]$pi)) {
            throw "Could not start '$CommandLine' (Windows error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))."
        }
        [void][DrBenchDesktop]::CloseHandle($pi.hThread)
        # The process handle stays open until the desktop is safely owned by the new process.
        Start-Sleep -Milliseconds 500
        [void][DrBenchDesktop]::CloseHandle($pi.hProcess)
        return $pi.dwProcessId
    }
    finally { [void][DrBenchDesktop]::CloseDesktop($desk) }
}

function Get-HiddenDesktopWindows {
    param([string] $Desktop = 'deltaring_bench')
    foreach ($w in [DrBenchDesktop]::Windows($Desktop)) {
        $p = $w.Split('|', 3)
        [pscustomobject]@{ Handle = [long]$p[0]; ProcessId = [int]$p[1]; Class = $p[2] }
    }
}
