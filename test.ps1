# Builds QuickJX and runs every test suite on Windows, as test.sh does elsewhere: test.bat
# calls this script. The first run downloads what the repository does not hold, at pinned
# versions, to a cache outside the clone (see $Cache below), and copies it in; later runs and
# other clones use the cache again:
#   Zig 0.17.1             .deps\zig            (the PyPI wheel, checked by its SHA-256), only
#                          when there is no zig on the PATH
#   ICU 79.1               vendor\icu           (checked by its SHA-256)
#   test262 3bdf15a        suites\test262\test262              (the submodule's commit)
#   TypeScript 89f3317     suites\typescript\TypeScript        (a sparse checkout, about 330 MB)
# It needs git, and curl.exe, tar.exe and robocopy, which Windows 10 and later have.
#
# Every step runs even when an earlier one fails, unless it needs what that step built.
# The log, quickjx-test-windows.log, starts with the commit and a summary, and the output of
# each step follows. Usage: test.bat [step...]   (default: all; see $Steps below)
#
# The step bench is not in the default run: test.bat bench builds this tree and another commit
# ($env:QUICKJX_BENCH_BASE, origin/main by default) in .deps\bench-base, runs suites\bench\run.js on
# both in the same rounds, and keeps the results in quickjx-bench-windows.json.
# Written for Windows PowerShell 5.1, which every Windows 10 and 11 has.

$ErrorActionPreference = 'Continue'
Set-Location -LiteralPath $PSScriptRoot
$Root = (Get-Location).Path

$ZigVersion = '0.17.1'
$ZigWheelUrl = 'https://files.pythonhosted.org/packages/c8/6c/2013114fa780f0cf490cdc98bdd5bf7dce706a5dbd86e50ec4132cf7d4b1/ziglang-0.17.1-py3-none-win_amd64.whl'
$ZigWheelSha256 = '69c3dfc3aff6a297ec4017aa904782c0e450eb988982d7f675d83edce27526fb'
$IcuUrl = 'https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz'
$IcuSha256 = '06fa63ecb521048f8082f12ad988f6b678d90cbd88aafce24cbc94902b191d99'
$TsCommit = '89f33179f4362995cc4a9d523e49493f52127b31'
$T262Commit = '3bdf15a6e251c469fea90cc613486b84272785a7'
$TsPaths = @('tsc/testdata/tests/cases/compiler', 'tsc/testdata/tests/cases/conformance',
             'tsc/testdata/baselines/reference/compiler', 'tsc/testdata/baselines/reference/conformance')

$Steps = @('deps', 'build', 'cli', 'typescript', 'engine', 'static', 'test262')

$Log = Join-Path $Root 'quickjx-test-windows.log'
New-Item -ItemType Directory -Force -Path (Join-Path $Root '.deps') | Out-Null
$Utf8 = New-Object System.Text.UTF8Encoding $false
$Details = New-Object System.IO.StreamWriter((Join-Path $Root '.deps\details.log'), $false, $Utf8)
$Summary = New-Object System.Collections.Generic.List[string]
$script:Failed = 0
$script:BuildFailed = $false

function Note([string]$text) { $Details.WriteLine($text); Write-Host $text }

function Last-Line([string]$file) {
  if (-not (Test-Path $file)) { return '' }
  if (Select-String -Path $file -Pattern '^known failures:' -Quiet) {
    # the TypeScript suite: its counts and new failures
    $parts = foreach ($l in Get-Content $file) {
      if ($l -match '^(parse|run): (\d+) of (\d+) [^(]*(\([0-9.]+%\))') { "$($Matches[1]) $($Matches[2])/$($Matches[3]) $($Matches[4])" }
      elseif ($l -match '^known failures: \d+, (new: \d+)') { $Matches[1] }
    }
    $t = $parts -join ' '
  } else {
    $m = Select-String -Path $file -Pattern 'Result:|pass|parse:|run:|error|against base:' | Select-Object -Last 2
    $t = ($m | ForEach-Object { $_.Line }) -join ' '
  }
  if ($t.Length -gt 150) { $t = $t.Substring(0, 150) }
  return $t
}

# Write each line of a command's output to the step's file, the details and the console.
function Write-Lines($out) {
  process {
    foreach ($line in ("$_" -split "`r")) {
      if ($line -eq '') { continue }
      $out.WriteLine($line); $Details.WriteLine($line); Write-Host $line
    }
  }
}

# Record-Step NAME STATUS START OUTFILE: adds the step to the summary.
function Record-Step([string]$name, [int]$status, [datetime]$start, [string]$outFile) {
  $secs = [int]((Get-Date) - $start).TotalSeconds
  $result = 'PASS'
  if ($status -ne 0) { $result = 'FAIL'; $script:Failed++ }
  $Summary.Add(('{0,-12} {1,-4} {2,5}s  {3}' -f $name, $result, $secs, (Last-Line $outFile)))
  Note "===== ${name}: $result (exit $status, ${secs}s)"
  return $status
}

# Run-Step NAME CHECK COMMANDLINE: runs the command line through cmd, so that both of its
# streams reach the log as text. CHECK is 'exit' (the exit code decides) or a script block
# that reads the step's output file and returns $true when the step passed.
function Run-Step([string]$name, $check, [string]$cmdline) {
  $outFile = Join-Path $Root ".deps\step-$name.out"
  $out = New-Object System.IO.StreamWriter($outFile, $false, $Utf8)
  $start = Get-Date
  Note ''
  Note "===== ${name}: $cmdline"
  cmd /c "$cmdline 2>&1" | Write-Lines $out
  $status = $LASTEXITCODE
  $out.Close()
  if ($check -ne 'exit' -and $status -eq 0) {
    if (-not (& $check $outFile)) { $status = 1 }
  }
  return (Record-Step $name $status $start $outFile)
}

# run-test262 exits with 0 even when a test fails: read its summary instead.
$CheckTest262 = { param($f) (Select-String -Path $f -Pattern 'Result: ' -Quiet) -and -not (Select-String -Path $f -Pattern 'Result: .*(new|fixed)' -Quiet) }
# the quickjs-ng tests: any line but the excluded files, the progress counts and the summary is a failure
$CheckEngine = { param($f) -not (Get-Content $f | Where-Object { $_ -match '\S' -and $_ -notmatch '^(ignoring |Result: |\d+/\d+/\d+\s*$)' }) }

function Check-Sha256([string]$file, [string]$expected) {
  return ((Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash.ToLower() -eq $expected)
}

function Native([string]$what) {
  # stops the deps step when a native command fails
  if ($LASTEXITCODE -ne 0) { throw "$what failed (exit $LASTEXITCODE)" }
}

# Downloads are kept in a cache outside the repository, so that a fresh clone does not fetch
# them again: QUICKJX_CACHE, or the Downloads folder itself, where each file is looked for
# first and downloaded only when it is missing. The script copies them into the clone.
if ($env:QUICKJX_CACHE) { $Cache = $env:QUICKJX_CACHE } else { $Cache = Join-Path $env:USERPROFILE 'Downloads' }

# The file in the cache, downloaded and checked when it is missing: its path goes in $CachedPath
function Cached-File([string]$name, [string]$url, [string]$sha) {
  $f = Join-Path $Cache $name
  if (-not (Test-Path $f) -or -not (Check-Sha256 $f $sha)) {
    Write-Output "${name}: downloading to $Cache"
    curl.exe -fsSL -o "$f.part" $url; Native "$name download"
    if (-not (Check-Sha256 "$f.part" $sha)) { throw "${name}: wrong SHA-256" }
    Move-Item -Force "$f.part" $f
  }
  $script:CachedPath = $f
}

# A checkout of a commit in the cache, only of the given paths if there are any
function Cached-Git([string]$name, [string]$url, [string]$commit, $paths) {
  $d = Join-Path $Cache $name
  $marker = Join-Path $d '.quickjx-commit'
  $have = ''
  if (Test-Path $marker) { $have = (Get-Content $marker -Raw).Trim() }
  if ($have -ne $commit) {
    Write-Output "${name}: fetching $commit to $Cache"
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $d
    git init -q $d; Native 'git init'
    git -C $d config core.autocrlf false
    git -C $d remote add origin $url
    if ($paths) { git -C $d sparse-checkout set @paths; Native 'git sparse-checkout' }
    git -C $d fetch -q --depth 1 --filter=blob:none origin $commit 2>&1 | Write-Output; Native "$name fetch"
    git -C $d checkout -q FETCH_HEAD 2>&1 | Write-Output; Native "$name checkout"
    [System.IO.File]::WriteAllText($marker, $commit)
  }
}

# The folder `to` becomes a copy of `from`, without its .git
function Copy-Tree([string]$from, [string]$to) {
  Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $to
  New-Item -ItemType Directory -Force -Path $to | Out-Null
  robocopy $from $to /E /XD .git /NFL /NDL /NJH /NJS /NP /MT:16 | Out-Null
  # robocopy: 0 to 7 mean success
  if ($LASTEXITCODE -ge 8) { throw "copy of $from failed (robocopy exit $LASTEXITCODE)" }
  $global:LASTEXITCODE = 0
}

function Commit-Of([string]$dir) {
  $m = Join-Path $Root (Join-Path $dir '.quickjx-commit')
  if (Test-Path $m) { return (Get-Content $m -Raw).Trim() }
  return ''
}

function Get-Deps {
  New-Item -ItemType Directory -Force -Path $Cache | Out-Null
  Write-Output "cache: $Cache"
  $zig = $script:Zig
  if ($zig -eq '.deps\zig\zig.exe' -and -not (Test-Path (Join-Path $Root $zig))) {
    Cached-File "ziglang-$ZigVersion-windows-x86_64.whl" $ZigWheelUrl $ZigWheelSha256
    $whl = $script:CachedPath
    $tmp = Join-Path $Root '.deps\zig-wheel'
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmp, (Join-Path $Root '.deps\zig')
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    tar.exe -xf $whl -C $tmp; Native 'Zig unpack'
    Move-Item (Join-Path $tmp 'ziglang') (Join-Path $Root '.deps\zig')
    Remove-Item -Recurse -Force $tmp
  }
  Write-Output ("Zig: " + (& $zig version) + " ($zig)")
  if (-not (Test-Path (Join-Path $Root 'vendor\icu\source'))) {
    Cached-File 'icu4c-79.1-sources.tgz' $IcuUrl $IcuSha256
    $tgz = $script:CachedPath
    tar.exe -xzf $tgz -C vendor; Native 'ICU unpack'
  }
  Write-Output 'ICU: vendor\icu\source'
  if ((Commit-Of 'suites\test262\test262') -ne $T262Commit) {
    Cached-Git "test262-$T262Commit" 'https://github.com/tc39/test262' $T262Commit $null
    Write-Output 'test262: copying into suites\test262\test262'
    Copy-Tree (Join-Path $Cache "test262-$T262Commit") (Join-Path $Root 'suites\test262\test262')
  }
  Write-Output "test262: $T262Commit"
  if ((Commit-Of 'suites\typescript\TypeScript') -ne $TsCommit) {
    Cached-Git "TypeScript-$TsCommit" 'https://github.com/microsoft/TypeScript' $TsCommit $TsPaths
    Write-Output 'TypeScript: copying into suites\typescript\TypeScript (about 330 MB)'
    Copy-Tree (Join-Path $Cache "TypeScript-$TsCommit") (Join-Path $Root 'suites\typescript\TypeScript')
  }
  Write-Output "TypeScript: $TsCommit"
}

function Run-Deps {
  $outFile = Join-Path $Root '.deps\step-deps.out'
  $out = New-Object System.IO.StreamWriter($outFile, $false, $Utf8)
  $start = Get-Date
  Note ''
  Note '===== deps: downloads'
  $status = 0
  try { Get-Deps 2>&1 | Write-Lines $out }
  catch { $out.WriteLine("$_"); Note "$_"; $status = 1 }
  $out.Close()
  return (Record-Step 'deps' $status $start $outFile)
}

# Zig: the one on the PATH, whatever its version (the log says which); .deps only without one
$Zig = '.deps\zig\zig.exe'
if (Get-Command zig -ErrorAction SilentlyContinue) { $Zig = 'zig' }
$Icu = '-Dicu=vendor/icu/source'

function Run-Steps($list) {
  foreach ($s in $list) {
    switch ($s) {
      'deps' { if ((Run-Deps) -ne 0) { return } }
      'build' { if ((Run-Step 'build' 'exit' "$Zig build $Icu") -ne 0) { $script:BuildFailed = $true } }
      'cli' { if (-not $script:BuildFailed) { Run-Step 'cli' 'exit' 'binary\qjx.exe suites\cli\run.js' | Out-Null } }
      'typescript' { if (-not $script:BuildFailed) { Run-Step 'typescript' 'exit' 'binary\qjx.exe suites\typescript\run.js' | Out-Null } }
      'engine' {
        # QuickJS-ng's own tests expect the engine without ICU, as in the CI
        if ((Run-Step 'engine-build' 'exit' "$Zig build suites") -eq 0) {
          Run-Step 'api-test' 'exit' 'binary\api-test.exe' | Out-Null
          Run-Step 'engine' $CheckEngine 'binary\run-test262.exe -c suites/quickjs/tests.conf' | Out-Null
        }
      }
      'static' { Run-Step 'static' 'exit' "$Zig build static" | Out-Null }
      'test262' {
        if ((Run-Step 'test262-build' 'exit' "$Zig build suites $Icu") -eq 0) {
          Run-Step 'test262' $CheckTest262 'cd suites\test262 && ..\..\binary\run-test262.exe -c test262.conf -a' | Out-Null
        }
      }
      'bench' {
        # this tree and the base commit, each with qjs and bench-embed (a base older than the suite
        # has no bench-embed, and is measured without it)
        $base = if ($env:QUICKJX_BENCH_BASE) { $env:QUICKJX_BENCH_BASE } else { 'origin/main' }
        $commit = (git rev-parse --verify "$base^{commit}" 2>$null)
        if (-not $commit) { Note "bench: no commit $base"; $script:Failed++; continue }
        $wt = Join-Path $Root '.deps\bench-base'
        if (Test-Path $wt) { $get = "git -C .deps\bench-base checkout -q --detach $commit" } else { $get = "git worktree add -q --detach .deps\bench-base $commit" }
        $cmd = "$Zig build && $Zig build bench && echo base: $base $commit && $get && cd .deps\bench-base && $Zig build && ($Zig build bench 2>nul || echo base: no bench-embed, older than the suite)"
        if ((Run-Step 'bench-build' 'exit' $cmd) -eq 0) {
          $embed = ''
          if (Test-Path (Join-Path $wt 'binary\bench-embed.exe')) { $embed = '--base-embed .deps\bench-base\binary\bench-embed.exe' }
          Run-Step 'bench' 'exit' "binary\qjs.exe suites\bench\run.js --base .deps\bench-base\binary\qjs.exe $embed --save quickjx-bench-windows.json" | Out-Null
        }
      }
      default { Note "unknown step: $s (steps: $($Steps -join ' ') bench)"; $script:Failed++ }
    }
  }
}

$list = @($args)
if ($list.Count -eq 0) { $list = $Steps }
if ($list[0] -ne 'deps' -and $Zig -eq '.deps\zig\zig.exe' -and -not (Test-Path (Join-Path $Root $Zig))) { $list = @('deps') + $list }
$begin = Get-Date
Run-Steps $list
$Details.Close()

$commit = (git rev-parse HEAD 2>$null)
$branch = (git rev-parse --abbrev-ref HEAD 2>$null)
$dirty = (git status --porcelain --untracked-files=no 2>$null)
$head = New-Object System.Collections.Generic.List[string]
$head.Add('QuickJX test run')
$head.Add("commit:  $commit ($branch)")
if ($dirty) { $head.Add('         with local changes') }
$head.Add("system:  $([Environment]::OSVersion.VersionString), $env:PROCESSOR_ARCHITECTURE")
$total = [int]((Get-Date) - $begin).TotalSeconds
$head.Add("date:    $((Get-Date).ToUniversalTime().ToString('yyyy-MM-dd HH:mm')) UTC, ${total}s in all")
if ($script:Failed -eq 0) { $head.Add('result:  all steps passed') } else { $head.Add("result:  $($script:Failed) step(s) failed") }
$head.Add('')
foreach ($l in $Summary) { $head.Add($l) }
$head.Add('')
$head.Add('----- output of each step -----')
[System.IO.File]::WriteAllLines($Log, $head, $Utf8)
[System.IO.File]::AppendAllText($Log, [System.IO.File]::ReadAllText((Join-Path $Root '.deps\details.log'), $Utf8), $Utf8)
Write-Host ''
Write-Host "Log: $Log"
if ($script:Failed -eq 0) { exit 0 } else { exit 1 }
