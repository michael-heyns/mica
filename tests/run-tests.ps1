# Mica test runner.
#
# 1. Checker tests (tests\sema): each test is a single .mica file, or a folder
#    whose .mica files are compiled together as one program.  Expected errors
#    are written in the source on the line where the error is reported:
#        x = y;      // ERROR: unknown name 'y'
#    (several per line:  // ERROR: first // ERROR: second).  The text only has
#    to appear somewhere in the compiler's message.  A test passes when every
#    expected error is reported and no other error is.  A test without ERROR
#    comments must compile cleanly.  Optional golden file: <test>.typed.txt
#    (folder tests: typed.txt) is compared with the output of --dump-typed.
#
# 2. Generator tests (tests\gen): each folder is one program.
#      - folders starting with err_ expect generator errors (// ERROR: ...)
#      - the others are generated, compared with the saved C files in
#        <folder>\golden, compiled with Visual Studio's C compiler (/W4 /WX),
#        run, and the output compared with <folder>\expected.txt.
#
# The C functions come from the *.externs files the compiler loads by itself (see mica --help).
#
# Usage:  powershell -File tests\run-tests.ps1 [-Filter err_*] [-Exe path] [-UpdateGolden]
#         -UpdateGolden rewrites the golden files; review the changes first!

param(
    [string]$Exe = '',
    [string]$Filter = '*',
    [switch]$UpdateGolden
)

$testRoot = $PSScriptRoot
$root     = Split-Path $testRoot -Parent
if ($Exe -eq '') { $Exe = Join-Path $root 'bin\x64\Debug\mica.exe' }

if (-not (Test-Path $Exe)) { Write-Host "compiler not found: $Exe"; exit 2 }
$Exe = (Resolve-Path $Exe).Path      # tests change folders, so a relative path would stop working

# ---- helpers -------------------------------------------------------------

function Get-Expected([string[]]$files) {
    $list = New-Object System.Collections.ArrayList
    foreach ($f in $files) {
        $lines = @(Get-Content $f)          # @(): a one-line file would otherwise give a plain string
        for ($i = 0; $i -lt $lines.Count; $i++) {
            foreach ($m in [regex]::Matches($lines[$i], 'ERROR:\s*(.+?)(?=\s*//\s*ERROR:|\s*$)')) {
                [void]$list.Add([pscustomobject]@{
                    Key = ('{0}:{1}' -f (Split-Path $f -Leaf), ($i + 1)); Text = $m.Groups[1].Value.Trim(); Used = $false })
            }
        }
    }
    return ,$list
}

function Get-Actual($output) {
    $list = New-Object System.Collections.ArrayList
    foreach ($line in $output) {
        if ($line -match '^(.+)\((\d+),(\d+)\): error: (.*)$') {
            [void]$list.Add([pscustomobject]@{
                Key = ('{0}:{1}' -f (Split-Path $Matches[1] -Leaf), $Matches[2]); Text = $Matches[4]; Used = $false; Raw = $line })
        }
    }
    return ,$list
}

function Compare-Errors($expected, $actual) {
    $problems = @()
    foreach ($e in $expected) {
        $hit = $actual | Where-Object { -not $_.Used -and $_.Key -eq $e.Key -and $_.Text.IndexOf($e.Text, [StringComparison]::OrdinalIgnoreCase) -ge 0 } | Select-Object -First 1
        if ($hit) { $hit.Used = $true; $e.Used = $true }
        else { $problems += "  MISSING   $($e.Key): expected an error containing: $($e.Text)" }
    }
    foreach ($a in $actual | Where-Object { -not $_.Used }) { $problems += "  UNEXPECTED $($a.Raw)" }
    return $problems
}

function Same-Text([string]$a, [string]$b) {
    return (($a -replace "`r`n", "`n").TrimEnd() -eq ($b -replace "`r`n", "`n").TrimEnd())
}

$passed = 0
$failed = 0
$skipped = 0

function Report([string]$name, $problems, [string]$note) {
    if ($problems.Count -eq 0) {
        Write-Host ("PASS  {0}  {1}" -f $name, $note)
        $script:passed++
    } else {
        Write-Host ("FAIL  {0}" -f $name)
        $problems | ForEach-Object { Write-Host $_ }
        $script:failed++
    }
}

# ---- 1. checker tests ------------------------------------------------------

$cases = @()
foreach ($item in Get-ChildItem (Join-Path $testRoot 'sema')) {
    if ($item.PSIsContainer) {
        $cases += [pscustomobject]@{
            Name   = $item.Name
            Files  = @(Get-ChildItem $item.FullName -Filter *.mica | Sort-Object Name | ForEach-Object FullName)
            Golden = (Join-Path $item.FullName 'typed.txt')
        }
    } elseif ($item.Extension -eq '.mica') {
        $cases += [pscustomobject]@{
            Name   = $item.BaseName
            Files  = @($item.FullName)
            Golden = (Join-Path $item.DirectoryName ($item.BaseName + '.typed.txt'))
        }
    }
}

foreach ($case in $cases | Where-Object { $_.Name -like $Filter }) {
    $expected = Get-Expected $case.Files
    $output = & $Exe --check @($case.Files) 2>&1 | ForEach-Object { "$_" }
    $exit = $LASTEXITCODE
    $actual = Get-Actual $output
    $problems = @(Compare-Errors $expected $actual)
    if ($exit -notin 0, 1) { $problems += "  compiler crashed (exit $exit)" }
    if ($expected.Count -eq 0 -and $exit -ne 0 -and $actual.Count -eq 0) {
        $problems += "  compiler failed (exit $exit) without a diagnostic: $($output -join ' / ')"
    }

    if ($expected.Count -eq 0 -and $exit -eq 0 -and ((Test-Path $case.Golden -PathType Leaf) -or $UpdateGolden)) {
        $typed = (& $Exe --dump-typed @($case.Files) 2>&1 | ForEach-Object { "$_" }) |
                 ForEach-Object { $_ -replace [regex]::Escape($root + '\'), '' }
        if ($UpdateGolden) { Set-Content -Path $case.Golden -Value $typed }
        elseif (-not (Same-Text ((Get-Content $case.Golden) -join "`n") ($typed -join "`n"))) {
            $problems += "  typed dump differs from $($case.Golden) (rerun with -UpdateGolden after checking it)"
        }
    }
    Report $case.Name $problems ("({0} expected error{1})" -f $expected.Count, $(if ($expected.Count -eq 1) { '' } else { 's' }))
}

# ---- 2. generator tests ------------------------------------------------------

$vcvars = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -property installationPath
    if ($vsPath) {
        $candidate = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path $candidate) { $vcvars = $candidate }
    }
}

$genRoot = Join-Path $testRoot 'gen'
# The programs in the user guide (examples\) are built and run like the generator tests.
$genDirs = @()
if (Test-Path $genRoot) {
    $genDirs += Get-ChildItem $genRoot -Directory | ForEach-Object { [pscustomobject]@{ Name = $_.Name; FullName = $_.FullName } }
}
$exRoot = Join-Path $root 'examples'
if (Test-Path $exRoot) {
    $genDirs += Get-ChildItem $exRoot -Directory | ForEach-Object { [pscustomobject]@{ Name = 'example-' + $_.Name; FullName = $_.FullName } }
}
if ($genDirs.Count -gt 0) {
    foreach ($dir in $genDirs | Where-Object { $_.Name -like $Filter }) {
        $files = @(Get-ChildItem $dir.FullName -Filter *.mica | Sort-Object Name | ForEach-Object FullName)
        $leafs = @($files | ForEach-Object { Split-Path $_ -Leaf })
        $flagFile = Join-Path $dir.FullName 'flags.txt'
        $flags = @(); if (Test-Path $flagFile) { $flags = @(Get-Content $flagFile | Where-Object { $_.Trim() -ne '' }) }
        $out = Join-Path ([IO.Path]::GetTempPath()) ("mica-gen-tests\" + $dir.Name)
        if (Test-Path $out) { Remove-Item $out -Recurse -Force }
        # the generated #line directives contain the absolute path of the test folder
        $srcPath = ($dir.FullName -replace '\\', '/')

        if ($dir.Name -like 'err_*') {
            # expected errors may also be written in a mica.cfg of the test
            $expected = Get-Expected ($files + @(Get-ChildItem $dir.FullName -Filter *.cfg | ForEach-Object FullName))
            Push-Location $dir.FullName
            $output = & $Exe --out $out @flags @leafs 2>&1 | ForEach-Object { "$_" }
            Pop-Location
            $problems = @(Compare-Errors $expected (Get-Actual $output))
            Report $dir.Name $problems ("({0} expected generator error{1})" -f $expected.Count, $(if ($expected.Count -eq 1) { '' } else { 's' }))
            continue
        }

        $problems = @()
        Push-Location $dir.FullName
        $output = & $Exe --out $out @flags @leafs 2>&1 | ForEach-Object { "$_" }
        $micaExit = $LASTEXITCODE
        Pop-Location
        if ($micaExit -ne 0) {
            $problems += "  mica failed (exit $micaExit): $($output -join ' / ')"
            Report $dir.Name $problems ''
            continue
        }

        # generated C against the saved golden files
        $golden = Join-Path $dir.FullName 'golden'
        if ($UpdateGolden) {
            if (Test-Path $golden) { Remove-Item $golden -Recurse -Force }
            New-Item -ItemType Directory -Path $golden | Out-Null
            foreach ($gf in Get-ChildItem $out -File | Where-Object { $_.Extension -in '.c', '.h' }) {
                $text = (Get-Content $gf.FullName -Raw).Replace($srcPath, '<src>')
                [IO.File]::WriteAllText((Join-Path $golden $gf.Name), $text)
            }
        } elseif (Test-Path $golden) {
            $goldenNames = @(Get-ChildItem $golden -File | ForEach-Object Name)
            $genNames = @(Get-ChildItem $out -File | Where-Object { $_.Extension -in '.c', '.h' } | ForEach-Object Name)
            foreach ($n in $genNames | Where-Object { $goldenNames -notcontains $_ }) { $problems += "  generated file not in golden: $n" }
            foreach ($n in $goldenNames) {
                $g = Join-Path $out $n
                if (-not (Test-Path $g)) { $problems += "  golden file not generated: $n"; continue }
                if (-not (Same-Text (Get-Content $g -Raw).Replace($srcPath, '<src>') (Get-Content (Join-Path $golden $n) -Raw))) {
                    $problems += "  generated $n differs from golden (rerun with -UpdateGolden after checking it)"
                }
            }
        }

        # compile with Visual Studio's C compiler, run, compare the output
        $note = ''
        if ($vcvars) {
            # A 'support' folder holds a counting allocator: M_ALLOC/M_FREE are redirected to it
            # (-D on the command line, which mlib.h allows), so the program can report leaks.
            $extra = ''
            $supportDir = Join-Path $dir.FullName 'support'
            $generatedC = @(Get-ChildItem $out -File -Filter *.c | ForEach-Object Name)
            if (Test-Path $supportDir) {
                Copy-Item (Join-Path $supportDir '*') $out
                if (Test-Path (Join-Path $supportDir 'test_support.h')) {
                    $extra = '/FItest_support.h /DM_ALLOC=test_alloc /DM_FREE=test_free'
                }
                # extra compiler options of this test, e.g. -D to replace hardware registers by variables
                $flagsFile = Join-Path $supportDir 'cl_flags.txt'
                if (Test-Path $flagsFile) { $extra = ($extra + ' ' + (Get-Content $flagsFile -Raw).Trim()).Trim() }
            }
            $cmd = "call `"$vcvars`" >nul 2>&1 && cd /d `"$out`" && cl /nologo /W4 /WX /J /std:c17 /I. $extra /Fe:prog.exe *.c > build.txt 2>&1 && .\prog.exe > run.txt 2>&1"
            cmd /c $cmd | Out-Null
            if (-not (Test-Path (Join-Path $out 'prog.exe'))) {
                $problems += "  generated C does not compile cleanly:"
                if (Test-Path (Join-Path $out 'build.txt')) { Get-Content (Join-Path $out 'build.txt') | Select-Object -First 12 | ForEach-Object { $problems += "    $_" } }
            } elseif (Test-Path (Join-Path $dir.FullName 'expected.txt')) {
                $run = Get-Content (Join-Path $out 'run.txt') -Raw
                if (-not (Same-Text $run (Get-Content (Join-Path $dir.FullName 'expected.txt') -Raw))) {
                    $problems += "  program output differs from expected.txt:"
                    Compare-Object (($run -replace "`r`n", "`n") -split "`n") ((Get-Content (Join-Path $dir.FullName 'expected.txt') -Raw) -split "`r?`n") |
                        Select-Object -First 8 | ForEach-Object { $problems += "    $($_.SideIndicator) $($_.InputObject)" }
                }
            }
            # With register overrides (-D...) the real register definitions were never compiled:
            # build the generated files once more without them (compile only: the addresses are not real).
            if ((Test-Path $supportDir) -and (Test-Path (Join-Path $supportDir 'cl_flags.txt')) -and $problems.Count -eq 0) {
                $realDir = Join-Path $out 'real'
                New-Item -ItemType Directory -Path $realDir -Force | Out-Null
                foreach ($f in Get-ChildItem $out -File | Where-Object { $_.Extension -in '.h' -or $generatedC -contains $_.Name }) { Copy-Item $f.FullName $realDir }
                $realExtra = ''
                $realFlagsFile = Join-Path $supportDir 'real_flags.txt'
                if (Test-Path $realFlagsFile) { $realExtra = (Get-Content $realFlagsFile -Raw).Trim() }
                $realCmd = "call `"$vcvars`" >nul 2>&1 && cd /d `"$realDir`" && cl /nologo /W4 /WX /J /std:c17 /I. $realExtra /c $($generatedC -join ' ') > build.txt 2>&1"
                cmd /c $realCmd | Out-Null
                if ($LASTEXITCODE -ne 0) {
                    $problems += "  generated C does not compile cleanly with the real register addresses:"
                    Get-Content (Join-Path $realDir 'build.txt') | Select-Object -First 10 | ForEach-Object { $problems += "    $_" }
                }
            }
            $note = '(generated, compiled with /W4 /WX, run, output compared)'
        } else {
            $note = '(generated and compared; SKIPPED compile: Visual Studio C compiler not found)'
            $skipped++
        }
        Report $dir.Name $problems $note
    }
}

# ---- 3. configuration lookup: MICA_CONFIG and --set ----------------------------

if ('config_env' -like $Filter) {
    $envSrc = Join-Path $testRoot 'env\main.mica'
    $tmpCfg = Join-Path ([IO.Path]::GetTempPath()) 'mica-env-test'
    if (Test-Path $tmpCfg) { Remove-Item $tmpCfg -Recurse -Force }
    New-Item -ItemType Directory -Path $tmpCfg | Out-Null
    Copy-Item (Join-Path $root 'config\std.externs') $tmpCfg
    Add-Content (Join-Path $tmpCfg 'extra.externs') 'extern int my_custom(int x);'
    $problems = @()
    $saved = $env:MICA_CONFIG

    # without MICA_CONFIG the default config does not know my_custom
    Remove-Item Env:\MICA_CONFIG -ErrorAction SilentlyContinue
    $out1 = & $Exe --check $envSrc 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 1 -or -not ($out1 -match "unknown name 'my_custom'")) { $problems += "  default config should not know my_custom: $($out1 -join ' / ')" }

    # with MICA_CONFIG pointing at a folder that has it, the program checks
    $env:MICA_CONFIG = $tmpCfg
    $out2 = & $Exe --verbose --check $envSrc 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0) { $problems += "  MICA_CONFIG folder was not used: $($out2 -join ' / ')" }
    elseif (-not ($out2 -match 'extra\.externs')) { $problems += "  --verbose did not list extra.externs: $($out2 -join ' / ')" }

    # a MICA_CONFIG that does not exist warns, then the normal lookup is used
    $env:MICA_CONFIG = Join-Path $tmpCfg 'no-such-folder'
    $out3 = & $Exe --check (Join-Path $testRoot 'gen\hello\MyProgram.mica') 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0 -or -not ($out3 -match 'does not exist')) { $problems += "  missing MICA_CONFIG folder should warn and fall back: $($out3 -join ' / ')" }

    if ($saved) { $env:MICA_CONFIG = $saved } else { Remove-Item Env:\MICA_CONFIG -ErrorAction SilentlyContinue }

    # --set overrides everything: with the limits switched off, the big class lives on the stack again
    $bigDir = Join-Path $genRoot 'bigobj'
    $setOut = Join-Path ([IO.Path]::GetTempPath()) 'mica-gen-tests\config_set'
    if (Test-Path $setOut) { Remove-Item $setOut -Recurse -Force }
    Push-Location $bigDir
    & $Exe --out $setOut --set stack_object_limit=0 --set global_object_limit=0 classes.mica helpers.mica main.mica 2>&1 | Out-Null
    $setExit = $LASTEXITCODE
    Pop-Location
    $mainC = Join-Path $setOut 'main.c'
    if ($setExit -ne 0 -or -not (Test-Path $mainC)) { $problems += "  --set run failed (exit $setExit)" }
    elseif ((Get-Content $mainC -Raw) -notmatch 'Big b;' ) { $problems += "  --set stack_object_limit=0 did not put Big b on the stack" }

    $bad = & $Exe --check --set stack_object_limit=oops $envSrc 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 1 -or -not ($bad -match 'whole number of bytes')) { $problems += "  a bad --set value should be reported: $($bad -join ' / ')" }
    $bad = & $Exe --check --set float_type=half $envSrc 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 1 -or -not ($bad -match "float_type must be 'float' or 'double'")) { $problems += "  a bad float_type should be reported: $($bad -join ' / ')" }

    # a program that uses 'critical' must define M_CRITICAL_ENTER/EXIT: without them the C build stops with an #error
    if ($vcvars) {
        $critDir = Join-Path $genRoot 'critical'
        $critOut = Join-Path ([IO.Path]::GetTempPath()) 'mica-gen-tests\config_critical'
        if (Test-Path $critOut) { Remove-Item $critOut -Recurse -Force }
        Push-Location $critDir
        & $Exe --out $critOut main.mica 2>&1 | Out-Null
        Pop-Location
        $critCmd = "call `"$vcvars`" >nul 2>&1 && cd /d `"$critOut`" && cl /nologo /I`"$critDir\support`" /c main.c > build.txt 2>&1"
        cmd /c $critCmd | Out-Null
        $critBuild = if (Test-Path (Join-Path $critOut 'build.txt')) { Get-Content (Join-Path $critOut 'build.txt') -Raw } else { '' }
        if ($critBuild -notmatch 'M_CRITICAL_ENTER') { $problems += "  without M_CRITICAL_ENTER the C build should stop with an #error, but got: $critBuild" }
    }

    Report 'config_env' $problems '(MICA_CONFIG lookup, fallback warning, --set, missing M_CRITICAL_ENTER)'
}

# ---- 4. stack usage analysis (tests\stack) -----------------------------------------
# Folders starting with err_ expect errors (// ERROR: ... in the .mica files or the mica.cfg).
# The others run  mica --check --stack-report  and compare the report with expected.txt
# (-UpdateGolden rewrites it: check the numbers by hand first!).

$stackRoot = Join-Path $testRoot 'stack'
if (Test-Path $stackRoot) {
    foreach ($dir in Get-ChildItem $stackRoot -Directory | Where-Object { $_.Name -like $Filter }) {
        $files = @(Get-ChildItem $dir.FullName -Filter *.mica | Sort-Object Name | ForEach-Object FullName)
        $leafs = @($files | ForEach-Object { Split-Path $_ -Leaf })
        Push-Location $dir.FullName
        if ($dir.Name -like 'err_*') {
            $expected = Get-Expected ($files + @(Get-ChildItem $dir.FullName -Filter *.cfg | ForEach-Object FullName))
            $output = & $Exe --check @leafs 2>&1 | ForEach-Object { "$_" }
            Pop-Location
            $problems = @(Compare-Errors $expected (Get-Actual $output))
            Report $dir.Name $problems ("({0} expected error{1})" -f $expected.Count, $(if ($expected.Count -eq 1) { '' } else { 's' }))
        } else {
            $output = (& $Exe --check --stack-report @leafs 2>&1 | ForEach-Object { "$_" }) -join "`n"
            $exit = $LASTEXITCODE
            Pop-Location
            $expFile = Join-Path $dir.FullName 'expected.txt'
            $problems = @()
            if ($UpdateGolden) { Set-Content -Path $expFile -Value $output }
            elseif (-not (Test-Path $expFile)) { $problems += "  no expected.txt (run with -UpdateGolden after checking the report)" }
            elseif (-not (Same-Text $output ((Get-Content $expFile) -join "`n"))) {
                $problems += "  the stack report differs from expected.txt:"
                Compare-Object (($output) -split "`n") @(Get-Content $expFile) | Select-Object -First 10 |
                    ForEach-Object { $problems += "    $($_.SideIndicator) $($_.InputObject)" }
            }
            if ($exit -ne 0) { $problems += "  mica exited with $exit" }
            Report $dir.Name $problems '(stack report compared with expected.txt)'
        }
    }
}

Write-Host ''
Write-Host ("{0} passed, {1} failed{2}" -f $passed, $failed, $(if ($skipped -gt 0) { ", $skipped without compile step" } else { '' }))
if ($failed -gt 0) { exit 1 }
exit 0
