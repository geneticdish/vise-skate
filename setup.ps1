# vise-skate setup: rebuild the game-derived files from YOUR OWN GTA VI files, then build the plugin.
# Easier: double-click "Setup - Developer.cmd" (or "Setup - Player.cmd"; the setup wizard, setup-gui.ps1: folder pickers, live checks, progress bars).
#
#   .\setup.ps1                     check dependencies, generate what is missing into generated\, build (Release)
#   .\setup.ps1 -Force              regenerate every generated file even if it exists
#   .\setup.ps1 -WorldData          also build the whole-map data: the world collision cache (exact map collision tiles:
#                                   the world collision source), map rails, vehicle / prop collision templates; tens of
#                                   minutes, ~2 GB; installed by install.ps1. Without it: live sampling only.
#   .\setup.ps1 -SkateData          also convert your Skate 3 disc (SkateDisc: ISO or extracted folder) into SkateDataDir
#                                   (assets\ + audio\; the Skate simulation, sounds, HUD). Minutes; needs the pinned donor
#                                   engine tools in downloads\, a Python with numpy + Pillow (SkatePython), ~2 GB.
#   .\setup.ps1 -Fetch              download the missing downloads\ files this run needs first (downloads.json; as the
#                                   wizard's Downloads page does). Without it setup never downloads: a missing file
#                                   fails its step with where to get it.
#   .\setup.ps1 -Install            then install into your VISE folder (install.ps1; VisePath: the folder holding vise_core.dll)
#   .\setup.ps1 -CheckOnly          only check the dependencies (with -SkateData: also the Skate data ones)
#   .\setup.ps1 -SkipGenerate / -SkipBuild   (-SkipBuild skips the runtime and the plugin build)
#   .\setup.ps1 -From <step>        skip the steps before <step> (ids: python, runtime, skatedata, census, gen-tool, gen-zdr,
#                                   gen-boards, gen-ramps, gen-previews, gen-parkrails, world-index, world-cache, world-rails,
#                                   world-bounds, plugin, install); the dependency check always runs. The wizard's Retry.
#   .\setup.ps1 -Mode Player|Dev    Player (default in a release folder, whose bin\ holds the prebuilt plugin, runtime,
#                                   xex_image and skate-xma): no compilers; Python (the portable one from downloads\ when
#                                   none with numpy + Pillow is found: tools\get-python.ps1), -SkateData, the board model,
#                                   -WorldData, -Install. Dev (default in a source checkout): the full flow.
#   .\setup.ps1 -Stance Regular|Goofy   passed to install.ps1 (the ini's presentation_flags bit 3)
#   .\setup.ps1 -Protocol           machine-readable progress lines for the wizard (tools\setup-ui.ps1 documents them)
#
# Output: in a console, a step-by-step text UI (step headers, progress bars, a tick per step with its time, a summary).
# Configuration: setup.config.ps1 (copy setup.config.example.ps1, or let the wizard write it), or environment
# variables VISE_SKATE_<Name>.
# Steps (each one logs what it does; see docs/setup.md):
#   1. deps: game dump (1.0.2.1 exe), vicerpf, Python 3.12+, CMake 3.24+, cargo, VISE SDK, runtime\ sources
#      (tools\setup-checks.ps1, shared with the wizard)
#   2. runtime: cargo build --release in runtime\ (SkateVRuntime.dll + xex_image.exe; Apache-2.0, vendored SK8V runtime +
#      patched Skate engine, toolchain pinned by runtime\rust-toolchain.toml)
#   2b. skatedata (-SkateData): donor tools + skate-xma (source zips from downloads\, unpacked into work\upstream), then tools\skate3\prepare-skate.py (disc, convert, audio,
#      audio-tuning) -> SkateDataDir
#   2c. census: rail census tool tools\gen\skate_rail_census built against runtime\skatev-runtime (target in generated\work)
#   2d. gen-tool: tools\vise-skate-gen (Rust) built with cargo (Dev; a release ships bin\vise-skate-gen.exe); the steps
#      marked vise-skate-gen below run it, or their Python generator with -PythonGen or when the exe is missing
#   3. generators (tools\gen, Python, stdlib only), in this order:
#        a. gen-zdr       vise-skate-gen board-zdr    -> generated\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr
#                         (-PythonGen: gen_skateboard_zdr.py, same bytes)
#        b. gen-boards    vise-skate-gen board-models -> generated\data\board_models.json (board picker catalogue;
#                         -PythonGen: gen_skate_board_models.py, same bytes)
#        c. gen-ramps     vise-skate-gen ramp-models  -> generated\data\ramp_models.bin (+ ramp_models.json)
#        d. gen-previews  vise-skate-gen previews     -> generated\data\skate_previews.bin (needs b + c)
#        e. gen-parkrails vise-skate-gen park-rails   -> generated\data\park_rails.bin (+ park_assets.json; needs the
#                                                        census tool: 2c, or bin\skate_rail_census.exe in a release)
#      c-e are the plugin's runtime data files (2026-12-09 runtime-data: read at startup from plugins\skate\data\,
#      nothing game-derived is compiled into vise-skate.asi); their Python (-PythonGen) also writes reference headers
#      into generated\include\ (tests, tools; the plugin does not include them; skate_data_test is skipped without
#      them). Both modes run them.
#      (The old ss_24 park prebake cells, gen_skate_park_prebake.py, are retired 2026-12-09: they overrode the exact
#      world cache. The module stays as a library of gen_skate_world_cache.py; the ini has bake_prebake=0.)
#      -WorldData adds (the world cache is the world collision source; recommended):
#        g. world-index   vise-skate-gen.exe placement-index (prop placement index, used by h; -PythonWorldData:
#                         gen_skate_object_rails.py index, same rows)
#        h. world-cache   vise-skate-gen.exe world-cache   -> generated\world\worldcache\tiles\*.skwc
#                         (Rust, tools\vise-skate-gen; Dev builds it in step gen-tool, a release ships it in bin\;
#                         -PythonWorldData: gen_skate_world_cache.py, the reference, writes the same bytes)
#        i. world-rails   vise-skate-gen.exe map-rails     -> generated\world\rails_prebake\*.bin (-PythonWorldData:
#                         gen_skate_map_rails.py, same cells)
#        j. world-bounds  vise-skate-gen.exe entity-bounds --vehicles -> generated\world\bounds\*.svwc / *.rails
#                         (-PythonWorldData: gen_skate_entity_bounds.py --vehicles, same files)
#   4. plugin: cmake configure + build: build\Release\vise-skate.asi (VISE_SDK_DIR from the configuration, runtime\include)
#   5. install (-Install): install.ps1 (copies the .asi, ini, runtime\target\release\SkateVRuntime.dll and generated data,
#      generated\data\*.bin -> plugins\skate\data\)
param(
    [switch]$Force, [switch]$WorldData, [switch]$SkateData, [switch]$Install,
    [switch]$CheckOnly, [switch]$SkipGenerate, [switch]$SkipBuild, [string]$Config = '', [string]$From = '',
    [switch]$Protocol, [ValidateSet('', 'Player', 'Dev')][string]$Mode = '', [ValidateSet('', 'Regular', 'Goofy')][string]$Stance = '',
    # -PythonWorldData: the world-data steps ported to tools\vise-skate-gen (Rust, same output, minutes instead of tens
    # of minutes) run their Python reference generators in tools\gen instead; kept until two releases pass.
    # -Fetch: download the missing downloads.json items this run needs (the wizard's Download buttons do the same).
    # -PythonGen: every step ported to vise-skate-gen (board model, board catalogue and the world data) runs its Python
    # reference instead (implies -PythonWorldData).
    [switch]$PythonWorldData, [switch]$Fetch, [switch]$PythonGen
)
if ($PythonGen) { $PythonWorldData = [switch]$true }
$ErrorActionPreference = 'Stop'
$Repo = $PSScriptRoot
if ($Protocol) { $env:VISE_SKATE_PROTOCOL = '1' }

# ---- configuration ------------------------------------------------------------------------------------------------
. (Join-Path $Repo 'tools\skate-config.ps1')
. (Join-Path $Repo 'tools\setup-checks.ps1')
. (Join-Path $Repo 'tools\setup-ui.ps1')
$C = Get-SkateConfig $Repo $Config
$Gen = $C.GeneratedDir
# Player mode (a release folder: bin\ holds the prebuilt plugin, runtime, xex_image and skate-xma): no compilers, no
# build; the generators the plugin reads at run time (board model, world data), the Skate 3 conversion, the install.
# Dev mode (a source checkout): the full flow. Default: Player when bin\ holds the binaries.
if (-not $Mode) { $Mode = Get-VsMode $Repo }
$Player = $Mode -eq 'Player'
if ($Player) { $SkipBuild = $true }
$Bin = Join-Path $Repo 'bin'

# ---- the plan: every step this run goes through (estimates in seconds; earlier runs' times replace them) -----------
# world-cache: vise-skate-gen.exe (Rust) unless -PythonWorldData (estimates for an 8-thread PC: tools\vise-skate-gen\README)
# Rust estimates measured in the 2026-12-10 release test (Player, 32 threads); setup-times.json replaces them after a run
$WorldCacheEst = if ($PythonWorldData) { 3300 } else { 360 }
$WorldIndexEst = if ($PythonWorldData) { 300 } else { 15 }
$WorldRailsEst = if ($PythonWorldData) { 900 } else { 120 }
$WorldBoundsEst = if ($PythonWorldData) { 600 } else { 10 }
$plan = @(@{ Id = 'deps'; Title = 'Check dependencies'; Est = 5 })
if (-not $CheckOnly -and -not (Test-Path (Join-Path $Gen 'work\names.txt'))) { $plan += @{ Id = 'names'; Title = 'Archive name list (vicerpf)'; Est = 200 } }
if (-not $CheckOnly -and $Player) {
    # Python only for the Skate 3 conversion: the release's generators are bin\vise-skate-gen.exe
    if ($SkateData) { $plan += @(@{ Id = 'python'; Title = 'Python (portable one if needed)'; Est = 60 }, @{ Id = 'skatedata'; Title = 'Convert your Skate 3 data'; Est = 300 }) }
    if (-not $SkipGenerate) {
        $plan += @{ Id = 'gen-zdr'; Title = 'Board model (.zdr)'; Est = 5 }
        # 2026-12-09 runtime-data: the plugin's data files (ramp models, card previews, park rails) come from the
        # player's own game files too (the park rails need bin\skate_rail_census.exe, shipped in the release)
        $plan += @(
            @{ Id = 'gen-boards'; Title = 'Board catalogue'; Est = 5 },
            @{ Id = 'gen-ramps'; Title = 'Ramp models'; Est = 5 },
            @{ Id = 'gen-previews'; Title = 'Card previews'; Est = 90 },
            @{ Id = 'gen-parkrails'; Title = 'Skate park rails'; Est = 80 })
        if ($WorldData) {
            $plan += @(
                @{ Id = 'world-index'; Title = 'Prop placement index'; Est = $WorldIndexEst },
                @{ Id = 'world-cache'; Title = 'World collision cache'; Est = $WorldCacheEst },
                @{ Id = 'world-rails'; Title = 'Map grind rails'; Est = $WorldRailsEst },
                @{ Id = 'world-bounds'; Title = 'Vehicle / prop templates'; Est = $WorldBoundsEst })
        }
    }
    if ($Install) { $plan += @{ Id = 'install'; Title = 'Install into the VISE folder'; Est = 60 } }
} elseif (-not $CheckOnly) {
    if (-not $SkipBuild) { $plan += @{ Id = 'runtime'; Title = 'Build the Skate runtime (cargo)'; Est = 420 } }
    if ($SkateData) { $plan += @{ Id = 'skatedata'; Title = 'Convert your Skate 3 data'; Est = 300 } }
    if (-not $SkipGenerate) {
        $plan += @(
            @{ Id = 'census'; Title = 'Build the rail census tool'; Est = 120 })
        if (-not $PythonGen) { $plan += @{ Id = 'gen-tool'; Title = 'Build vise-skate-gen (cargo)'; Est = 90 } }
        $plan += @(
            @{ Id = 'gen-zdr'; Title = 'Board model (.zdr)'; Est = 5 },
            @{ Id = 'gen-boards'; Title = 'Board catalogue'; Est = 5 },
            @{ Id = 'gen-ramps'; Title = 'Ramp models'; Est = 5 },
            @{ Id = 'gen-previews'; Title = 'Card previews'; Est = 90 },
            @{ Id = 'gen-parkrails'; Title = 'Skate park rails'; Est = 80 })
        if ($WorldData) {
            $plan += @(
                @{ Id = 'world-index'; Title = 'Prop placement index'; Est = $WorldIndexEst },
                @{ Id = 'world-cache'; Title = 'World collision cache'; Est = $WorldCacheEst },
                @{ Id = 'world-rails'; Title = 'Map grind rails'; Est = $WorldRailsEst },
                @{ Id = 'world-bounds'; Title = 'Vehicle / prop templates'; Est = $WorldBoundsEst })
        }
    }
    if (-not $SkipBuild) { $plan += @{ Id = 'plugin'; Title = 'Build the plugin (CMake)'; Est = 120 } }
    if ($Install) { $plan += @{ Id = 'install'; Title = 'Install into the VISE folder'; Est = 60 } }
}
if ($From -and -not ($plan | Where-Object { $_.Id -eq $From })) {
    throw "-From '$From': no such step in this run (steps: $(($plan | ForEach-Object { $_.Id }) -join ', '))"
}
Initialize-VsUi $plan (Join-Path $Gen 'work\setup-times.json')

$script:fromReached = -not $From
# Starts step $Id, or reports it skipped (before -From); $true = run it.
function Enter-Step([string]$Id) {
    if (-not $script:fromReached -and $Id -ne 'deps') {
        if ($Id -eq $From) { $script:fromReached = $true }
        else { Start-VsStep $Id; End-VsStep skip 'before -From'; return $false }
    }
    Start-VsStep $Id
    $true
}

# Native tools write progress to stderr: run them with 'Continue' so PowerShell 5.1 does not stop on it; every output
# line goes through Receive-VsChildLine (log + progress); returns the exit code.
function Invoke-Native([string]$exe, [string[]]$argv) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $exe @argv 2>&1 | ForEach-Object { Receive-VsChildLine "$_" } } finally { $ErrorActionPreference = $old }
    $LASTEXITCODE
}

$ok = $false
try {
    # ---- 1. dependency checks (tools\setup-checks.ps1) -------------------------------------------------------------
    [void](Enter-Step 'deps')
    $problems = @()
    function Test-Dep([string]$name, [scriptblock]$check) {
        try {
            $r = & $check
            if ($r.Warn) { Write-VsCheck $name warn "$($r.Text): $($r.Warn)" } else { Write-VsCheck $name ok $r.Text }
        } catch { $script:problems += "$name : $($_.Exception.Message)"; Write-VsCheck $name fail $_.Exception.Message }
    }
    Test-Dep 'game' { Test-VsGameDir $C.GameDir }
    # a release may carry vicerpf.exe (MIT) in bin\
    if ($Player -and -not (Resolve-VsTool $C.Vicerpf) -and (Test-Path (Join-Path $Bin 'vicerpf.exe'))) { $C.Vicerpf = Join-Path $Bin 'vicerpf.exe' }
    Test-Dep 'vicerpf' { $r = Test-VsVicerpf $C.Vicerpf; $C.Vicerpf = $r.Value; $r }
    $Runtime = Join-Path $Repo 'runtime'
    $RuntimeDll = Join-Path $Runtime 'target\release\SkateVRuntime.dll'
    $script:PortablePy = $false
    if ($Player) {
        # one Python (3.12+, numpy, Pillow) for everything; none found = the 'python' step downloads the portable one
        $pp = Test-VsPlayerPython $C.Python $Repo
        if ($pp.Value) { $C.Python = $pp.Value; $C.SkatePython = $pp.Value; Write-VsCheck 'python' ok $pp.Text }
        else { $C.Python = ''; Write-VsCheck 'python' warn $pp.Warn }
        Test-Dep 'prebuilt' { Test-VsPrebuilt $Repo }
    } else {
        Test-Dep 'python' { $r = Test-VsPython $C.Python; $C.Python = $r.Value; $r }
        Test-Dep 'cmake' { $r = Test-VsCMake $C.CMake $C.Generator; $C.CMake = $r.Value; $r }
        Test-Dep 'cargo' { $r = Test-VsCargo $C.Cargo; $C.Cargo = $r.Value; $r }
        Test-Dep 'VISE SDK' { Test-VsViseDir $C.ViseDir }
        Test-Dep 'runtime' { Test-VsRuntime $Repo }
    }
    if ($SkateData) {
        $pins = Get-VsSkatePins $Repo
        $DonorPin = $pins.Donor; $Sk8vPin = $pins.Sk8v
        Test-Dep 'Skate 3' { $r = Test-VsSkateDisc $C.SkateDisc; [void](Test-VsSkateDataDir $C.SkateDataDir $true); $r.Text = "$($r.Text) -> $($C.SkateDataDir)"; $r }
        if (-not $Player) { Test-Dep 'SkatePython' { $r = Test-VsSkatePython $C.SkatePython; $C.SkatePython = $r.Value; $r } }
        Test-Dep 'donor' { Test-VsDonor $C.SkateDonorDir $DonorPin }
        if (-not ($Player -and -not $C.SkateXma)) { Test-Dep 'skate-xma' { Test-VsSkateXma $C.SkateXma $Sk8vPin } }
    }
    if ($Install) { Test-Dep 'VISE folder' { Test-VsVisePath $C.VisePath } }
    if ($problems) {
        Write-Host "`n$($problems.Count) dependency problem(s):" -ForegroundColor Red
        $problems | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
        Write-Host 'Fix them in setup.config.ps1 (see setup.config.example.ps1, or run "Setup - Developer.cmd") and run setup.ps1 again.'
        throw "$($problems.Count) dependency problem(s): $(($problems | ForEach-Object { ($_ -split ' : ')[0] }) -join ', ')"
    }
    End-VsStep done 'all found'
    if ($CheckOnly) { $ok = $true; Complete-VsRun $true 'All dependencies found.'; return }

    # The generators read these (tools\gen\skate_paths.py); VISE_SKATE_PROGRESS makes them print '##VS progress' lines.
    $env:VISE_SKATE_GAME = $C.GameDir
    $env:VISE_SKATE_VICERPF = $C.Vicerpf
    $env:VISE_SKATE_GENERATED = $Gen
    $env:VISE_SKATE_BIN = $C.VisePath
    $env:VISE_SKATE_PROGRESS = '1'
    $env:PYTHONUNBUFFERED = '1'
    $GenDir = Join-Path $Repo 'tools\gen'

    # vicerpf (and vise-skate-gen through vicerpf-core) find archive entries by name: our own list in generated\work,
    # never %LOCALAPPDATA%\vicerpf\names.txt (absent on a new PC; apps can see their own copy of it). Built once, no
    # network: ViceViewerVI's list (the 'names' download) + the game's own lists (--no-scan: ~4 min, 95 % named).
    $env:VICERPF_NAMES = Join-Path $Gen 'work\names.txt'
    if (-not (Test-Path -LiteralPath $env:VICERPF_NAMES) -and (Enter-Step 'names')) {
        $gz = Get-VsStaged $Repo 'names' $Fetch
        $txt = Join-Path $Gen 'work\vv-names.txt'
        New-Item -ItemType Directory -Force -Path (Split-Path $txt) | Out-Null
        $in = [IO.File]::OpenRead($gz); $out = [IO.File]::Create($txt)
        try { (New-Object IO.Compression.GZipStream($in, [IO.Compression.CompressionMode]::Decompress)).CopyTo($out) } finally { $out.Close(); $in.Close() }
        Write-VsProgress -1 'vicerpf names build'
        $rc = Invoke-Native $C.Vicerpf @('--names', "$env:VICERPF_NAMES.tmp", 'names', 'build', $C.GameDir, '--offline', '--no-scan', '--add', $txt)
        if ($rc -ne 0) { throw "vicerpf names build failed (exit $rc)" }
        Move-Item -Force -LiteralPath "$env:VICERPF_NAMES.tmp" -Destination $env:VICERPF_NAMES
        End-VsStep done "$((Get-Item -LiteralPath $env:VICERPF_NAMES).Length) bytes"
    }

    function Invoke-Gen([string]$id, [string[]]$outputs, [string]$script, [string[]]$genArgs) {
        if (-not (Enter-Step $id)) { return }
        $have = $outputs -and -not ($outputs | Where-Object { -not (Test-Path $_) })
        if ($have -and -not $Force) { End-VsStep skip 'exists; -Force regenerates'; return }
        Write-Host "  run   $script $($genArgs -join ' ')"
        Write-VsProgress -1 "python $script"
        # -I (isolated) for a normal Python; the portable one runs with PYTHONHOME pinned (set in the python step).
        $flag = if ($script:PortablePy) { '-s' } else { '-I' }
        $rc = Invoke-Native $C.Python (@($flag, (Join-Path $GenDir $script)) + $genArgs)
        if ($rc -ne 0) { throw "$script failed (exit $rc)" }
        foreach ($o in $outputs) { if (-not (Test-Path $o)) { throw "$script finished but $o is missing" } }
        End-VsStep done
    }
    # cargo prints one 'Compiling <crate>' line per crate: counted against the packages in Cargo.lock.
    function Set-CargoCounter([string]$lock) {
        $n = if (Test-Path $lock) { @(Select-String -LiteralPath $lock -Pattern '^\[\[package\]\]').Count } else { 100 }
        Set-VsLineCounter '^\s*Compiling ' $n 'crate'
    }

    # ---- player: Python (the official embeddable one from downloads\, by tools\get-python.ps1, when none is suitable) -
    if ($Player -and $SkateData -and (Enter-Step 'python')) {
        if ($C.Python) { End-VsStep skip "found: $($C.Python)" }
        else {
            foreach ($id in 'python', 'numpy', 'pillow') { [void](Get-VsStaged $Repo $id $Fetch) }   # missing: this step fails saying where to get it
            $rc = Invoke-Native (Get-Process -Id $PID).Path @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'tools\get-python.ps1'))
            if ($rc -ne 0) { throw 'setting up the portable Python failed (log above)' }
            $C.Python = Get-VsPortablePython $Repo; $C.SkatePython = $C.Python
            End-VsStep done $C.Python
        }
    }
    if ($Player -and -not $C.Python -and (Test-Path (Get-VsPortablePython $Repo))) { $C.Python = Get-VsPortablePython $Repo; $C.SkatePython = $C.Python }
    if ($Player -and $C.Python -and ((Split-Path $C.Python) -eq (Split-Path (Get-VsPortablePython $Repo)))) {
        # the portable Python: pinned to its own folder, no user site-packages (tools\get-python.ps1)
        $script:PortablePy = $true
        $env:PYTHONHOME = Split-Path $C.Python; $env:PYTHONNOUSERSITE = '1'
    }

    # ---- 2. runtime (SkateVRuntime.dll, Rust; runtime\ is Apache-2.0, see runtime\NOTICE) -------------------------
    if (-not $SkipBuild -and (Enter-Step 'runtime')) {
        # From runtime\: rustup picks the toolchain from the current folder's rust-toolchain.toml (1.98.1, as SK8V
        # pins), not from --manifest-path.
        Set-CargoCounter (Join-Path $Runtime 'Cargo.lock')
        Push-Location $Runtime
        try { $rc = Invoke-Native $C.Cargo @('build', '--release') } finally { Pop-Location }
        if ($rc -ne 0) { throw 'runtime build failed (cargo, log above)' }
        Get-Item $RuntimeDll | Format-Table Name, Length, LastWriteTime -AutoSize | Out-String -Stream | Where-Object { $_ } | ForEach-Object { Write-Host "    $_" }
        End-VsStep done
    }

    # ---- 2b. Skate 3 data (-SkateData) -------------------------------------------------------------------------------
    if ($SkateData -and (Enter-Step 'skatedata')) {
        $upstream = Join-Path $Gen 'work\upstream'
        New-Item -ItemType Directory -Force $upstream | Out-Null
        # The donor engine's tools (tools/asset_pipeline, Apache-2.0 by grant; the rest of the tree is only run in place):
        # the pinned commit's source zip from downloads\ (checked), unpacked into work\upstream (tools\setup-checks.ps1).
        Write-VsProgress 1 'donor engine tools'
        $donor = $C.SkateDonorDir
        if (-not $donor) { $donor = Expand-VsPinned $Repo $upstream 'donor' $Fetch }
        $donorHead = Get-VsPinnedHead $donor
        if ($donorHead -ne $DonorPin.commit) { throw "donor checkout $donor is at $donorHead, expected $($DonorPin.commit)" }
        Write-Host "    donor $donor @ $($DonorPin.commit.Substring(0, 9))"
        # skate-xma.exe (SK8V's LGPL-2.1+ EA-XMA decoder; not vendored): built from SK8V's upstream unless SkateXma is set.
        Write-VsProgress 8 'skate-xma decoder'
        $xma = $C.SkateXma
        if (-not $xma -and $Player) { $xma = Join-Path $Bin 'skate-xma.exe' }   # a release ships it prebuilt (LGPL, licenses\skate-xma)
        if (-not $xma) {
            $xmaBuild = Join-Path $Gen 'work\skate-xma'
            $xma = Join-Path $xmaBuild 'target\release\skate-xma.exe'
            if (-not (Test-Path $xma) -or $Force) {
                $sk8v = Expand-VsPinned $Repo $upstream 'sk8v' $Fetch
                # Built outside SK8V's workspace (its other members are not checked out).
                $crate = Join-Path $xmaBuild 'crate'
                if (Test-Path $crate) { Remove-Item -Recurse -Force $crate }
                Copy-Item -Recurse (Join-Path $sk8v 'rust\skate-xma') $crate
                Set-VsProgressRange 8 15; Set-VsLineCounter '^\s*Compiling ' 40 'crate'
                $rc = Invoke-Native $C.Cargo @('build', '--release', '--manifest-path', (Join-Path $crate 'Cargo.toml'), '--target-dir', (Join-Path $xmaBuild 'target'))
                if ($rc -ne 0) { throw 'skate-xma build failed' }
                $script:VsUi.Counter = $null
            }
        }
        $xex = if ($Player) { Join-Path $Bin 'xex_image.exe' } else { Join-Path $Runtime 'target\release\xex_image.exe' }
        if (-not (Test-Path $xex)) { throw "$xex missing (the runtime build makes it; run without -SkipBuild)" }
        $env:VISE_SKATE_DONOR = $donor
        $old = $env:PYTHONDONTWRITEBYTECODE; $env:PYTHONDONTWRITEBYTECODE = '1'
        try {
            # Not -I: the donor's exports start child scripts that find the donor through PYTHONPATH.
            $prep = @('-B', (Join-Path $Repo 'tools\skate3\prepare-skate.py'), '--skate', $C.SkateDisc, '--out', $C.SkateDataDir,
                      '--work', (Join-Path $Gen 'work\skate3'), '--decoder', $xma, '--xex-tool', $xex)
            if ($Force) { $prep += @('--redo', 'disc') }
            Set-VsProgressRange 15 100
            if ((Invoke-Native $C.SkatePython $prep) -ne 0) { throw 'Skate 3 data preparation failed (log above)' }
            End-VsStep done "-> $($C.SkateDataDir)"
        } finally { $env:PYTHONDONTWRITEBYTECODE = $old }
    }

    if (-not $SkipGenerate) {
        New-Item -ItemType Directory -Force $Gen | Out-Null

        # ---- 2c. rail census tool (our Rust code, depends on runtime\skatev-runtime) ------------------------------
        $census = Join-Path $Gen 'work\skate_rail_census'
        $censusExe = Join-Path $census 'target\release\skate_rail_census.exe'
        # player mode: the release's prebuilt census tool (bin\), no cargo
        if ($Player) { $censusExe = Join-Path $Bin 'skate_rail_census.exe' }
        $env:VISE_SKATE_CENSUS = $censusExe
        if (-not $Player -and (Enter-Step 'census')) {
            if ((Test-Path $censusExe) -and -not $Force) { End-VsStep skip 'exists' }
            else {
                New-Item -ItemType Directory -Force $census | Out-Null
                $manifest = Join-Path $GenDir 'skate_rail_census\Cargo.toml'
                Set-CargoCounter (Join-Path $GenDir 'skate_rail_census\Cargo.lock')
                Push-Location $Runtime  # the runtime's pinned toolchain (rust-toolchain.toml) for the runtime crate it links
                try { $rc = Invoke-Native $C.Cargo @('build', '--release', '--manifest-path', $manifest, '--target-dir', (Join-Path $census 'target')) }
                finally { Pop-Location }
                if ($rc -ne 0) { throw 'cargo build of the census tool failed' }
                End-VsStep done
            }
        }

        # ---- vise-skate-gen.exe (tools\vise-skate-gen, Rust): the generators ported from tools\gen (same bytes);
        # -PythonGen / -PythonWorldData = their Python references instead. Dev: built here by cargo; Player: prebuilt in
        # bin\ (package-release.ps1).
        $GenTool = if ($Player) { Join-Path $Bin 'vise-skate-gen.exe' } else { Join-Path $Repo 'tools\vise-skate-gen\target\release\vise-skate-gen.exe' }
        if (-not $PythonGen -and -not $Player -and (Enter-Step 'gen-tool')) {
            $crate = Join-Path $Repo 'tools\vise-skate-gen'
            Set-CargoCounter (Join-Path $crate 'Cargo.lock')
            Push-Location $crate  # its own workspace and the default toolchain (not runtime\'s pin)
            try { $rc = Invoke-Native $C.Cargo @('build', '--release', '--locked') } finally { Pop-Location }
            if ($rc -ne 0) { throw 'cargo build of vise-skate-gen failed (log above)' }
            End-VsStep done $GenTool
        }
        function Invoke-GenTool([string]$id, [string[]]$outputs, [string]$pyScript, [string[]]$pyArgs, [string[]]$genArgs) {
            $py = $PythonGen -or ($PythonWorldData -and $id -like 'world-*')
            if ($py -or -not (Test-Path $GenTool)) {
                if ($Player) { throw "$GenTool not found: unpack the release zip again (it ships the generators)" }
                if (-not $py) { Write-Host "    $GenTool not found: the Python generator $pyScript instead" }
                Invoke-Gen $id $outputs $pyScript $pyArgs; return
            }
            if (-not (Enter-Step $id)) { return }
            $have = $outputs -and -not ($outputs | Where-Object { -not (Test-Path $_) })
            if ($have -and -not $Force) { End-VsStep skip 'exists; -Force regenerates'; return }
            Write-Host "  run   vise-skate-gen $($genArgs -join ' ')"
            $rc = Invoke-Native $GenTool $genArgs
            if ($rc -ne 0) { throw "vise-skate-gen $($genArgs[0]) failed (exit $rc)" }
            foreach ($o in $outputs) { if (-not (Test-Path $o)) { throw "vise-skate-gen finished but $o is missing" } }
            End-VsStep done
        }

        # ---- 3. generators ----------------------------------------------------------------------------------------
        $inc = Join-Path $Gen 'include'; $data = Join-Path $Gen 'data'
        Invoke-GenTool 'gen-zdr' @(Join-Path $Gen 'mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr') 'gen_skateboard_zdr.py' @() @('board-zdr')
        # 2026-12-09 runtime-data: generated\data\*.bin = the files the plugin loads (both modes)
        Invoke-GenTool 'gen-boards' @(Join-Path $data 'board_models.json') 'gen_skate_board_models.py' @() @('board-models')
        Invoke-GenTool 'gen-ramps' @((Join-Path $data 'ramp_models.bin'), (Join-Path $data 'ramp_models.json')) 'gen_skate_ramp_models.py' @('--check') @('ramp-models')
        Invoke-GenTool 'gen-previews' @(Join-Path $data 'skate_previews.bin') 'gen_skate_previews.py' @() @('previews')
        if (Test-Path $censusExe) {
            Invoke-GenTool 'gen-parkrails' @((Join-Path $data 'park_rails.bin'), (Join-Path $data 'park_assets.json')) 'gen_skate_park_rails.py' @() @('park-rails')
        } elseif (Enter-Step 'gen-parkrails') {
            End-VsStep skip "no ${censusExe}: the park gets no extra rails (the plugin runs without park_rails.bin)"
        }

        if ($WorldData) {
            $world = Join-Path $Gen 'world'
            $jobs = [Math]::Max(1, [Environment]::ProcessorCount - 1)
            Invoke-GenTool 'world-index' @(Join-Path $Gen 'work\extracted\_analysis\objrails\placements.sqlite') 'gen_skate_object_rails.py' @('index', '--jobs', "$jobs") @('placement-index', '--jobs', "$jobs")
            Invoke-GenTool 'world-cache' @(Join-Path $world 'worldcache\index.tsv') 'gen_skate_world_cache.py' @('--jobs', "$jobs", '--out', (Join-Path $world 'worldcache')) @('world-cache', '--jobs', "$jobs", '--out', (Join-Path $world 'worldcache'))
            Invoke-GenTool 'world-rails' @(Join-Path $world 'rails_prebake') 'gen_skate_map_rails.py' @('--jobs', "$jobs", '--out', (Join-Path $world 'rails_prebake')) @('map-rails', '--jobs', "$jobs", '--out', (Join-Path $world 'rails_prebake'))
            # bridges.tsv (the bridge sites) only comes from vise-skate-gen: an older world-bounds run reruns for it (templates are kept)
            $boundsOut = @(Join-Path $world 'bounds\index.tsv')
            if (-not ($PythonGen -or $PythonWorldData) -and (Test-Path $GenTool)) { $boundsOut += Join-Path $world 'bounds\bridges.tsv' }
            Invoke-GenTool 'world-bounds' $boundsOut 'gen_skate_entity_bounds.py' @('--vehicles', '--out', (Join-Path $world 'bounds')) @('entity-bounds', '--vehicles', '--out', (Join-Path $world 'bounds'))
        }
    }

    # ---- 4. build -----------------------------------------------------------------------------------------------------
    if (-not $SkipBuild -and (Enter-Step 'plugin')) {
        $build = Join-Path $Repo 'build'
        $cfgArgs = @('-S', $Repo, '-B', $build, '-G', $C.Generator, '-A', 'x64', "-DVISE_SDK_DIR=$(Join-Path $C.ViseDir 'sdk\include')",
                     "-DSK8V_INCLUDE_DIR=$(Join-Path $Runtime 'include')", "-DVISE_SKATE_GENERATED_DIR=$Gen")
        Write-VsProgress 2 'cmake configure'
        if ((Invoke-Native $C.CMake $cfgArgs) -ne 0) { throw 'cmake configure failed' }
        # MSBuild prints each source file it compiles on a line of its own.
        Set-VsProgressRange 15 100
        Set-VsLineCounter '^\s*[\w.-]+\.(cpp|cc|c)\s*$' (@(Get-ChildItem (Join-Path $Repo 'src') -Filter *.cpp).Count) 'source'
        Write-VsProgress 15 'cmake --build (Release)'
        if ((Invoke-Native $C.CMake @('--build', $build, '--config', 'Release')) -ne 0) { throw 'build failed' }
        Get-Item (Join-Path $build 'Release\vise-skate.asi') | Format-Table Name, Length, LastWriteTime -AutoSize | Out-String -Stream | Where-Object { $_ } | ForEach-Object { Write-Host "    $_" }
        End-VsStep done
    }

    # ---- 5. install -----------------------------------------------------------------------------------------------------
    if ($Install -and (Enter-Step 'install')) {
        $a = @{ Config = $Config }
        if ($Stance) { $a.Stance = $Stance }
        & (Join-Path $Repo 'install.ps1') @a *>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.InformationRecord]) { Write-Host "    $($_.MessageData)" } else { $_ | Out-String -Stream | Where-Object { $_ } | ForEach-Object { Write-Host "    $_" } } }
        End-VsStep done
    }
    $ok = $true
    Complete-VsRun $true
} catch {
    $msg = $_.Exception.Message
    if ($script:VsUi.Current) { End-VsStep fail $msg }
    Complete-VsRun $false $msg
    exit 1
}
