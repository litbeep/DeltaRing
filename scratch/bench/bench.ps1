<#
.SYNOPSIS
  DeltaRing test bench: runs MCC instances on a hidden Windows desktop and connects them, without Nucleus Co-op.

  bench.ps1 setup  [-Count 2]          build the game folders and profiles (symlinks to the Steam install)
  bench.ps1 up     [-Count 2]          start the instances hidden and connect them in one LAN squad
  bench.ps1 up     -NoJoin             start them, but stop at the main menu
  bench.ps1 up     -Gentle             same, but the copies give way to other programs (CPU, GPU and memory), for when you are playing
  bench.ps1 status                     what is running and who is connected
  bench.ps1 send 0 "state"             send one command to instance 0 (state, lan, join xuid=, pad buttons=A ms=100)
  bench.ps1 shot   [-Tag name]         pictures of every instance, saved in scratch\bench\shots
  bench.ps1 down                       stop only the instances `up` started

  Everything lives in scratch\bench (inst\N = game folder, profile\N = that player's Windows profile).
  The Steam install, the Nucleus folders and your own MCC settings are only read.
#>
param(
    [Parameter(Mandatory, Position = 0)] [ValidateSet('setup', 'up', 'status', 'send', 'shot', 'down')] [string]$Action,
    [Parameter(Position = 1)] [int]$Index = 0,
    [Parameter(Position = 2)] [string]$Command = 'state',
    [ValidateRange(1, 4)] [int]$Count = 2,
    [switch]$NoJoin,
    [switch]$Gentle,
    [string]$Dll = '',
    [string]$Tag = 'shot',
    [int]$Width = 960,
    [int]$Height = 540,
    [int]$BasePort = 47700
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'hidden-desktop.ps1')

$repo      = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$steamGame = 'C:\Steam\steamapps\common\Halo The Master Chief Collection'
$lanSteam  = 'C:\NucleusCoop\utils\GoldbergEmu\experimental'       # LAN Steam emulator files; Nucleus itself is not used
$manifest  = 'C:\Steam\steamapps\appmanifest_976730.acf'
$xliveStub = 'C:\NucleusCoop\handlers\Halo The Master Chief Collection\xlive64.dll'   # gives each copy its own offline Xbox identity
$seedRoot  = Join-Path $env:USERPROFILE 'NucleusCoop'              # existing test profiles (LAN mode set, intro prompts done)
$realMcc   = Join-Path $env:USERPROFILE 'AppData\LocalLow\MCC'
$statePath = Join-Path $PSScriptRoot 'state.json'
$bin       = 'MCC\Binaries\Win64'
$exe       = 'MCC-Win64-Shipping.exe'
if (-not $Dll) { $Dll = Join-Path $repo 'build\WTSAPI32.dll' }

function Get-InstDir([int]$i) { Join-Path $PSScriptRoot "inst\$i" }
function Get-ProfileDir([int]$i) { Join-Path $PSScriptRoot "profile\$i" }

# Instances started by `up` that are still the same process (pid reuse is ruled out by the path).
function Get-Running {
    if (-not (Test-Path $statePath)) { return @() }
    @(foreach ($s in (Get-Content -Raw $statePath | ConvertFrom-Json)) {
        $p = Get-Process -Id $s.Pid -ErrorAction SilentlyContinue
        if ($p -and $p.Path -eq $s.Exe) { [pscustomobject]@{ Index = $s.Index; Port = $s.Port; Process = $p; Started = $p.StartTime } }
    })
}

# ---- setup ----------------------------------------------------------------------------------------------------------

# A folder whose files are copies and whose subfolders are symlinks to the Steam install.
function New-MirrorDir([string]$rel, [string]$dst, [string[]]$realDirs) {
    New-Item -ItemType Directory -Force (Join-Path $dst $rel) | Out-Null
    foreach ($item in Get-ChildItem -LiteralPath (Join-Path $steamGame $rel) -Force) {
        $target = Join-Path (Join-Path $dst $rel) $item.Name
        if ($item.PSIsContainer) {
            if ($realDirs -contains $item.Name) {
                # An earlier setup may have linked it. Deleting a link leaves what it points to alone.
                $old = Get-Item -LiteralPath $target -Force -ErrorAction SilentlyContinue
                if ($old -and $old.LinkType) { $old.Delete() }
                continue
            }
            if (Test-Path -LiteralPath $target) { continue }
            cmd /c mklink /D "$target" "$($item.FullName)" | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "Could not link $target (is Developer Mode on?)" }
        }
        elseif ($item.Extension -notin '.i64', '.id0', '.id1', '.id2', '.nam', '.til', '.log', '.dmp') {
            Copy-Item -LiteralPath $item.FullName -Destination $target -Force
        }
    }
}

# Depot and DLC ids Steam has installed here, so the emulator reports the same content as the real install.
function Get-InstalledContent {
    $text = Get-Content -Raw -LiteralPath $manifest
    $block = [regex]::Match($text, '(?s)"InstalledDepots"\s*\{(.*?)\n\t\}').Groups[1].Value
    $depots = @([regex]::Matches($block, '(?m)^\t\t"(\d+)"') | ForEach-Object { $_.Groups[1].Value })
    $dlc = @([regex]::Matches($block, '"dlcappid"\s+"(\d+)"') | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if (-not $depots -or -not $dlc) { throw "Could not read the installed content from $manifest" }
    [pscustomobject]@{ Depots = $depots; Dlc = $dlc }
}

function Install-Instance([int]$i) {
    $dst = Get-InstDir $i
    New-MirrorDir '' $dst @('Data', 'MCC', 'halo1', 'halo2', 'alpha_ring')
    New-MirrorDir 'Data' $dst @('UI')
    New-MirrorDir 'Data\UI' $dst @()
    New-MirrorDir 'halo1' $dst @('shaders')
    New-MirrorDir 'halo1\shaders' $dst @()   # opened exclusively: sharing it breaks the second copy's Halo 1
    New-MirrorDir 'halo2' $dst @()
    New-MirrorDir 'MCC' $dst @('Binaries')
    New-MirrorDir 'MCC\Binaries' $dst @('Win64')
    New-MirrorDir $bin $dst @('MCC')
    $w = Join-Path $dst $bin
    New-Item -ItemType Directory -Force (Join-Path $dst 'alpha_ring'), (Join-Path $w 'MCC\Binaries\Win64'), (Join-Path $w 'steam_settings\load_dlls') | Out-Null
    # Without this stub every copy signs in to the real Xbox account of this PC, so they are one and the same player.
    Copy-Item -LiteralPath $xliveStub -Destination (Join-Path $w 'steam_settings\load_dlls\xlive64.dll') -Force
    foreach ($f in 'steam_api64.dll', 'steamclient64.dll') { Copy-Item (Join-Path $lanSteam $f) (Join-Path $w $f) -Force }
    foreach ($f in (Join-Path $w 'steam_appid.txt'), (Join-Path $w 'steam_settings\steam_appid.txt')) { Set-Content -LiteralPath $f -Value '976730' -NoNewline }
    Set-Content -LiteralPath (Join-Path $w 'steam_settings\disable_overlay.txt') -Value ''
    $have = Get-InstalledContent
    Set-Content -LiteralPath (Join-Path $w 'steam_settings\depots.txt') -Value $have.Depots -Encoding ascii
    Set-Content -LiteralPath (Join-Path $w 'steam_settings\DLC.txt') -Value ($have.Dlc | ForEach-Object { "$_=$_" }) -Encoding ascii

    $prof = Get-ProfileDir $i
    foreach ($d in 'AppData\Local', 'AppData\LocalLow', 'AppData\Roaming', 'Documents', 'Saved Games') { New-Item -ItemType Directory -Force (Join-Path $prof $d) | Out-Null }
    $save = Join-Path $prof 'AppData\Roaming\Goldberg SteamEmu Saves'
    if (-not (Test-Path $save)) {
        $seed = Join-Path $seedRoot "Player$($i + 1)\AppData\Roaming\Goldberg SteamEmu Saves"
        if (-not (Test-Path $seed)) { throw "No seed profile at $seed" }
        Copy-Item -LiteralPath $seed -Destination $save -Recurse
    }
    # Your MCC settings as a starting point, without crash dumps and caches.
    $low = Join-Path $prof 'AppData\LocalLow\MCC'
    if (-not (Test-Path $low)) {
        New-Item -ItemType Directory -Force (Join-Path $low 'Saved\Config') | Out-Null
        foreach ($f in 'Config', 'ClockSkew.json', 'SystemSettingsData.bin') {
            if (Test-Path (Join-Path $realMcc $f)) { Copy-Item (Join-Path $realMcc $f) $low -Recurse }
        }
        $cfg = Join-Path $realMcc 'Saved\Config\WindowsNoEditor'
        if (Test-Path $cfg) { Copy-Item $cfg (Join-Path $low 'Saved\Config') -Recurse }
    }
    Write-Output "instance ${i}: $dst"
}

# ---- talking to the instances ---------------------------------------------------------------------------------------

# One command, one JSON reply. $null = no answer yet (still starting).
function Send-Bench([int]$port, [string]$text) {
    $c = New-Object Net.Sockets.TcpClient
    try {
        if (-not $c.ConnectAsync('127.0.0.1', $port).Wait(1000)) { return $null }
        $c.ReceiveTimeout = 7000
        $s = $c.GetStream()
        $b = [Text.Encoding]::ASCII.GetBytes("$text`n"); $s.Write($b, 0, $b.Length)
        $line = (New-Object IO.StreamReader($s)).ReadLine()
        if ($line) { return $line | ConvertFrom-Json }
        return $null
    }
    catch { return $null }
    finally { $c.Dispose() }
}

# Polls `state` until $Test returns true. Stops with the last state if the instance dies or time runs out.
function Wait-State($Inst, [string]$What, [int]$Seconds, [scriptblock]$Test, [scriptblock]$Nudge = $null) {
    $deadline = (Get-Date).AddSeconds($Seconds); $st = $null; $last = $null
    while ((Get-Date) -lt $deadline) {
        $Inst.Process.Refresh()
        if ($Inst.Process.HasExited) { throw "Instance $($Inst.Index) exited while waiting for: $What." }
        $crash = Get-ChildItem (Join-Path (Get-ProfileDir $Inst.Index) 'AppData\LocalLow\MCC\Saved\Crashes') -Directory -ErrorAction SilentlyContinue | Where-Object CreationTime -gt $Inst.Started | Select-Object -First 1
        if ($crash) { throw "Instance $($Inst.Index) crashed while waiting for: $What. Report: $($crash.FullName)" }
        $st = Send-Bench $Inst.Port 'state'
        if ($st -and $st.ok) { $last = $st; if (& $Test $st) { return $st }; if ($Nudge) { & $Nudge } }
        Start-Sleep -Milliseconds 500
    }
    throw "Instance $($Inst.Index): gave up after $Seconds s waiting for: $What. Last state: $($last | ConvertTo-Json -Compress -Depth 5)"
}

function Start-Instance([int]$i) {
    $prof = Get-ProfileDir $i
    $w = Join-Path (Get-InstDir $i) $bin
    $new = @{ USERPROFILE = $prof; APPDATA = "$prof\AppData\Roaming"; LOCALAPPDATA = "$prof\AppData\Local"; DR_BENCH_PORT = "$($BasePort + $i)"; DR_BENCH_HOST = "$($i + 2)" }
    $old = @{}
    foreach ($k in $new.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $new[$k]) }
    try {
        $line = '"{0}" -windowed -AlwaysFocus -nosplash -no-eac -ResX={1} -ResY={2}' -f (Join-Path $w $exe), $Width, $Height
        return Start-OnHiddenDesktop -CommandLine $line -WorkDir $w
    }
    finally { foreach ($k in $old.Keys) { [Environment]::SetEnvironmentVariable($k, $old[$k]) } }
}

# Lets everything else on the PC go first: lower CPU and GPU priority, and Windows takes memory from the copies before it
# takes any from other programs. -Trim also hands back the memory of the menus, which a running mission does not need.
function Set-Background([int]$procId, [switch]$Trim) {
    if (-not ('DrGentle' -as [type])) {
        Add-Type @"
using System; using System.Runtime.InteropServices;
public static class DrGentle {
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool SetProcessInformation(IntPtr h, int cls, ref uint value, uint size);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool K32EmptyWorkingSet(IntPtr h);
  [DllImport("gdi32.dll")] public static extern int D3DKMTSetProcessSchedulingPriorityClass(IntPtr h, int cls);
}
"@
    }
    $p = Get-Process -Id $procId
    $p.PriorityClass = 'BelowNormal'
    $low = [uint32]1   # MEMORY_PRIORITY_VERY_LOW
    [void][DrGentle]::SetProcessInformation($p.Handle, 0, [ref]$low, 4)
    [void][DrGentle]::D3DKMTSetProcessSchedulingPriorityClass($p.Handle, 1)
    if ($Trim) { [void][DrGentle]::K32EmptyWorkingSet($p.Handle) }
}

function Get-SettingsHash {
    if (-not (Test-Path $realMcc)) { return '' }
    (Get-ChildItem -LiteralPath $realMcc -Recurse -File | Sort-Object FullName | ForEach-Object { "$($_.FullName) $($_.Length) $($_.LastWriteTimeUtc.Ticks)" }) -join "`n"
}

function Start-Bench {
    if (Get-Running) { throw 'Bench instances are already running. Run `bench.ps1 down` first.' }
    $other = Get-Process 'MCC-Win64-Shipping' -ErrorAction SilentlyContinue
    if ($other) { throw "MCC is already running outside the bench (pid $($other.Id -join ', ')). Close it first; nothing was stopped." }
    # An older DLL would ignore the bench settings and write to your real MCC folder.
    if (-not (Select-String -LiteralPath $Dll -Pattern 'DR_BENCH_HOST' -SimpleMatch -Quiet -Encoding unicode)) { throw "$Dll was built without bench support. Rebuild it first." }
    foreach ($i in 0..($Count - 1)) {
        if (-not (Test-Path (Join-Path (Get-InstDir $i) "$bin\steam_settings\load_dlls\xlive64.dll"))) { throw "Instance $i is not set up. Run ``bench.ps1 setup -Count $Count``." }
    }
    $before = Get-SettingsHash
    $t0 = Get-Date
    $state = @(); $inst = @()
    foreach ($i in 0..($Count - 1)) {
        $w = Join-Path (Get-InstDir $i) $bin
        if (-not (Test-Path (Join-Path $w $exe))) { throw "Instance $i is not set up. Run ``bench.ps1 setup -Count $Count``." }
        Copy-Item -LiteralPath $Dll -Destination (Join-Path $w 'WTSAPI32.dll') -Force
        foreach ($try in 1..3) {
            $procId = Start-Instance $i
            ConvertTo-Json @($state + [pscustomobject]@{ Index = $i; Pid = $procId; Port = $BasePort + $i; Exe = (Join-Path $w $exe) }) | Set-Content -LiteralPath $statePath
            $me = [pscustomobject]@{ Index = $i; Port = $BasePort + $i; Process = (Get-Process -Id $procId); Started = (Get-Date) }
            # The mod releases MCC's single-instance lock on its first frame, so the next one can only start after this answers.
            if ($Gentle) { Set-Background $procId }
            try { [void](Wait-State $me 'the game to answer' 45 { $true }); break }
            catch {
                if ($try -eq 3) { throw }
                Write-Warning "$($_.Exception.Message) Starting it again."
                if (-not $me.Process.HasExited) { Stop-Process -Id $procId -Force; [void]$me.Process.WaitForExit(10000) }
            }
        }
        $state = @(Get-Content -Raw $statePath | ConvertFrom-Json | ForEach-Object { $_ })
        $inst += $me
        Write-Output ("[{0,3:N0}s] instance {1} is up, pid {2}" -f ((Get-Date) - $t0).TotalSeconds, $i, $procId)
    }
    $ids = @()
    foreach ($me in $inst) {
        $st = Wait-State $me 'sign-in' 90 { param($s) $s.xuid -ne '0' } { [void](Send-Bench $me.Port 'pad buttons=A ms=120') }
        [void](Send-Bench $me.Port 'lan')
        [void](Wait-State $me 'its own LAN squad' 60 { param($s) $s.mode -eq 1 -and $s.session -ne '0' })
        $ids += $st.xuid
        Write-Output ("[{0,3:N0}s] instance {1} is signed in as {2}" -f ((Get-Date) - $t0).TotalSeconds, $me.Index, $st.xuid)
    }
    if ($Count -gt 1 -and -not $NoJoin) {
        $hostId = $ids[0]
        foreach ($me in $inst | Select-Object -Skip 1) {
            [void](Wait-State $me 'the host to show up on the LAN list' 60 { param($s) @($s.lan.members.xuid) -contains $hostId })
            $deadline = (Get-Date).AddSeconds(30)
            do { $r = Send-Bench $me.Port "join xuid=$hostId"; if ($r -and $r.ok) { break }; Start-Sleep 1 } while ((Get-Date) -lt $deadline)
            if (-not ($r -and $r.ok)) { throw "Instance $($me.Index) could not join: $($r | ConvertTo-Json -Compress)" }
            [void](Wait-State $me 'the join to finish' 60 { param($s) @($s.members) -contains $hostId })
            Write-Output ("[{0,3:N0}s] instance {1} joined instance 0" -f ((Get-Date) - $t0).TotalSeconds, $me.Index)
        }
        # A copy lists the new members a moment before it switches to the host's session id, so wait for both.
        $session = (Wait-State $inst[0] "all $Count players in the squad" 30 { param($s) $m = @($s.members); @($ids | Where-Object { $m -notcontains $_ }).Count -eq 0 }).session
        foreach ($me in $inst | Select-Object -Skip 1) {
            [void](Wait-State $me "all $Count players in session $session" 30 { param($s) $m = @($s.members); $s.session -eq $session -and @($ids | Where-Object { $m -notcontains $_ }).Count -eq 0 })
        }
        Write-Output ("[{0,3:N0}s] connected: {1} players in session {2}" -f ((Get-Date) - $t0).TotalSeconds, $Count, $session)
    }
    if ($Gentle) { foreach ($me in $inst) { Set-Background $me.Process.Id -Trim } }
    if ((Get-SettingsHash) -ne $before) { Write-Warning "Files changed in $realMcc while the bench started. The bench should never write there." }
}

switch ($Action) {
    'setup' {
        if (Get-Running) { throw 'Bench instances are running. Run `bench.ps1 down` first.' }
        foreach ($i in 0..($Count - 1)) { Install-Instance $i }
    }
    'up' { Start-Bench }
    'status' {
        $run = Get-Running
        if (-not $run) { Write-Output 'No bench instances running.' }
        foreach ($r in $run) {
            $p = $r.Process
            Write-Output ("instance {0}: pid {1}, up {2:N0}s, {3:N0} MB, {4}" -f $r.Index, $p.Id, ((Get-Date) - $p.StartTime).TotalSeconds, ($p.WorkingSet64 / 1MB), ((Send-Bench $r.Port 'state') | ConvertTo-Json -Compress -Depth 5))
        }
    }
    'send' {
        $r = Get-Running | Where-Object Index -eq $Index
        if (-not $r) { throw "Instance $Index is not running." }
        $a = Send-Bench $r.Port $Command
        if ($null -eq $a) { throw "Instance $Index did not answer." }
        $a | ConvertTo-Json -Compress -Depth 5
    }
    'shot' { & (Join-Path $PSScriptRoot 'capture.ps1') -Out (Join-Path $PSScriptRoot 'shots') -Tag $Tag }
    'down' {
        $running = @(Get-Running)
        foreach ($r in $running) { Stop-Process -Id $r.Process.Id -Force; Write-Output "stopped instance $($r.Index), pid $($r.Process.Id)" }
        # They stay listed for a moment, and an `up` right after this would take them for the user's own MCC.
        foreach ($r in $running) { [void]$r.Process.WaitForExit(15000) }
        if (Test-Path $statePath) { Remove-Item -LiteralPath $statePath }
    }
}
