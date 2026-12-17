<#
.SYNOPSIS
  Bench suite on the PC (tools/bench): runs the game copy unattended through the suite's parts and collects results.

.DESCRIPTION
  One entry point. For each part (main suite, loading with and without -cdb_cache, memory at texture_lod 2) it
  starts the TEST COPY of the game with its own appdata (appdata_bench, fsgame_bench.ltx: the copy's own saves and
  settings are not touched), loads the bench save, lets gamedata\scripts\bench_run.script play the suite, waits for
  the game to quit and copies the log, bench_results.jsonl, the status file, screenshots and memory samples into
  <Out>\<Tag>\<part>. Then tools\bench\report.py (Python, optional here) or the server makes the Markdown report.

  Safety: refuses to start when any Anomaly game runs (the user may be playing), when -Game is X:\Anomaly, or when
  free commit memory is short. The window goes to the second monitor (SetWindowPos with SWP_ASYNCWINDOWPOS, no
  activation); no cursor moves, no global input. The game closes itself (flush + quit); a stalled game gets
  CloseMainWindow (logs are written), and only after that a kill.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\bench\run-bench.ps1 -Game H:\anomaly-bench -Suite full -Out X:\coop\bench
#>
param(
	[Parameter(Mandatory = $true)][string]$Game,      # the test copy of the game (has bin\AnomalyDX11.exe)
	[ValidateSet('full', 'quick', 'smoke', 'hitches', 'hitches_smoke', 'lights', 'lights_smoke')][string]$Suite = 'full',
	[Parameter(Mandatory = $true)][string]$Out,       # results root: <Out>\<Tag>\...
	[string]$Tag = '',                                # default: yyyyMMdd-HHmm_<exe sha256 prefix>
	[string]$Exe = '',                                # optional: this exe goes into the copy's bin for the run (restored after)
	[string]$Save = 'bench_esc',                      # tools\bench\save\<Save>.scop/.scoc, or a save of the copy's appdata
	[string[]]$Parts = @(),                           # default by suite; names: main load_nocache_1 load_nocache_2 load_cache_1 load_cache_2 mem_tlod2
	[int]$Monitor = 2,                                # 1-based, in the order Windows lists the screens (primary first)
	[int]$Width = 0, [int]$Height = 0,                # window size; default: that monitor's size
	[double]$MinFreeCommitGB = 11,                    # a visible client at texture_lod 0 takes ~9 GB private
	[int]$StallMinutes = 10,                          # no new status line for this long: the game is closed
	[int]$PartTimeoutMinutes = 150,
	[int]$Hitches = 0,                                # prof_spikes: frames over this many ms are listed with their cause (0: off; the hitches suite sets 33 itself)
	[switch]$NoReport
)

$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Repo = (Resolve-Path (Join-Path $Here '..\..')).Path
$Game = (Resolve-Path $Game).Path.TrimEnd('\')

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class BenchWin {
	[DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
	[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
	[StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
'@
Add-Type -AssemblyName System.Windows.Forms

function Say($text) { Write-Host ("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $text) }

# ------------------------------------------------------------------ safety checks
function Get-AnomalyProcesses {
	Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -like 'AnomalyDX*' }
}

if ($Game -ieq 'X:\Anomaly' -or $Game -like 'X:\Anomaly\*') { throw "-Game is the user's own game (X:\Anomaly): use a test copy" }
$exePath = Join-Path $Game 'bin\AnomalyDX11.exe'
if (-not (Test-Path $exePath)) { throw "no bin\AnomalyDX11.exe in $Game" }
if (-not (Test-Path (Join-Path $Game 'fsgame.ltx'))) { throw "no fsgame.ltx in $Game" }

$running = @(Get-AnomalyProcesses)
if ($running.Count -gt 0) {
	$where = ($running | ForEach-Object { try { $_.Path } catch { $_.ProcessName } }) -join ', '
	throw "an Anomaly game is running ($where): the bench runs only when nobody plays; nothing was started"
}

function Test-FreeCommit {
	$os = Get-CimInstance Win32_OperatingSystem
	$freeGB = [double]$os.FreeVirtualMemory / 1MB      # KB -> GB
	if ($freeGB -lt $MinFreeCommitGB) {
		throw ("free commit memory {0:N1} GB < {1} GB: close programs or lower -MinFreeCommitGB" -f $freeGB, $MinFreeCommitGB)
	}
	return $freeGB
}
$freeAtStart = Test-FreeCommit

# ------------------------------------------------------------------ monitor
$screens = [System.Windows.Forms.Screen]::AllScreens | Sort-Object { -not $_.Primary }
if ($Monitor -gt $screens.Count) {
	Say "only $($screens.Count) monitor(s): the window goes to monitor $($screens.Count)"
	$Monitor = $screens.Count
}
$screen = $screens[$Monitor - 1].Bounds
if ($Width -le 0) { $Width = $screen.Width }
if ($Height -le 0) { $Height = $screen.Height }

# ------------------------------------------------------------------ the run's folder
$exeSrc = if ($Exe) { (Resolve-Path $Exe).Path } else { $exePath }
$sha = (Get-FileHash -Algorithm SHA256 $exeSrc).Hash.ToLower()
if (-not $Tag) { $Tag = '{0}_{1}' -f (Get-Date -Format 'yyyyMMdd-HHmm'), $sha.Substring(0, 8) }
$runDir = Join-Path $Out $Tag
New-Item -ItemType Directory -Force $runDir | Out-Null

if (-not $Parts -or $Parts.Count -eq 0) {
	switch ($Suite) {
		'full'  { $Parts = @('main', 'load_nocache_1', 'load_nocache_2', 'load_cache_1', 'load_cache_2', 'mem_tlod2') }
		'quick' { $Parts = @('main', 'load_nocache_1', 'mem_tlod2') }
		'smoke' { $Parts = @('main') }
		'hitches' { $Parts = @('main') }
		'hitches_smoke' { $Parts = @('main') }
		default { $Parts = @('main') }
	}
}

$branch = ''
try { $branch = (& git -C $Repo rev-parse --abbrev-ref HEAD 2>$null) + ' ' + (& git -C $Repo rev-parse --short HEAD 2>$null) } catch {}
$cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
$gpu = (Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name }) -join ', '
$ram = [math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB, 1)
$meta = [ordered]@{
	tag = $Tag; date = (Get-Date -Format 'yyyy-MM-dd HH:mm'); suite = $Suite; game = $Game; exe = $exeSrc;
	exe_sha256 = $sha; branch = $branch; cpu = $cpu; gpu = $gpu; ram_gb = $ram; resolution = "${Width}x${Height}";
	parts = $Parts; free_commit_gb_at_start = [math]::Round($freeAtStart, 1)
}
$meta | ConvertTo-Json | Set-Content -Encoding UTF8 (Join-Path $runDir 'meta.json')
Say "run $Tag -> $runDir; parts: $($Parts -join ', ')"

# ------------------------------------------------------------------ the game copy prepared
$appName = 'appdata_bench'
$app = Join-Path $Game $appName
$installed = @()   # files put into the copy, removed again at the end
$exeBackup = $null

function Install-File($src, $dst) {
	if (Test-Path $dst) {
		if ((Get-FileHash $src).Hash -eq (Get-FileHash $dst).Hash) { return }
		Copy-Item $dst "$dst.bench-orig" -Force
	}
	New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
	Copy-Item $src $dst -Force
	$script:installed += $dst
}

function Prepare-Copy {
	# the suite's script and config (in case the copy is older than this checkout)
	foreach ($f in @('scripts\bench_run.script', 'configs\mod_system_bench.ltx')) {
		Install-File (Join-Path $Repo "gamedata\$f") (Join-Path $Game "gamedata\$f")
	}
	if ($Exe) {
		$script:exeBackup = "$exePath.bench-orig"
		Copy-Item $exePath $script:exeBackup -Force
		Copy-Item $exeSrc $exePath -Force
		$pdb = [IO.Path]::ChangeExtension($exeSrc, '.pdb')
		if (Test-Path $pdb) { Copy-Item $pdb (Join-Path $Game 'bin\AnomalyDX11.pdb') -Force }
	}
	# fsgame_bench.ltx: the copy's fsgame.ltx with its own app data folder
	$fs = Get-Content (Join-Path $Game 'fsgame.ltx')
	$fs = $fs | ForEach-Object {
		if ($_ -match '^\$app_data_root\$') { ($_ -replace '^(\$app_data_root\$[^|]*\|[^|]*\|[^|]*\|).*$', ('$1 ' + $appName + '\')) } else { $_ }
	}
	Set-Content -Encoding ASCII (Join-Path $Game 'fsgame_bench.ltx') $fs
	New-Item -ItemType Directory -Force (Join-Path $app 'savedgames') | Out-Null
}

function Restore-Copy {
	foreach ($f in $script:installed) {
		Remove-Item $f -Force -ErrorAction SilentlyContinue
		if (Test-Path "$f.bench-orig") { Move-Item "$f.bench-orig" $f -Force }
	}
	if ($script:exeBackup -and (Test-Path $script:exeBackup)) { Move-Item $script:exeBackup $exePath -Force }
	Remove-Item (Join-Path $Game 'fsgame_bench.ltx') -Force -ErrorAction SilentlyContinue
}

function Write-UserLtx([int]$textureLod) {
	# the copy's own settings as the base (graphics preset, keys), then what the bench needs
	$u = Join-Path $app 'user.ltx'
	$src = Join-Path $Game 'appdata\user.ltx'
	if (-not (Test-Path $u)) {
		if (Test-Path $src) { Copy-Item $src $u } else { New-Item -ItemType File $u | Out-Null }
	}
	$set = [ordered]@{
		g_always_active = 'on'; keypress_on_start = 'off'; log_timestamps = '1'; snd_volume_eff = '0';
		snd_volume_music = '0'; snd_cache_size = '8'; rs_screenmode = 'windowed'; vid_mode = "${Width}x${Height}";
		texture_lod = "$textureLod"; r_screenshot_mode = 'jpg'; prof_spikes = "$Hitches"; r__mt_cull = '0';
		r__mt_particles = '0'; ai_mt_paths = '0'; rs_v_sync = 'off'
	}
	$lines = @(Get-Content $u | Where-Object { $k = ($_ -split ' ', 2)[0]; -not $set.Contains($k) })
	foreach ($k in $set.Keys) { $lines += "$k $($set[$k])" }
	Set-Content -Encoding ASCII $u $lines
}

function Place-Window($proc) {
	$h = $proc.MainWindowHandle
	if ($h -eq [IntPtr]::Zero) { return $false }
	$r = New-Object BenchWin+RECT
	[void][BenchWin]::GetWindowRect($h, [ref]$r)
	if ($r.Left -eq $screen.X -and $r.Top -eq $screen.Y) { return $true }
	# SWP_ASYNCWINDOWPOS 0x4000 | SWP_NOZORDER 0x4 | SWP_NOACTIVATE 0x10
	[void][BenchWin]::SetWindowPos($h, [IntPtr]::Zero, $screen.X, $screen.Y, $Width, $Height, 0x4014)
	return $true
}

function Run-Part([string]$part) {
	$partDir = Join-Path $runDir $part
	New-Item -ItemType Directory -Force $partDir | Out-Null
	$scenario = 'loadmem'; $tlod = 0; $cdb = $false; $variant = ($part -replace '_\d+$', '')
	switch -Wildcard ($part) {
		'main'        { $scenario = $Suite }
		'load_nocache*' { }
		'load_cache*' { $cdb = $true }
		'mem_tlod2'   { $tlod = 2 }
		default       { throw "unknown part $part" }
	}
	if ($part -eq 'load_cache_1') { Remove-Item (Join-Path $app 'cdb_cache') -Recurse -Force -ErrorAction SilentlyContinue }
	[ordered]@{ variant = $variant; scenario = $scenario; texture_lod = $tlod; cdb_cache = $cdb } |
		ConvertTo-Json | Set-Content -Encoding UTF8 (Join-Path $partDir 'part.json')

	if (@(Get-AnomalyProcesses).Count -gt 0) { throw "an Anomaly game started meanwhile: stopping before $part" }
	$free = Test-FreeCommit
	Write-UserLtx $tlod
	foreach ($f in @('logs', 'screenshots')) { Remove-Item (Join-Path $app $f) -Recurse -Force -ErrorAction SilentlyContinue }
	foreach ($f in @('bench_results.jsonl', 'bench_status.txt', 'bench_resume.txt')) { Remove-Item (Join-Path $app $f) -Force -ErrorAction SilentlyContinue }
	Get-ChildItem (Join-Path $app 'savedgames') -File -ErrorAction SilentlyContinue | Remove-Item -Force
	$saveSrc = Join-Path $Here "save\$Save.scop"
	if (-not (Test-Path $saveSrc)) { $saveSrc = Join-Path $Game "appdata\savedgames\$Save.scop" }
	if (-not (Test-Path $saveSrc)) { throw "no save $Save (tools\bench\save or the copy's appdata\savedgames)" }
	Copy-Item $saveSrc (Join-Path $app 'savedgames')
	$scoc = [IO.Path]::ChangeExtension($saveSrc, '.scoc')
	if (Test-Path $scoc) { Copy-Item $scoc (Join-Path $app 'savedgames') }

	$gameArgs = @('-fsltx', 'fsgame_bench.ltx', '-nosplashwindow', '-bench', $scenario)
	if ($cdb) { $gameArgs += '-cdb_cache' }
	$gameArgs += @('-start', "server($Save/single/alife/load)", 'client(localhost)')
	Get-Date -Format 'HH:mm:ss.fff' | Set-Content (Join-Path $partDir 't0.txt')
	Say ("part {0}: {1} (free commit {2:F1} GB)" -f $part, ($gameArgs -join ' '), $free)
	$proc = Start-Process -FilePath $exePath -ArgumentList $gameArgs -WorkingDirectory $Game -PassThru

	$memCsv = Join-Path $partDir 'mem_samples.csv'
	'time,private_mb,working_set_mb,paged_mb' | Set-Content $memCsv
	$status = Join-Path $app 'bench_status.txt'
	$started = Get-Date; $lastChange = Get-Date; $lastLen = -1; $closed = $false; $placedAt = $null
	while (-not $proc.HasExited) {
		Start-Sleep -Seconds 5
		$proc.Refresh()
		if ($proc.HasExited) { break }
		# the window to the second monitor (again after a vid_restart or a level load that resets it)
		if (Place-Window $proc) { if (-not $placedAt) { $placedAt = Get-Date } }
		try {
			[string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0},{1:F0},{2:F0},{3:F0}',
				(Get-Date -Format 'HH:mm:ss'), ($proc.PrivateMemorySize64 / 1MB), ($proc.WorkingSet64 / 1MB),
				($proc.PagedMemorySize64 / 1MB)) | Add-Content $memCsv
		} catch {}
		$len = if (Test-Path $status) { (Get-Item $status).Length } else { 0 }
		if ($len -ne $lastLen) { $lastLen = $len; $lastChange = Get-Date
			if (Test-Path $status) { $last = Get-Content $status -Tail 1; if ($last) { Say "  ${part}: $last" } } }
		$stalled = ((Get-Date) - $lastChange).TotalMinutes -gt $StallMinutes
		$tooLong = ((Get-Date) - $started).TotalMinutes -gt $PartTimeoutMinutes
		if (($stalled -or $tooLong) -and -not $closed) {
			Say "  ${part}: $(if ($stalled) { 'no progress' } else { 'too long' }): CloseMainWindow"
			[void]$proc.CloseMainWindow(); $closed = Get-Date
		}
		if ($closed -and ((Get-Date) - $closed).TotalSeconds -gt 90) {
			Say "  ${part}: still running 90 s after CloseMainWindow: killed (its log may be incomplete)"
			Stop-Process -Id $proc.Id -Force; break
		}
	}
	Say "part ${part}: the game exited ($([int]((Get-Date) - $started).TotalMinutes) min)"
	Start-Sleep -Seconds 2

	$log = Get-ChildItem (Join-Path $app 'logs') -Filter '*.log' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
	if ($log) { Copy-Item $log.FullName (Join-Path $partDir 'xray.log') }
	foreach ($f in @('bench_results.jsonl', 'bench_status.txt')) {
		if (Test-Path (Join-Path $app $f)) { Copy-Item (Join-Path $app $f) $partDir }
	}
	# screenshots, named by the suite's shot labels in order
	$shots = @(Get-ChildItem (Join-Path $app 'screenshots') -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime)
	if ($shots.Count -gt 0) {
		$labels = @()
		if (Test-Path (Join-Path $partDir 'bench_results.jsonl')) {
			$labels = @(Get-Content (Join-Path $partDir 'bench_results.jsonl') | Where-Object { $_ -match '"type":"shot"' } |
				ForEach-Object { ($_ | ConvertFrom-Json).label })
		}
		$shotDir = Join-Path $partDir 'shots'
		New-Item -ItemType Directory -Force $shotDir | Out-Null
		for ($i = 0; $i -lt $shots.Count; $i++) {
			$name = if ($i -lt $labels.Count) { $labels[$i] } else { 'shot_{0:D2}' -f $i }
			Copy-Item $shots[$i].FullName (Join-Path $shotDir ($name + $shots[$i].Extension))
		}
	}
	if (-not (Test-Path (Join-Path $partDir 'xray.log'))) { Say "  ${part}: no log" }
}

Prepare-Copy
try {
	foreach ($p in $Parts) { Run-Part $p }
} finally {
	Restore-Copy
	if (@(Get-AnomalyProcesses | Where-Object { try { $_.Path -like "$Game\*" } catch { $false } }).Count -gt 0) {
		Say 'a bench game is still running: CloseMainWindow'
		Get-AnomalyProcesses | Where-Object { try { $_.Path -like "$Game\*" } catch { $false } } |
			ForEach-Object { [void]$_.CloseMainWindow() }
	}
}

Say "done: $runDir"
if (-not $NoReport) {
	$py = Get-Command python -ErrorAction SilentlyContinue
	if (-not $py) { $py = Get-Command py -ErrorAction SilentlyContinue }
	if ($py) {
		& $py.Source (Join-Path $Here 'report.py') $runDir -o (Join-Path $runDir 'report.md') | Out-Null
		Say "report: $(Join-Path $runDir 'report.md')"
	} else {
		Say 'no Python here: upload the run folder, the server makes the report (tools/bench/report.py)'
	}
}
