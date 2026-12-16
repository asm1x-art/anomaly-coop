<#
Файлы игры с ПК на сервер разработки (stalker-dev): то, чего нет в репозитории, для безголового хоста и ботов.

Запуск (PowerShell 5.1 или 7, игра должна быть закрыта; ничего ставить не нужно, нужен только встроенный OpenSSH):
  scp -r stalker-dev-claude:/srv/cf/xray-monolith-engine-rework/tools/server-upload $env:TEMP\
  powershell -ExecutionPolicy Bypass -File $env:TEMP\server-upload\upload-to-dev.ps1 -GameDir X:\Anomaly -Server stalker-dev-claude

  -GameDir  папка игры на ПК (в ней db\, gamedata\, fsgame.ltx)
  -Server   куда: user@host или имя из ~/.ssh/config; вход по ключу (без пароля), иначе скрипт остановится
  -Target   папка на сервере, по умолчанию /srv/cf/anomaly-game

Что уходит: db\ целиком (с db\mods: база и паки GRA), fsgame.ltx (на сервере - .upload/fsgame.ltx), и всё из gamedata\,
чего нет в репозитории (список repo_gamedata.txt рядом со скриптом), в gamedata-pc/: файлы рейда (spawns\raid.spawn,
configs\mod_game_raid.ltx, configs\misc\mod_smart_terrain_masks_raid.ltx, configs\scripts\raid\, levels\raid_*), паки,
правки. Можно прерывать и запускать снова: файлы, которые уже лежат на сервере с тем же sha256, не отправляются; файл
встаёт на место только целиком (приходит в .upload/in и переносится после проверки). Контрольные суммы на ПК
запоминаются в %LOCALAPPDATA%\anomaly-coop-upload\hashes.tsv, поэтому второй запуск не перечитывает 20 ГБ.
После загрузки на сервере: /srv/cf/xray-monolith-engine-rework/tools/server-upload/finish-on-server.sh
Список файлов репозитория обновляется так (из корня репозитория, в Git Bash или на сервере):
  git -c core.quotepath=off ls-files gamedata > tools/server-upload/repo_gamedata.txt
#>
param(
    [Parameter(Mandatory = $true)][string]$GameDir,
    [Parameter(Mandatory = $true)][string]$Server,
    [string]$Target = '/srv/cf/anomaly-game'
)
$ErrorActionPreference = 'Stop'
$started = Get-Date

function Fail([string]$text) { Write-Host "ОШИБКА: $text" -ForegroundColor Red; exit 1 }
function Size([double]$bytes) {
    if ($bytes -ge 1GB) { return ('{0:N2} ГБ' -f ($bytes / 1GB)) }
    if ($bytes -ge 1MB) { return ('{0:N1} МБ' -f ($bytes / 1MB)) }
    return ('{0:N0} КБ' -f ($bytes / 1KB))
}

# --- проверки до всего: игра закрыта, папки на месте, вход на сервер по ключу
$running = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -like 'AnomalyDX*' })
if ($running.Count -gt 0) { Fail "запущена игра ($($running[0].ProcessName), pid $($running[0].Id)). Закрой её и запусти скрипт снова." }
if ($Target -notmatch '^/[A-Za-z0-9._/-]+$') { Fail "в -Target только латиница, цифры и ._/-: $Target" }
if (-not (Test-Path -LiteralPath $GameDir -PathType Container)) { Fail "нет папки $GameDir" }
$root = (Resolve-Path -LiteralPath $GameDir).ProviderPath.TrimEnd('\', '/')
foreach ($need in 'db', 'gamedata', 'fsgame.ltx') {
    if (-not (Test-Path -LiteralPath (Join-Path $root $need))) { Fail "в $root нет ${need}: это папка игры?" }
}
$repoList = Join-Path $PSScriptRoot 'repo_gamedata.txt'
$helper = Join-Path $PSScriptRoot 'upload_helper.py'
foreach ($f in $repoList, $helper) { if (-not (Test-Path -LiteralPath $f)) { Fail "нет $f рядом со скриптом" } }
foreach ($tool in 'ssh', 'scp') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { Fail "нет ${tool}: включи OpenSSH Client (Параметры > Приложения > Дополнительные компоненты)" }
}
$sshOpts = @('-o', 'BatchMode=yes', '-o', 'ServerAliveInterval=30')
& ssh @sshOpts $Server 'true'
if ($LASTEXITCODE -ne 0) {
    Fail ("нет входа на $Server по ключу. Ключ: ssh-keygen -t ed25519, затем`n" +
        "  type `$env:USERPROFILE\.ssh\id_ed25519.pub | ssh $Server `"cat >> ~/.ssh/authorized_keys`"")
}

# --- что отправлять: (локальный путь, путь на сервере)
$utf8 = New-Object System.Text.UTF8Encoding $false
$inRepo = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
foreach ($line in [IO.File]::ReadAllLines($repoList, $utf8)) { if ($line) { [void]$inRepo.Add($line.Trim()) } }
$files = New-Object System.Collections.Generic.List[object]
function Add-File($full, [string]$remote) { $files.Add([pscustomobject]@{ Path = $full.FullName; Size = $full.Length; Ticks = $full.LastWriteTimeUtc.Ticks; Remote = $remote; Sha = $null }) }
function Rel([string]$full) { return $full.Substring($root.Length + 1).Replace('\', '/') }

Write-Host "Собираю список файлов в $root ..."
Add-File (Get-Item -LiteralPath (Join-Path $root 'fsgame.ltx')) '.upload/fsgame.ltx' # finish-on-server.sh ставит его на место
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $root 'db') -Recurse -File -Force) { Add-File $f (Rel $f.FullName) }
$repoSkipped = 0
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $root 'gamedata') -Recurse -File -Force) {
    $rel = Rel $f.FullName
    if ($inRepo.Contains($rel)) { $repoSkipped++; continue }
    Add-File $f ('gamedata-pc/' + $rel.Substring('gamedata/'.Length))
}
# файлы рейда, которых нет в git: без них на сервере не будет рейда
$gd = Join-Path $root 'gamedata'
$raid = @(
    @('spawns\raid.spawn', (Test-Path -LiteralPath (Join-Path $gd 'spawns\raid.spawn'))),
    @('configs\mod_game_raid.ltx', (Test-Path -LiteralPath (Join-Path $gd 'configs\mod_game_raid.ltx'))),
    @('configs\misc\mod_smart_terrain_masks_raid.ltx', (Test-Path -LiteralPath (Join-Path $gd 'configs\misc\mod_smart_terrain_masks_raid.ltx'))),
    @('configs\scripts\raid\', (Test-Path -LiteralPath (Join-Path $gd 'configs\scripts\raid'))),
    @('levels\raid_*', (@(Get-ChildItem -LiteralPath (Join-Path $gd 'levels') -Directory -Filter 'raid_*' -ErrorAction SilentlyContinue).Count -gt 0)))
foreach ($r in $raid) { if (-not $r[1]) { Write-Host "ВНИМАНИЕ: нет gamedata\$($r[0]) - рейд на сервере работать не будет" -ForegroundColor Yellow } }
$total = ($files | Measure-Object Size -Sum).Sum
Write-Host ("Файлов: {0}, {1} (из gamedata пропущено как файлы репозитория: {2})" -f $files.Count, (Size $total), $repoSkipped)

# --- sha256 на ПК; неизменившиеся файлы берутся из кэша (путь, размер, время записи)
$cacheDir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'anomaly-coop-upload'
$cacheFile = Join-Path $cacheDir 'hashes.tsv'
$cache = @{}
if (Test-Path -LiteralPath $cacheFile) {
    foreach ($line in [IO.File]::ReadAllLines($cacheFile, $utf8)) {
        $p = $line.Split("`t")
        if ($p.Count -eq 4) { $cache[$p[0]] = $p }
    }
}
$hashedBytes = 0; $nextReport = 1GB; $fromCache = 0
foreach ($f in $files) {
    $c = $cache[$f.Path]
    if ($c -and $c[1] -eq [string]$f.Size -and $c[2] -eq [string]$f.Ticks) { $f.Sha = $c[3]; $fromCache++; continue }
    $f.Sha = (Get-FileHash -LiteralPath $f.Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $cache[$f.Path] = @($f.Path, [string]$f.Size, [string]$f.Ticks, $f.Sha)
    $hashedBytes += $f.Size
    if ($hashedBytes -ge $nextReport) { Write-Host ("  sha256: прочитано {0}" -f (Size $hashedBytes)); $nextReport += 1GB }
}
[void](New-Item -ItemType Directory -Force -Path $cacheDir)
[IO.File]::WriteAllLines($cacheFile, [string[]]@($cache.Values | ForEach-Object { $_ -join "`t" }), $utf8)
Write-Host ("sha256 готовы: прочитано {0}, из кэша {1} файлов" -f (Size $hashedBytes), $fromCache)

# --- манифест и помощник на сервер; что там уже есть
$tmp = Join-Path ([IO.Path]::GetTempPath()) 'anomaly-coop-upload'
[void](New-Item -ItemType Directory -Force -Path $tmp)
$manifest = Join-Path $tmp 'manifest.tsv'
[IO.File]::WriteAllText($manifest, (($files | ForEach-Object { "$($_.Size)`t$($_.Sha)`t$($_.Remote)" }) -join "`n") + "`n", $utf8)
$py = "python3 '$Target/.upload/upload_helper.py'"
& ssh @sshOpts $Server "mkdir -p '$Target/.upload'"
if ($LASTEXITCODE -ne 0) { Fail "не создать $Target/.upload на сервере" }
& scp @sshOpts -q $helper $manifest "${Server}:$Target/.upload/"
if ($LASTEXITCODE -ne 0) { Fail 'не отправить манифест' }
Write-Host 'Сервер сверяет то, что у него уже есть (первый раз - несколько минут) ...'
$have = @(& ssh @sshOpts $Server "$py check '$Target'")
if ($LASTEXITCODE -ne 0) { Fail 'сверка на сервере не удалась' }
$haveSet = New-Object 'System.Collections.Generic.HashSet[int]'
foreach ($n in $have) { if ("$n".Trim()) { [void]$haveSet.Add([int]"$n".Trim()) } }
$todo = New-Object System.Collections.Generic.List[object]
for ($i = 0; $i -lt $files.Count; $i++) { if (-not $haveSet.Contains($i + 1)) { $todo.Add(@(($i + 1), $files[$i])) } }
$todoBytes = 0; foreach ($t in $todo) { $todoBytes += $t[1].Size }
Write-Host ("Уже на сервере: {0} файлов. Отправить: {1} файлов, {2}" -f $haveSet.Count, $todo.Count, (Size $todoBytes))

# --- отправка пачками: файлы одной папки (имена не совпадают), до 100 штук / 1 ГБ / 20000 символов командной строки
$batches = New-Object System.Collections.Generic.List[object]
foreach ($group in ($todo | Group-Object { [IO.Path]::GetDirectoryName($_[1].Path) })) {
    $cur = $null
    foreach ($t in $group.Group) {
        if (-not $cur -or $cur.Items.Count -ge 100 -or ($cur.Bytes + $t[1].Size -gt 1GB -and $cur.Items.Count -gt 0) -or $cur.Chars + $t[1].Path.Length -gt 20000) {
            $cur = [pscustomobject]@{ Items = New-Object System.Collections.Generic.List[object]; Bytes = 0; Chars = 0 }
            $batches.Add($cur)
        }
        $cur.Items.Add($t); $cur.Bytes += $t[1].Size; $cur.Chars += $t[1].Path.Length + 3
    }
}
$sent = 0; $sentBytes = 0; $failed = New-Object System.Collections.Generic.List[string]; $b = 0
$sendStart = Get-Date
foreach ($batch in $batches) {
    $b++
    $first = $batch.Items[0][1]
    $label = if ($batch.Items.Count -eq 1) { $first.Remote } else { "$($first.Remote.Substring(0, $first.Remote.LastIndexOf('/')))/ ($($batch.Items.Count) файлов)" }
    Write-Host ("[{0}/{1}] {2}, {3}" -f $b, $batches.Count, $label, (Size $batch.Bytes))
    $paths = @($batch.Items | ForEach-Object { $_[1].Path })
    & scp @sshOpts @paths "${Server}:$Target/.upload/in/"
    $scpCode = $LASTEXITCODE
    # что дошло целиком, встаёт на место; остальное отправится при следующем запуске
    $answer = @(& ssh @sshOpts $Server "$py finalize '$Target' $(($batch.Items | ForEach-Object { $_[0] }) -join ' ')")
    $ok = New-Object 'System.Collections.Generic.HashSet[int]'
    foreach ($line in $answer) { if ("$line" -match '^ok (\d+)') { [void]$ok.Add([int]$Matches[1]) } }
    foreach ($t in $batch.Items) {
        if ($ok.Contains($t[0])) { $sent++; $sentBytes += $t[1].Size } else { $failed.Add($t[1].Remote) }
    }
    if ($scpCode -ne 0 -or $ok.Count -lt $batch.Items.Count) {
        Write-Host ("  не дошло: {0} из {1} (scp код {2})" -f ($batch.Items.Count - $ok.Count), $batch.Items.Count, $scpCode) -ForegroundColor Yellow
    }
    $secs = ((Get-Date) - $sendStart).TotalSeconds
    if ($secs -gt 0 -and $sentBytes -gt 0) {
        $speed = $sentBytes / $secs
        Write-Host ("  всего отправлено {0} из {1}, {2}/с, осталось ~{3:N0} мин" -f (Size $sentBytes), (Size $todoBytes), (Size $speed), (($todoBytes - $sentBytes) / $speed / 60))
    }
}

# --- итог; полный манифест (sha256sum -c) - только когда на сервере всё
if ($failed.Count -eq 0) {
    & ssh @sshOpts $Server "$py done '$Target'"
    if ($LASTEXITCODE -ne 0) { Fail 'манифест на сервере не записан' }
}
$mins = ((Get-Date) - $started).TotalMinutes
Write-Host ''
Write-Host ("Итог: файлов {0} ({1}); уже были на сервере {2}; отправлено {3} ({4}); не дошло {5}; {6:N1} мин" -f `
    $files.Count, (Size $total), $haveSet.Count, $sent, (Size $sentBytes), $failed.Count, $mins)
if ($failed.Count -gt 0) {
    $failed | Select-Object -First 20 | ForEach-Object { Write-Host "  не дошло: $_" -ForegroundColor Yellow }
    Write-Host 'Запусти скрипт ещё раз: отправится только то, чего на сервере нет.' -ForegroundColor Yellow
    exit 1
}
Write-Host "Готово. Дальше на сервере: /srv/cf/xray-monolith-engine-rework/tools/server-upload/finish-on-server.sh" -ForegroundColor Green
