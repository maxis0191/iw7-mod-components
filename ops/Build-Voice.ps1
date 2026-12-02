param([ValidateRange(0,86400)][int]$WaitForSlotSeconds = 0, [switch]$OwnTree, [switch]$NoLabLink, [switch]$NoCache, [switch]$Serial, [switch]$TestsOnly, [switch]$Sanitizers, [switch]$RhinoExperiment, [switch]$EnemyExperiment, [switch]$ServerModules, [switch]$IsolatedLab, [switch]$Debugger, [switch]$CollisionProvider, [switch]$WordProvenance, [switch]$OwnerCheats, [switch]$Capacity64, [switch]$VoiceRelay, [switch]$VoiceCertify, [switch]$Perf, [switch]$AgentCapacity,
    [ValidateSet('Rave','Slasher')][string]$EnemyProfile = 'Rave',
    [ValidateRange(1,2)][int]$BuildJobs = 1,
    [ValidateNotNullOrEmpty()][string]$NativeRoot = 'auto')   # 'auto': a pooled tree of the machine build cache (ops/build/Build-Cache.Core.ps1); or the absolute path of your own tree
$ErrorActionPreference = 'Stop'
function Resolve-IW7VoiceBuildNativeRoot([string]$Path) {
    # Never discover/follow a junction target. The caller must name the actual
    # checkout explicitly. A missing checkout remains eligible for the existing
    # clone path, provided every existing ancestor is an ordinary directory.
    # This path is also embedded in a quoted CMD argument: forbid expansion.
    if ([string]::IsNullOrWhiteSpace($Path) -or ![IO.Path]::IsPathFullyQualified($Path) -or $Path -match '[\x00-\x1f"%!]') {
        throw 'NativeRoot must be an absolute literal directory path.'
    }
    $full = [IO.Path]::GetFullPath($Path)
    $current = $full
    while ($current) {
        $item = $null
        try { $item = Get-Item -LiteralPath $current -Force -ErrorAction Stop }
        catch { if ($_.CategoryInfo.Category -ne [Management.Automation.ErrorCategory]::ObjectNotFound) { throw } }
        if ($item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'NativeRoot reparse ancestry refused; provide the exact real checkout path.' }
        if ($item -and !$item.PSIsContainer) { throw 'NativeRoot ancestry must contain only directories.' }
        $parent = [IO.Directory]::GetParent($current)
        if (!$parent) { break }
        $current = $parent.FullName
    }
    $full
}
if ($Debugger -and (!$ServerModules -or !$IsolatedLab)) { throw 'Debugger requires ServerModules and IsolatedLab.' }
if ($Perf -and (!$ServerModules -or !$IsolatedLab)) { throw 'Perf requires ServerModules and IsolatedLab.' }
if ($Capacity64 -and !$ServerModules) { throw 'Capacity64 requires the current ServerModules profile.' }
if ($VoiceRelay -and !$ServerModules) { throw 'VoiceRelay requires ServerModules (native pin cfca45b).' }
if ($VoiceCertify -and (!$ServerModules -or !$IsolatedLab)) { throw 'VoiceCertify requires ServerModules and IsolatedLab.' }
if ($CollisionProvider -and (!$ServerModules -or !$IsolatedLab)) { throw 'CollisionProvider requires ServerModules and IsolatedLab.' }
if ($WordProvenance -and (!$ServerModules -or !$IsolatedLab -or !$Debugger)) { throw 'WordProvenance requires ServerModules, IsolatedLab and Debugger.' }
if ($ServerModules -and ($RhinoExperiment -or $EnemyExperiment)) {
    throw 'ServerModules is incompatible with enemy/Rhino overlays.'
}
# The default 36f7afe profile only built the retired private voice player
# client (its last consumer was the server's Package-Voice). Select a profile.
if (!$TestsOnly -and !$ServerModules -and !$RhinoExperiment -and !$EnemyExperiment) {
    throw 'Select -ServerModules or an explicit experiment; the 36f7afe player-voice profile is retired.'
}
$repo = Split-Path $PSScriptRoot -Parent
. "$PSScriptRoot/build/Build-Cache.Core.ps1"
. "$PSScriptRoot/build/Build-Integrity.Core.ps1"
# Seconds, no game: every file this build reads must be in the prepared workspace (a file product.json does not export used
# to be found by a build that failed halfway; the production native needed 8 attempts).
if (Test-Path -LiteralPath (Join-Path $repo 'source-workspace.json')) {
    $inputsCheck = & python -B (Join-Path $PSScriptRoot 'build/Test-BuildInputs.py') $repo
    if ($LASTEXITCODE -eq 1) { $inputsCheck | ForEach-Object { Write-Output $_ }; throw 'The prepared workspace lacks files this build needs (export them in product.json).' }
}
$buildStart = Get-Date
$lapAt = Get-Date
function Write-IW7Lap([string]$Name) { Write-Output ('Step {0}: {1:n1} s' -f $Name, ((Get-Date) - $script:lapAt).TotalSeconds); $script:lapAt = Get-Date }
$switchNames = @('Sanitizers','RhinoExperiment','EnemyExperiment','ServerModules','IsolatedLab','Debugger','CollisionProvider','WordProvenance','OwnerCheats','Capacity64','VoiceRelay','VoiceCertify','Perf','AgentCapacity') | Where-Object { (Get-Variable -Name $_ -ValueOnly).IsPresent }
$pin = $null
if ($RhinoExperiment -or $EnemyExperiment) { $pin = '77e6d4d24e918ee363b3feee3735c3b889dff7d7' }
if ($ServerModules) { $pin = 'cfca45b11ee14641945b9a264a95638387f48a4a' }
# The package cache serves the plain client profile only: not the tests-only and sanitizer runs, not the opt-in voice images.
$cacheKey = $null
$toolchainId = $null
if (!$NoCache -and !$TestsOnly) { $toolchainId = Get-IW7ToolchainId }
if (!$NoCache -and !$TestsOnly -and !$Sanitizers -and !$VoiceRelay -and !$VoiceCertify -and (Test-Path -LiteralPath (Join-Path $repo 'source-workspace.json'))) {
    $cacheKey = Get-IW7NativeInputKey -WorkspaceRoot $repo -Switches ($switchNames + @("enemyprofile=$EnemyProfile")) -Pin $pin -Toolchain $toolchainId
    $hit = Get-IW7CachedPackage -Key $cacheKey
    if ($hit) {
        $wsManifest = Get-Content -LiteralPath (Join-Path $repo 'source-workspace.json') -Raw | ConvertFrom-Json
        $exePath = Restore-IW7CachedPackage -WorkspaceRoot $repo -Package $hit -ProjectCommit ([string]$wsManifest.revisions.'iw7-mod-components')
        Write-Output ("Build cache hit {0}: client restored in {1:n1} s from a build of commit {2}; nothing compiled." -f $cacheKey.Substring(0,12), ((Get-Date) - $buildStart).TotalSeconds, $hit.Info.ProjectCommit)
        Write-Output "Prepared private client/server build: $(Split-Path $exePath -Parent)"
        return
    }
}
$nativeTree = $null
if ($NativeRoot -eq 'auto') {
    if ($TestsOnly) { $NativeRoot = Join-Path $repo 'runtime/tests-only-no-native' }
    else {
        if (!$pin) { throw 'NativeRoot auto needs a pinned profile (-ServerModules or an experiment).' }
        $nativeTree = Enter-IW7NativeTree -Pin $pin -Kind $(if ($IsolatedLab -or $Debugger) { 'lab' } else { 'prod' })
        $NativeRoot = $nativeTree.Path
        Write-Output ("Native tree {0} ({1}, waited {2} s)" -f $NativeRoot, $nativeTree.Source, $nativeTree.Waited)
    }
}
# A private native tree is refused (18 Nov 2026): worker a87 built a lab client in its own tree and compiled all 1,181 files (151 s)
# where the shared tree, warm, compiles the files that changed. Use ops/enginelab/Get-LabClient.ps1 (it takes the shared tree).
if (!$nativeTree -and !$TestsOnly -and !$OwnTree) {
    $cacheTrees = [IO.Path]::GetFullPath((Join-Path (Get-IW7BuildCacheRoot) 'native-trees')).TrimEnd('\') + '\'
    if (![IO.Path]::GetFullPath($NativeRoot).StartsWith($cacheTrees, [StringComparison]::OrdinalIgnoreCase)) {
        throw "NativeRoot $NativeRoot is a private native tree: every build in it starts from nothing. Build through ops/enginelab/Get-LabClient.ps1 (or Invoke-EngineLab.ps1) in the server repository, which takes the shared tree in C:\IW7-Cache. -OwnTree overrides this for a diagnostic."
    }
}
$root = Resolve-IW7VoiceBuildNativeRoot $NativeRoot
try {
if ($OwnerCheats -and !$ServerModules) { throw 'OwnerCheats requires the current ServerModules native profile.' }
. "$PSScriptRoot/Owner-CheatsOverlay.Core.ps1"
. "$PSScriptRoot/Voice-RelayOverlay.Core.ps1"
. "$PSScriptRoot/Cutscene-Overlay.Core.ps1"
. "$PSScriptRoot/agent-capacity/Peer-Overlay.Core.ps1"
. "$PSScriptRoot/agent-capacity/AgentCap-Peer-Overlay.Core.ps1"
. "$PSScriptRoot/Resource-Scheduler.Core.ps1"
. "$PSScriptRoot/FrameCuts.Core.ps1"
# Reserve the complete operation before compiling tests, sanitizer binaries or
# native sources. TestsOnly uses the same admission and final release path.
# -WaitForSlotSeconds: wait in the scheduler's waiting order (Invoke-IW7QueuedResourceJob) instead of refusing at once; no retry loop outside.
$jobCommand = if ($WaitForSlotSeconds -gt 0) { 'Invoke-IW7QueuedResourceJob' } else { 'Invoke-IW7ResourceJob' }
$jobExtra = if ($WaitForSlotSeconds -gt 0) { @{ WaitForSlotSeconds = $WaitForSlotSeconds } } else { @{} }
# What the build asks the scheduler for (measured 18 Nov 2026 with the lease sampler): a one-file change in a warm tree peaks at about
# 0.5 GB (one cl.exe and an incremental link); a build from nothing (a new tree, other link flags) peaks at several GB. Declaring 4 GB for
# both kept builds waiting behind memory they never used. A tree is warm when its last successful build had the same link profile.
$linkProfile = if ($IsolatedLab -or $Debugger) { 'lab' } else { 'prod' }
$profileMark = Join-Path $root '.iw7-link-profile'
$warmTree = (Test-Path -LiteralPath $profileMark) -and ((Get-Content -LiteralPath $profileMark -Raw).Trim() -ceq $linkProfile) -and (Test-Path -LiteralPath (Join-Path $root '.iw7-source-times.json'))
$askPhysical = if ($warmTree -and !$TestsOnly) { 1.5GB } elseif ($TestsOnly) { 1GB } else { 4GB }
$askCommit = if ($warmTree -and !$TestsOnly) { 3GB } elseif ($TestsOnly) { 2GB } else { 6GB }
$slotAsked = Get-Date
& $jobCommand @jobExtra -Scope $repo -Owner 'IW7 native build and checks' -PhysicalBytes ([long]($askPhysical * $BuildJobs)) -CommitBytes ([long]($askCommit * $BuildJobs)) -Body {
$slotWaited = ((Get-Date) - $slotAsked).TotalSeconds
Write-Output ('Waited {0:n0} s for the Build reservation.' -f $slotWaited)
$script:lapAt = Get-Date
$null = Resolve-IW7VoiceBuildNativeRoot $root
# The shared native tree serves every branch, and each branch applies its own overlays. Every build therefore starts from the pinned
# state: tracked files back to the pin, files an overlay added under src removed (a87's Apply-SharedGpuHooksOverlay edit of dedicated.cpp
# made a76's build fail with "Unowned dedicated edits", 18 Nov 2026). Overlay scripts see a clean tree and need not know of each other.
# File times are not lost: Restore-IW7SourceTimes gives every file whose bytes equal the last build's its old time back, so only the
# files that really differ between two branches compile.
if (!$TestsOnly -and (Test-Path -LiteralPath (Join-Path $root '.git'))) {
    & git -C $root checkout -q -- .
    if ($LASTEXITCODE) { throw 'Could not reset the native tree to its pin.' }
    & git -C $root clean -fdq -- src
    if ($LASTEXITCODE) { throw 'Could not remove overlay files from the native tree.' }
    # The overlays keep receipts of what they changed (*.local.json at the tree root); with the files back at the pin they would only refuse.
    Get-ChildItem -LiteralPath $root -File -Filter '*.local.json' -ErrorAction SilentlyContinue | Remove-Item -Force
    Write-Output 'Native tree reset to its pin before the overlays.'
}
# The opt-in voice overlays are added last, so they are removed first.
Remove-IW7VoiceCertifyOverlay $root
Remove-IW7VoiceRelayOverlay $root
Remove-IW7CapacityPeerOverlay $root
Remove-IW7AgentCapPeerOverlay $root
Remove-IW7CutsceneOverlay $root
Remove-IW7OwnerCheatsOverlay $root
$commit = $null
if ($RhinoExperiment -or $EnemyExperiment) { $commit = '77e6d4d24e918ee363b3feee3735c3b889dff7d7' }
if ($ServerModules) { $commit = 'cfca45b11ee14641945b9a264a95638387f48a4a' }
if (!$TestsOnly) {
$null = Resolve-IW7VoiceBuildNativeRoot $root
if (!(Test-Path -LiteralPath "$root/.git")) {
    git clone --no-checkout https://github.com/maxis0191/iw7-mod.git $root
    if ($LASTEXITCODE) { throw 'Required IW7-Mod clone failed.' }
    git -C $root checkout --detach $commit
    if ($LASTEXITCODE) { throw 'Exact IW7-Mod pin checkout failed.' }
}
$null = Resolve-IW7VoiceBuildNativeRoot $root
if ((git -C $root rev-parse HEAD) -ne $commit) { throw "Build checkout must be pinned to $commit; do not silently discard local work." }
git -C $root submodule update --init --recursive
if ($LASTEXITCODE) { throw 'Pinned submodule checkout failed.' }
# A reused checkout must not carry sources or overlays of the retired voice relay.
Assert-IW7NoRetiredVoiceOverlay -NativeRoot $root -Commit $commit
# Without receipts, no relay or probe source may remain from a manual overlay.
Assert-IW7VoiceOverlayAbsent -NativeRoot $root -Commit $commit
}
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Microsoft VS 2022 Build Tools with VCTools and ATL; see docs/TOOLS.md.' }
$installation = & $vswhere -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (!$installation) { throw 'VS 2022 C++ toolchain not found.' }
$vcvars = Join-Path $installation 'VC/Auxiliary/Build/vcvars64.bat'
$runtime = Join-Path $repo 'runtime'
New-Item -ItemType Directory -Path $runtime -Force | Out-Null
$unitTests = $null
# Save the compiler invocation to avoid PowerShell 5 native-argument quote rewriting.
$testCmd = Join-Path $runtime 'compile-voice-tests.cmd'
$testScript = @"
@echo off
call "$vcvars" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\collision_provider_test.cpp" /Fe:"$runtime\collision-provider-test.exe" /Fo:"$runtime\collision-provider-test.obj"
if errorlevel 1 exit /b 1
"$runtime\collision-provider-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\afk_inactivity_test.cpp" /Fe:"$runtime\afk-inactivity-test.exe" /Fo:"$runtime\afk-inactivity-test.obj"
if errorlevel 1 exit /b 1
"$runtime\afk-inactivity-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\word_provenance_test.cpp" /Fe:"$runtime\word-provenance-test.exe" /Fo:"$runtime\word-provenance-test.obj"
if errorlevel 1 exit /b 1
"$runtime\word-provenance-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\doom_test.cpp" /Fe:"$runtime\doom-test.exe" /Fo:"$runtime\doom-test.obj"
if errorlevel 1 exit /b 1
"$runtime\doom-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\debugger_stats_test.cpp" /Fe:"$runtime\debugger-stats-test.exe" /Fo:"$runtime\debugger-stats-test.obj"
if errorlevel 1 exit /b 1
"$runtime\debugger-stats-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\capacity_watch_test.cpp" /Fe:"$runtime\capacity-watch-test.exe" /Fo:"$runtime\capacity-watch-test.obj"
if errorlevel 1 exit /b 1
"$runtime\capacity-watch-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\capacity_checkpoint_publication_test.cpp" /Fe:"$runtime\capacity-checkpoint-publication-test.exe" /Fo:"$runtime\capacity-checkpoint-publication-test.obj"
if errorlevel 1 exit /b 1
"$runtime\capacity-checkpoint-publication-test.exe"
if errorlevel 1 exit /b 1
pwsh -NoProfile -File "$repo\tests\ops\capacity_checkpoint_overlay_test.ps1"
if errorlevel 1 exit /b 1
pwsh -NoProfile -File "$repo\tests\ops\kernel_image_alias_regression_test.ps1"
if errorlevel 1 exit /b 1
pwsh -NoProfile -File "$repo\ops\agent-capacity\test_build_copy.ps1"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\agent_scenario_test.cpp" /Fe:"$runtime\agent-scenario-test.exe" /Fo:"$runtime\agent-scenario-test.obj"
if errorlevel 1 exit /b 1
"$runtime\agent-scenario-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\take_chat_test.cpp" /Fe:"$runtime\take-chat-test.exe" /Fo:"$runtime\take-chat-test.obj"
if errorlevel 1 exit /b 1
"$runtime\take-chat-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\dvar_metadata_test.cpp" /Fe:"$runtime\dvar-metadata-test.exe" /Fo:"$runtime\dvar-metadata-test.obj"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\script_var_layout_test.cpp" /Fe:"$runtime\script-var-layout-test.exe" /Fo:"$runtime\script-var-layout-test.obj"
if errorlevel 1 exit /b 1
"$runtime\script-var-layout-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\script_parent_pools_test.cpp" /Fe:"$runtime\script-parent-pools-test.exe" /Fo:"$runtime\script-parent-pools-test.obj"
if errorlevel 1 exit /b 1
"$runtime\script-parent-pools-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\avoidance_clip_test.cpp" /Fe:"$runtime\avoidance-clip-test.exe" /Fo:"$runtime\avoidance-clip-test.obj"
if errorlevel 1 exit /b 1
"$runtime\avoidance-clip-test.exe"
if errorlevel 1 exit /b 1
"$runtime\dvar-metadata-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\vm_filter_test.cpp" /Fe:"$runtime\vm-filter-test.exe" /Fo:"$runtime\vm-filter-test.obj"
if errorlevel 1 exit /b 1
"$runtime\vm-filter-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\log_stream_test.cpp" /Fe:"$runtime\log-stream-test.exe" /Fo:"$runtime\log-stream-test.obj"
if errorlevel 1 exit /b 1
"$runtime\log-stream-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\usermap_base_test.cpp" /Fe:"$runtime\usermap-base-test.exe" /Fo:"$runtime\usermap-base-test.obj"
if errorlevel 1 exit /b 1
"$runtime\usermap-base-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\zone_reload_test.cpp" /Fe:"$runtime\zone-reload-test.exe" /Fo:"$runtime\zone-reload-test.obj"
if errorlevel 1 exit /b 1
"$runtime\zone-reload-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\zlimit_test.cpp" /Fe:"$runtime\zlimit-test.exe" /Fo:"$runtime\zlimit-test.obj"
if errorlevel 1 exit /b 1
"$runtime\zlimit-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\console_writer_test.cpp" /Fe:"$runtime\console-writer-test.exe" /Fo:"$runtime\console-writer-test.obj"
if errorlevel 1 exit /b 1
"$runtime\console-writer-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\nav_accel_test.cpp" /Fe:"$runtime\nav-accel-test.exe" /Fo:"$runtime\nav-accel-test.obj"
if errorlevel 1 exit /b 1
"$runtime\nav-accel-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\spatial_grid_test.cpp" /Fe:"$runtime\spatial-grid-test.exe" /Fo:"$runtime\spatial-grid-test.obj"
if errorlevel 1 exit /b 1
"$runtime\spatial-grid-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\modpack_policy_test.cpp" /Fe:"$runtime\modpack-policy-test.exe" /Fo:"$runtime\modpack-policy-test.obj"
if errorlevel 1 exit /b 1
"$runtime\modpack-policy-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\gsc_sort_accel_test.cpp" /Fe:"$runtime\gsc-sort-accel-test.exe" /Fo:"$runtime\gsc-sort-accel-test.obj"
if errorlevel 1 exit /b 1
"$runtime\gsc-sort-accel-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\flow_field_test.cpp" /Fe:"$runtime\flow-field-test.exe" /Fo:"$runtime\flow-field-test.obj"
if errorlevel 1 exit /b 1
"$runtime\flow-field-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od /RTC1 "$repo\tests\native\vm_prop_ic_test.cpp" /Fe:"$runtime\vm-prop-ic-test.exe" /Fo:"$runtime\vm-prop-ic-test.obj"
if errorlevel 1 exit /b 1
"$runtime\vm-prop-ic-test.exe"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /WX /Od "$repo\tests\native\audio_output_probe.cpp" /Fe:"$runtime\audio-output-probe.exe" /Fo:"$runtime\audio-output-probe.obj" ole32.lib uuid.lib ksuser.lib mmdevapi.lib
if errorlevel 1 exit /b 1
"$runtime\audio-output-probe.exe" --self-test
if errorlevel 1 exit /b 1
"@
# A unit test whose own source, every header it can include and its compiler line are unchanged since it last passed on this
# machine is not compiled and run again (Select-IW7UnitTests, ops/build/Build-Cache.Core.ps1).
if (!$NoCache -and !$TestsOnly -and !$Sanitizers) {
    $unitTests = Select-IW7UnitTests -Script $testScript -Repo $repo -Toolchain $toolchainId
    $testScript = $unitTests.Script
    Write-Output ('Native unit tests: {0} of {1} compiled and run, {2} unchanged since they last passed (not run again).' -f $unitTests.Run, ($unitTests.Run + $unitTests.Skipped), $unitTests.Skipped)
}
$testScript | Set-Content -LiteralPath $testCmd -Encoding ASCII
& $testCmd
if ($LASTEXITCODE) { throw 'Native unit tests failed.' }
if ($Sanitizers) {
    $sanitizerCmd = Join-Path $runtime 'compile-voice-sanitizers.cmd'
    $lines = @('@echo off', "call `"$vcvars`" >nul", 'if errorlevel 1 exit /b 1')
    foreach ($name in @('take_chat_test','dvar_metadata_test')) {
        $lines += "cl /nologo /std:c++17 /EHsc /W4 /WX /O2 /Zi /fsanitize=address `"$repo\tests\native\$name.cpp`" /Fe:`"$runtime\$name-asan.exe`" /Fo:`"$runtime\$name-asan.obj`" /Fd:`"$runtime\$name-asan.pdb`" /link /INCREMENTAL:NO"
        $lines += 'if errorlevel 1 exit /b 1'
        $lines += "`"$runtime\$name-asan.exe`""
        $lines += 'if errorlevel 1 exit /b 1'
    }
    $lines | Set-Content -LiteralPath $sanitizerCmd -Encoding ASCII
    & $sanitizerCmd
    if ($LASTEXITCODE) { throw 'Native AddressSanitizer tests failed.' }
}
& "$repo/tests/ops/download_cache_overlay_test.ps1"
if ($unitTests) { foreach ($k in $unitTests.Keys) { Set-IW7TestsPassed $k } }
Write-IW7Lap 'checkout, tools and unit tests'
if ($TestsOnly) { return }
$properties = Join-Path $root 'src/common/utils/properties.cpp'
$baseProperties = (((git -C $root show ($commit + ':src/common/utils/properties.cpp')) -join "`n").TrimEnd()) + "`n"
$labProperties = [IO.File]::ReadAllText("$repo/src/native/paris_lab_properties.cpp").Replace("`r`n", "`n").TrimEnd() + "`n"
$currentProperties = [IO.File]::ReadAllText($properties).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentProperties -ne $baseProperties -and $currentProperties -ne $labProperties) {
    throw 'Unowned properties.cpp changes; use an isolated native checkout.'
}
[IO.File]::WriteAllText($properties, $(if ($IsolatedLab) { $labProperties } else { $baseProperties }), [Text.UTF8Encoding]::new($false))
$authPath = Join-Path $root 'src/client/component/auth.cpp'
$baseAuth = (((git -C $root show ($commit + ':src/client/component/auth.cpp')) -join "`n").TrimEnd()) + "`n"
$mutexMarker = 'const auto mutex = CreateMutexA(nullptr, FALSE, utils::string::va("iw7-mod-player-%d", i));'
if (($baseAuth.Split([string[]]@($mutexMarker), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned player mutex marker changed.' }
$labAuth = $baseAuth.Replace('#include <utils/properties.hpp>', "#include <utils/properties.hpp>`n#include <utils/flags.hpp>").Replace($mutexMarker,
    'const auto mutex_name = utils::flags::has_flag("paris-isolated-lab") ? utils::string::va("iw7-paris-lab-player-%llx-%d", static_cast<unsigned long long>(std::hash<std::string>{}(utils::properties::get_appdata_path().generic_string())), i) : utils::string::va("iw7-mod-player-%d", i);' + "`n`t`t`t`t`t" + 'const auto mutex = CreateMutexA(nullptr, FALSE, mutex_name);')
$oldLabAuth = $labAuth
$entropyMarker = 'raw_entropy.append(get_player_suffix());'
if (($baseAuth.Split([string[]]@($entropyMarker), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned key entropy marker changed.' }
$labAuth = $labAuth.Replace($entropyMarker, $entropyMarker + "`n`t`t`t" + 'if (utils::flags::has_flag("paris-isolated-lab")) raw_entropy.append(utils::properties::get_appdata_path().generic_string());')
$currentAuth = [IO.File]::ReadAllText($authPath).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentAuth -ne $baseAuth -and $currentAuth -ne $labAuth -and $currentAuth -ne $oldLabAuth) { throw 'Unowned auth.cpp changes; use an isolated native checkout.' }
[IO.File]::WriteAllText($authPath, $(if ($IsolatedLab) { $labAuth } else { $baseAuth }), [Text.UTF8Encoding]::new($false))
# The normal profile lists its native components and test headers. Lab properties
# replace common/utils/properties.cpp above, never a component source.
# Retire the known misplaced overlay from reused/package-source checkouts.
# Its intended location is common/utils; unknown edits remain untouched.
$labComponent = Join-Path $root 'src/client/component/paris_lab_properties.cpp'
if (Test-Path -LiteralPath $labComponent) {
    $currentLabComponent = [IO.File]::ReadAllText($labComponent).Replace("`r`n", "`n").TrimEnd() + "`n"
    if ($currentLabComponent -ne $labProperties) { throw 'Unowned lab component overlay; preserve it and use an isolated native checkout.' }
    Remove-Item -LiteralPath $labComponent
}
$nativeSources = @('paris_country.cpp','paris_identity.cpp','paris_chat.hpp','paris_test_fixture.cpp','paris_test_safety.hpp','dvar_metadata.hpp','agent_scenario.hpp',
    'paris_model_diagnostics.cpp','paris_model_diagnostics.hpp','paris_incident.cpp','paris_incident.hpp','paris_afk.cpp','paris_afk.hpp','afk_inactivity.hpp','paris_zlimit.cpp','paris_zlimit.hpp',
    'paris_watch.cpp','paris_watch.hpp','paris_hang.cpp','paris_stack.hpp','paris_world.cpp','paris_ui.cpp','script_var_layout.hpp','paris_vm_filter.hpp','paris_log_stream.hpp','paris_log_stream.cpp','paris_console_writer.hpp','paris_script_chain.hpp','paris_usermap_base.hpp','paris_usermap_ncs.cpp','usermap_base_policy.hpp','paris_zone_reload.cpp','zone_reload_policy.hpp','paris_weapon_log.cpp','script_canonical.cpp','script_canonical.hpp','lazy_commit.cpp','lazy_commit_policy.hpp','alloc_census.cpp','spatial_grid.hpp','flow_field.hpp','paris_spatial.cpp','gsc_sort_accel.hpp','paris_gsc_accel.cpp','vm_prop_ic.hpp','modpack_policy.hpp','paris_modpacks.hpp','paris_modpacks.cpp')
# The console writer (docs/CONSOLE-WRITER.md) calls console.cpp edits that exist only at the ServerModules pin (ops/frame-cuts).
if ($ServerModules) { $nativeSources += @('paris_doom.cpp','paris_doom.hpp','paris_console_writer.cpp') }
else {
    # The experiment pin does not expose the ServerModules CP WeaponDef.
    # Clear only this task's exact previously copied adapter when switching
    # profiles; an independently edited component requires investigation.
    foreach ($file in @('paris_doom.cpp','paris_doom.hpp')) {
        $target=Join-Path $root ('src/client/component/' + $file)
        if (Test-Path -LiteralPath $target) {
            if ((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath (Join-Path $repo ('src/native/' + $file))).Hash) {
                throw 'Unowned Doom overlay; preserve it and use a separate native source checkout.'
            }
            Remove-Item -LiteralPath $target
        }
    }
}
# Collision provider source selection; do not leave its TU in a disabled build.
if ($CollisionProvider) { $nativeSources += @('collision_provider.cpp','collision_provider.hpp') }
else {
    foreach ($file in @('collision_provider.cpp','collision_provider.hpp')) {
        $target=Join-Path $root ('src/client/component/' + $file)
        if (Test-Path -LiteralPath $target) {
            if ((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath (Join-Path $repo ('src/native/' + $file))).Hash) {
                throw 'Unowned collision provider overlay; preserve it and use a separate native source checkout.'
            }
            Remove-Item -LiteralPath $target
        }
    }
}
# End collision provider source selection.
. "$PSScriptRoot/agent-capacity/Build-Copy.Core.ps1"
# Debugger already requires IsolatedLab+ServerModules (pinned CP SDK).
# Main/nondebugger profiles contain no capacity watcher translation unit.
$capacityWatchBuild=Set-IW7CapacityWatchBuildCopy -RepoRoot $repo -NativeRoot $root -Enabled:([bool]($Capacity64 -or ($IsolatedLab -and $Debugger))) -PortOnly:([bool]($Capacity64 -and !$Debugger))
if ($capacityWatchBuild.Compiled) { $nativeSources += $capacityWatchBuild.Files }
Copy-Item -LiteralPath @($nativeSources | ForEach-Object { Join-Path $repo ('src/native/' + $_) }) -Destination "$root/src/client/component"
& "$PSScriptRoot/Apply-ChatOverlay.ps1" -NativeRoot $root -Commit $commit
$incidentOverlay = & "$PSScriptRoot/Apply-IncidentOverlay.ps1" -NativeRoot $root -Commit $commit
$testPrivacyOverlay = & "$PSScriptRoot/Apply-TestPrivacyOverlay.ps1" -NativeRoot $root -Commit $commit
# After the incident overlay, which owns the rest of patches.cpp: a dvar the server sets before the client has it.
$clientDvarOverlay = & "$PSScriptRoot/Apply-ClientDvarOverlay.ps1" -NativeRoot $root -Commit $commit
# The script variable accessors read the tables through script_var_layout.hpp (stock or relocated), never a fixed address.
$scriptVarAccessorOverlay = & "$PSScriptRoot/Apply-ScriptVarAccessorOverlay.ps1" -NativeRoot $root -Commit $commit
$downloadCacheOverlay = $null
if ($ServerModules -or $commit -eq '77e6d4d24e918ee363b3feee3735c3b889dff7d7') {
    $downloadCacheOverlay = & "$PSScriptRoot/Apply-DownloadCacheOverlay.ps1" -NativeRoot $root -Commit $commit
}
$loadingHook = $null
if ($ServerModules) {
    . "$PSScriptRoot/standard-client/Loading-NewMap.Core.ps1"
    $loadingHook = Assert-IW7StandardClientLoadingHook ([IO.File]::ReadAllText((Join-Path $root 'src/client/component/party.cpp')))
}
$capacityCheckpointEnabled=[bool]($IsolatedLab -and $Debugger)
$null = & "$PSScriptRoot/agent-capacity/Apply-WatchCheckpointOverlay.ps1" -NativeRoot $root -Commit $commit -Phase BeforeDebugger -Enabled:$capacityCheckpointEnabled
& "$PSScriptRoot/Apply-DebuggerOverlay.ps1" -NativeRoot $root -Commit $commit -Enabled:$Debugger
$capacityCheckpointBuild = & "$PSScriptRoot/agent-capacity/Apply-WatchCheckpointOverlay.ps1" -NativeRoot $root -Commit $commit -Phase AfterDebugger -Enabled:$capacityCheckpointEnabled
# Frame cuts: the opcode filter and the kept log handle. After the debugger overlay, which rebuilds script_extension.cpp from the pinned blob.
$frameCutsOverlay = & "$PSScriptRoot/Apply-FrameCutsOverlay.ps1" -NativeRoot $root -Commit $commit
if ($Debugger) { $nativeSources += @('paris_debugger.cpp','paris_debugger.hpp','debugger_stats.hpp') }
# The performance recorder, the network update recorder and the server meter are compiled only when asked: a kept native tree must not carry them into another build.
foreach ($perfFile in @('paris_perf.cpp', 'paris_net.cpp', 'paris_sperf.cpp', 'paris_crash_memory.cpp', 'paris_write_watch.cpp', 'paris_write_census.cpp', 'paris_render_meter.cpp', 'paris_render_meter.hpp')) {
    $perfTarget = Join-Path $root "src/client/component/$perfFile"
    if ($Perf) { Copy-Item -LiteralPath (Join-Path $repo "src/native/$perfFile") -Destination $perfTarget -Force; $nativeSources += @($perfFile) }
    elseif (Test-Path -LiteralPath $perfTarget) { Remove-Item -LiteralPath $perfTarget -Force }
}
# Engine agent capacity (agent_capacity.cpp): inert unless the game starts with -agent-capacity <n>; compiled only when asked.
foreach ($capFile in @('agent_capacity.cpp', 'paris_crowd_opt.cpp', 'avoidance_clip.hpp', 'nav_accel.hpp', 'agent_capacity.hpp', 'agent_capacity_caves.inc', 'agent_capacity_caves_rewind.inc', 'agent_capacity_caves_wide.inc', 'agent_capacity_frame_fields.inc', 'agent_capacity_frame_cave.inc', 'agent_capacity_frame_fields_adb8e0.inc', 'agent_capacity_frame_fields_added0.inc', 'agent_capacity_frame_cave_added0.inc', 'agent_capacity_frame_cave_adb8e0.inc', 'agent_capacity_frame_fields_86fba0.inc', 'agent_capacity_caves_mask.inc', 'agent_capacity_caves_guard.inc', 'agent_capacity_caves_interp.inc', 'agent_capacity_state.inc', 'agent_capacity_pools.inc', 'agent_capacity_sound.inc', 'agent_capacity_snapshot.inc', 'agent_capacity_net_rows.inc', 'agent_capacity_frame_fields_5532d0.inc', 'agent_capacity_frame_cave_5532d0.inc')) {
    $capTarget = Join-Path $root "src/client/component/$capFile"
    if ($AgentCapacity) { Copy-Item -LiteralPath (Join-Path $repo "src/native/$capFile") -Destination $capTarget -Force; $nativeSources += @($capFile) }
    elseif (Test-Path -LiteralPath $capTarget) { Remove-Item -LiteralPath $capTarget -Force }
}
# GSC variable pools (script_variables.cpp): inert unless the game starts with -agent-capacity; compiled with the agent capacity.
foreach ($varFile in @('script_variables.cpp', 'script_variables.hpp', 'script_variables_sites.inc', 'script_variables_buckets.inc', 'script_variables_segments.inc', 'script_variables_caves.inc', 'script_variables_threads.inc', 'script_parent_pools.hpp')) {
    $varTarget = Join-Path $root "src/client/component/$varFile"
    if ($AgentCapacity) { Copy-Item -LiteralPath (Join-Path $repo "src/native/$varFile") -Destination $varTarget -Force; $nativeSources += @($varFile) }
    elseif (Test-Path -LiteralPath $varTarget) { Remove-Item -LiteralPath $varTarget -Force }
}
# The capacity server refuses a client of another layout (today's official client sends no agentcap key), and the reverse.
if ($AgentCapacity) { $null = Add-IW7AgentCapPeerOverlay $root }
# Frame facts (camera and depth with each capture) hang on the debugger's present callback: compiled only with it.
$seeTarget = Join-Path $root 'src/client/component/paris_see.cpp'
if ($Debugger -and $IsolatedLab) { Copy-Item -LiteralPath (Join-Path $repo 'src/native/paris_see.cpp') -Destination $seeTarget -Force; $nativeSources += @('paris_see.cpp') }
elseif (Test-Path -LiteralPath $seeTarget) { Remove-Item -LiteralPath $seeTarget -Force }
. "$PSScriptRoot/agent-capacity/Provenance-BuildCopy.Core.ps1"
$wordProvenanceBuild=Set-IW7WordProvenanceBuildCopy -RepoRoot $repo -NativeRoot $root -Enabled:([bool]$WordProvenance) -IsolatedLab:([bool]$IsolatedLab) -ServerModules:([bool]$ServerModules) -Debugger:([bool]$Debugger) -Mode STARTUP -Apply
if($wordProvenanceBuild.Compiled){$nativeSources+=$wordProvenanceBuild.Files}
$wordProvenanceLifecycle=$null
if($commit -ceq '77e6d4d24e918ee363b3feee3735c3b889dff7d7'){
    $wordProvenanceLifecycle=& "$PSScriptRoot/agent-capacity/Apply-ProvenanceLifecycleOverlay.ps1" -NativeRoot $root -Commit $commit -Enabled:([bool]$WordProvenance) -IsolatedLab:([bool]$IsolatedLab) -ServerModules:([bool]$ServerModules) -Debugger:([bool]$Debugger) -Mode STARTUP -Apply
}
# Preserve the engine's metadata API while serializing its cache and keeping it
# alive during CRT shutdown. Accept only the pinned file or this exact overlay.
$dvarsPath = Join-Path $root 'src/client/game/dvars.cpp'
$baseDvars = (((git -C $root show ($commit + ':src/client/game/dvars.cpp')) -join "`n").TrimEnd()) + "`n"
$metadataMarker = "`tstd::unordered_map<const game::dvar_t*, std::string> dvar_names;"
$metadataStart = $baseDvars.IndexOf($metadataMarker, [StringComparison]::Ordinal)
if ($metadataStart -lt 0 -or $baseDvars.IndexOf($metadataMarker, $metadataStart + 1, [StringComparison]::Ordinal) -ge 0) { throw 'Pinned dvar metadata marker changed.' }
$metadataApi = @'
	std::string dvar_get_name(const game::dvar_t* dvar)
	{
		return iw7::metadata::process_cache<const game::dvar_t*>().name(dvar);
	}
	void dvar_set_name(const game::dvar_t* dvar, const std::string& name)
	{
		iw7::metadata::process_cache<const game::dvar_t*>().name(dvar, name);
	}
	std::string dvar_get_description(const game::dvar_t* dvar)
	{
		return iw7::metadata::process_cache<const game::dvar_t*>().description(dvar);
	}
	void dvar_set_description(const game::dvar_t* dvar, const std::string& description)
	{
		iw7::metadata::process_cache<const game::dvar_t*>().description(dvar, description);
	}
}
'@
$testDvars = ($baseDvars.Substring(0, $metadataStart) + $metadataApi.Replace("`r`n", "`n").TrimEnd() + "`n").Replace('#include "dvars.hpp"', '#include "dvars.hpp"' + "`n" + '#include "component/dvar_metadata.hpp"')
$currentDvars = [IO.File]::ReadAllText($dvarsPath).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentDvars -ne $baseDvars -and $currentDvars -ne $testDvars) { throw 'Unowned dvar metadata edits; preserve them.' }
[IO.File]::WriteAllText($dvarsPath,$testDvars,[Text.UTF8Encoding]::new($false))
# Extend the existing upstream kick hook, rather than install a competing detour.
$botsPath = Join-Path $root 'src/client/component/bots.cpp'
$baseBots = (((git -C $root show ($commit + ':src/client/component/bots.cpp')) -join "`n").TrimEnd()) + "`n"
$kickMarker = "void sv_kick_client_num_stub(const int client_num, const char* reason, bool kicked_for_inactivity)`n`t`t{"
if (($baseBots.Split([string[]]@($kickMarker), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned existing kick hook marker changed.' }
$legacyTestBots = $baseBots.Replace('namespace bots', '#include "paris_test_safety.hpp"' + "`n`nnamespace bots").Replace($kickMarker,
    $kickMarker + "`n`t`t`tif (paris_test_fixture::suppress_inactivity_kick(client_num, reason)) return;")
$testBots = $legacyTestBots.Replace('#include "paris_test_safety.hpp"', '#include "paris_test_safety.hpp"'+"`n"+'#include "paris_afk.hpp"').Replace($kickMarker,
    $kickMarker + "`n`t`t`tif (paris_afk::suppress_script_inactivity(client_num, reason)) return;")
$currentBots = [IO.File]::ReadAllText($botsPath).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentBots -ne $baseBots -and $currentBots -ne $legacyTestBots -and $currentBots -ne $testBots) { throw 'Unowned bots.cpp changes; preserve them.' }
[IO.File]::WriteAllText($botsPath,$testBots,[Text.UTF8Encoding]::new($false))
# The pinned anti-debug helper writes legacy heap-header offsets. PageHeap uses
# a different layout; preserve its verifier state only when a lab process asks
# for it with -paris-pageheap -paris-isolated-lab and PageHeap is really active.
# Only that flag pair enables it. Ordinary launches keep the pinned upstream
# behavior. The retired -paris-voice-native-trace condition no longer enables
# it; its two older forms below are only recognised as the current state of a
# reused checkout, then replaced.
$arxanPath = Join-Path $root 'src/client/component/arxan/arxan.cpp'
$baseArxan = (((git -C $root show ($commit + ':src/client/component/arxan/arxan.cpp')) -join "`n").TrimEnd()) + "`n"
$heapMarker = "void hide_being_debugged()`n`t`t{`n`t`t`tauto* const peb = PPEB(__readgsqword(0x60));"
if (($baseArxan.Split([string[]]@($heapMarker), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned heap-debug helper marker changed.' }
$flagsArxan = $baseArxan.Replace('#include <utils/string.hpp>', "#include <utils/string.hpp>`n#include <utils/flags.hpp>")
$legacyTestArxan = $flagsArxan.Replace($heapMarker,
    $heapMarker + "`n`t`t`t// Keep Windows PageHeap headers and flags intact during the private trace.`n`t`t`t" +
    'if (utils::flags::has_flag("paris-voice-native-trace") && (*reinterpret_cast<PDWORD>(LPSTR(peb) + 0xBC) & 0x02000000)) return;')
$aliasTestArxan = $flagsArxan.Replace($heapMarker,
    $heapMarker + "`n`t`t`t// Keep Windows PageHeap headers and flags intact for a private PageHeap diagnostic.`n`t`t`t" +
    'if (((utils::flags::has_flag("paris-pageheap") && utils::flags::has_flag("paris-isolated-lab")) || utils::flags::has_flag("paris-voice-native-trace")) &&' + "`n`t`t`t`t" +
    '(*reinterpret_cast<PDWORD>(LPSTR(peb) + 0xBC) & 0x02000000)) return;')
$testArxan = $flagsArxan.Replace($heapMarker,
    $heapMarker + "`n`t`t`t// Keep Windows PageHeap headers and flags intact for a private PageHeap diagnostic.`n`t`t`t" +
    'if (utils::flags::has_flag("paris-pageheap") && utils::flags::has_flag("paris-isolated-lab") &&' + "`n`t`t`t`t" +
    '(*reinterpret_cast<PDWORD>(LPSTR(peb) + 0xBC) & 0x02000000)) return;')
$currentArxan = [IO.File]::ReadAllText($arxanPath).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentArxan -cne $baseArxan -and $currentArxan -cne $testArxan -and $currentArxan -cne $legacyTestArxan -and $currentArxan -cne $aliasTestArxan) { throw 'Unowned anti-debug helper edits; preserve them.' }
[IO.File]::WriteAllText($arxanPath,$testArxan,[Text.UTF8Encoding]::new($false))
$rhinoOverlay = Join-Path $root 'src/client/component/paris_rhino.cpp'
$rhinoScriptInclude = Join-Path $root 'src/client/component/paris_rhino_scripts.inc'
$enemyScriptInclude = Join-Path $root 'src/client/component/paris_enemy_scripts.inc'
$enemyAnimclassInclude = Join-Path $root 'src/client/component/paris_enemy_animclasses.inc'
$scriptManifest = $null
$scriptEntries = @()
if ($RhinoExperiment -or $EnemyExperiment) {
    Copy-Item -LiteralPath "$repo/src/custom_scripts/cp/experiments/paris_rhino.cpp" -Destination $rhinoOverlay
    if ($RhinoExperiment) {
        $scriptManifest = Join-Path $repo 'runtime/rhino-pack-scripts/rhino-script-manifest.json'
        if (!(Test-Path -LiteralPath $scriptManifest)) { throw 'Prepare Rhino script assets before the experimental native build.' }
        $scriptEntries = @(Get-Content -LiteralPath $scriptManifest -Raw | ConvertFrom-Json)
        if (!$scriptEntries.Count -or @($scriptEntries | Where-Object { $_.Asset -notmatch '^[a-zA-Z0-9_/-]+$' }).Count) {
            throw 'Invalid Rhino script manifest; refusing to generate the native preload list.'
        }
        $includeLines = @($scriptEntries | ForEach-Object { '            "' + $_.Asset + '",' })
        [IO.File]::WriteAllText($rhinoScriptInclude, ($includeLines -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
    } else {
        [IO.File]::WriteAllText($rhinoScriptInclude, "            nullptr,`n", [Text.UTF8Encoding]::new($false))
    }

    $enemyScriptList = Join-Path $repo 'ops/enemy-ports/rave-wave-agent-scriptfiles.txt'
    $enemyAnimclassList = Join-Path $repo 'ops/enemy-ports/rave-wave-agent-animclasses.txt'
    if ($EnemyProfile -eq 'Slasher') {
        $enemyScriptList = Join-Path $repo 'ops/enemy-ports/rave-slasher-scriptfile-delta-candidate.txt'
        $enemyAnimclassList = Join-Path $repo 'ops/enemy-ports/lab-slasher-animclasses.txt'
    }
    $enemyModules = @()
    $enemyAnimclasses = @()
    if ($EnemyExperiment) {
        if (!(Test-Path -LiteralPath $enemyScriptList) -or !(Test-Path -LiteralPath $enemyAnimclassList)) {
            throw 'Enemy experiment source manifests are missing.'
        }
        $enemyModules = @(Get-Content -LiteralPath $enemyScriptList | ForEach-Object { $_.Trim() } | Where-Object { $_ -and !($_.StartsWith('#')) })
        $enemyAnimclasses = @(Get-Content -LiteralPath $enemyAnimclassList | ForEach-Object { $_.Trim() } | Where-Object { $_ })
        if (!$enemyModules.Count -or @($enemyModules | Where-Object { $_ -notmatch '^[a-z0-9_/-]+$' -or $_.StartsWith('/') -or $_.Contains('..') }).Count -or
            !$enemyAnimclasses.Count -or @($enemyAnimclasses | Where-Object { $_ -notmatch '^[a-z0-9_]+$' }).Count -or
            @($enemyModules | Select-Object -Unique).Count -ne $enemyModules.Count -or
            @($enemyAnimclasses | Select-Object -Unique).Count -ne $enemyAnimclasses.Count) {
            throw 'Invalid/duplicate enemy preload manifest entries.'
        }
    }
    $enemyLines = @($enemyModules | ForEach-Object { '            "' + $_ + '",' })
    if (!$enemyLines.Count) { $enemyLines = @('            nullptr,') }
    [IO.File]::WriteAllText($enemyScriptInclude, ($enemyLines -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
    $animclassLines = @($enemyAnimclasses | ForEach-Object { '            "' + $_ + '",' })
    if (!$animclassLines.Count) { $animclassLines = @('            nullptr,') }
    [IO.File]::WriteAllText($enemyAnimclassInclude, ($animclassLines -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
} elseif (Test-Path -LiteralPath $rhinoOverlay) {
    Remove-Item -LiteralPath $rhinoOverlay
    foreach ($includePath in @($rhinoScriptInclude,$enemyScriptInclude,$enemyAnimclassInclude)) {
        if (Test-Path -LiteralPath $includePath) { Remove-Item -LiteralPath $includePath }
    }
}
$scriptLoading = Join-Path $root 'src/client/component/gsc/script_loading.cpp'
$baseScriptLoading = (((git -C $root show ($commit + ':src/client/component/gsc/script_loading.cpp')) -join "`n").TrimEnd()) + "`n"
$scriptLoadingDeclaration = "namespace paris_rhino { void preload_gsc_dependencies(); void resolve_gsc_function_handles(); }`n`nnamespace gsc"
if (($baseScriptLoading.Split([string[]]@('namespace gsc'), [StringSplitOptions]::None)).Count -ne 2) {
    throw 'Pinned GSC loader namespace marker changed; refusing to add the Rhino preload declaration.'
}
$experimentScriptLoading = $baseScriptLoading.Replace('namespace gsc', $scriptLoadingDeclaration)
$previousDeclaration = "namespace paris_rhino { void preload_gsc_dependencies(); }`n`nnamespace gsc"
$previousExperimentScriptLoading = $baseScriptLoading.Replace('namespace gsc', $previousDeclaration)
$loadScriptMarker = "`t`t`tload_scripts();"
if (($experimentScriptLoading.Split([string[]]@($loadScriptMarker), [StringSplitOptions]::None)).Count -ne 2) {
    throw 'Pinned GSC loader marker changed; refusing to apply the Rhino preload hook.'
}
$previousExperimentScriptLoading = $previousExperimentScriptLoading.Replace($loadScriptMarker,
    "`t`t`tparis_rhino::preload_gsc_dependencies();`n" + $loadScriptMarker)
$existingExperimentScriptLoading = $experimentScriptLoading.Replace($loadScriptMarker,
    "`t`t`tparis_rhino::preload_gsc_dependencies();`n" + $loadScriptMarker + "`n`t`t`tparis_rhino::resolve_gsc_function_handles();")
$initCompilerMarker = "`t`t`tinit_compiler();"
if (($experimentScriptLoading.Split([string[]]@($initCompilerMarker), [StringSplitOptions]::None)).Count -ne 2) {
    throw 'Pinned GSC compiler initialization marker changed; refusing to move the Rhino preload hook.'
}
$failedPrelinkExperimentScriptLoading = $experimentScriptLoading.Replace($initCompilerMarker,
    $initCompilerMarker + "`n`t`t`tparis_rhino::preload_gsc_dependencies();").Replace($loadScriptMarker,
    $loadScriptMarker + "`n`t`t`tparis_rhino::resolve_gsc_function_handles();")
$experimentScriptLoading = $existingExperimentScriptLoading
$initCompilerPosition = $experimentScriptLoading.IndexOf($initCompilerMarker, [StringComparison]::Ordinal)
$retailBeginPosition = $experimentScriptLoading.IndexOf('scr_begin_load_scripts_hook.invoke<void>(a1);', [StringComparison]::Ordinal)
$preloadPosition = $experimentScriptLoading.IndexOf('paris_rhino::preload_gsc_dependencies();', [StringComparison]::Ordinal)
$loadScriptsPosition = $experimentScriptLoading.IndexOf($loadScriptMarker, [StringComparison]::Ordinal)
$resolvePosition = $experimentScriptLoading.IndexOf('paris_rhino::resolve_gsc_function_handles();', [StringComparison]::Ordinal)
if (!($initCompilerPosition -lt $retailBeginPosition -and $retailBeginPosition -lt $preloadPosition -and
      $preloadPosition -lt $loadScriptsPosition -and $loadScriptsPosition -lt $resolvePosition)) {
    throw 'Rhino GSC preloading must run after the retail GSC VM setup and before IW7-Mod custom script loading.'
}
$currentScriptLoading = [IO.File]::ReadAllText($scriptLoading).Replace("`r`n", "`n").TrimEnd() + "`n"
if ($currentScriptLoading -ne $baseScriptLoading -and $currentScriptLoading -ne $previousExperimentScriptLoading -and
    $currentScriptLoading -ne $existingExperimentScriptLoading -and $currentScriptLoading -ne $failedPrelinkExperimentScriptLoading) {
    throw 'Unowned GSC loader edits in build checkout; use an isolated checkout.'
}
[IO.File]::WriteAllText($scriptLoading, $(if ($RhinoExperiment -or $EnemyExperiment) { $experimentScriptLoading } else { $baseScriptLoading }), [Text.UTF8Encoding]::new($false))
$fastfiles = Join-Path $root 'src/client/component/fastfiles.cpp'
$baseFastfiles = (((git -C $root show ($commit + ':src/client/component/fastfiles.cpp')) -join "`n").TrimEnd()) + "`n"
$declaration = "// Paris Rhino optional asset/script extension.`nnamespace paris_rhino { void extend_image_pool(); int donor_flags(const char*); void remember_script(game::XAssetType, game::XAssetHeader, const std::string&); game::XAssetHeader prefer_script(game::XAssetType, const char*, game::XAssetHeader); void augment_netconststrings(game::XAssetType, game::XAssetHeader*, const std::string&); void verify_netconststrings(game::XAssetType, game::XAssetHeader, const std::string&); }`n`nnamespace fastfiles"
$needle = 'reallocate_asset_pool(game::ASSET_TYPE_FX, 2048); // originally 16, iw6 uses 2048'
if (($baseFastfiles.Split([string[]]@($needle), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned pool initialization marker changed.' }
$experimentFastfiles = $baseFastfiles.Replace('namespace fastfiles', $declaration).Replace($needle, $needle + "`n`t`t`tparis_rhino::extend_image_pool();")
$findMarker = 'auto result = db_find_xasset_header_hook.invoke<game::XAssetHeader>(type, name, allow_create_default);'
$addMarker = 'auto header = *header_ptr;'
$addResultMarker = 'auto result = db_add_xasset_hook.invoke<game::XAssetHeader>(type, header_ptr);'
$flagMarker = 'info.allocFlags = game::DB_ZONE_PERMANENT;'
foreach ($marker in @($findMarker,$addMarker,$addResultMarker,$flagMarker)) {
    if (($baseFastfiles.Split([string[]]@($marker), [StringSplitOptions]::None)).Count -ne 2) { throw 'Pinned asset hook marker changed.' }
}
$experimentFastfiles = $experimentFastfiles.Replace($findMarker, $findMarker + "`n`t`t`tresult = paris_rhino::prefer_script(type, name, result);")
$experimentFastfiles = $experimentFastfiles.Replace($addMarker, "const auto paris_rhino_zone = get_current_fastfile();`n`t`t`tparis_rhino::augment_netconststrings(type, header_ptr, paris_rhino_zone);`n`t`t`t" + $addMarker + "`n`t`t`tparis_rhino::remember_script(type, header, paris_rhino_zone);")
$experimentFastfiles = $experimentFastfiles.Replace($addResultMarker, $addResultMarker + "`n`t`t`tparis_rhino::verify_netconststrings(type, result, paris_rhino_zone);")
$experimentFastfiles = $experimentFastfiles.Replace($flagMarker, 'info.allocFlags = paris_rhino::donor_flags(name);')
$currentFastfiles = [IO.File]::ReadAllText($fastfiles).Replace("`r`n", "`n").TrimEnd() + "`n"
# The usermap base loader (ops/frame-cuts, ServerModules pin) is a reversible text edit made earlier: compare without it, put it back after.
$currentFastfiles = Remove-IW7FrameCutText 'src/client/component/fastfiles.cpp' $currentFastfiles $commit
if ($currentFastfiles -ne $baseFastfiles -and $currentFastfiles -ne $experimentFastfiles) { throw 'Unowned fastfiles.cpp changes in build checkout; use an isolated checkout.' }
[IO.File]::WriteAllText($fastfiles, (Add-IW7FrameCutText 'src/client/component/fastfiles.cpp' $(if ($RhinoExperiment -or $EnemyExperiment) { $experimentFastfiles } else { $baseFastfiles }) $commit), [Text.UTF8Encoding]::new($false))
$cutsceneOverlay = $null
$ownerCheatsOverlay = $null
$capacityPeerOverlay = $null
if ($OwnerCheats) {
    $ownerCheatsOverlay = Add-IW7OwnerCheatsOverlay $root $repo
    $cutsceneOverlay = Add-IW7CutsceneOverlay $root $repo
    $nativeSources += @('cutscene.cpp','cutscene.hpp','cutscene_policy.hpp')
    $nativeSources += @('owner_cheats.cpp','owner_cheats.hpp','owner_cheats_policy.hpp','owner_cheats_crypto.hpp')
}
if($capacityWatchBuild.Compiled){$capacityPeerOverlay=Add-IW7CapacityPeerOverlay $root}
# Opt-in only: the upstream-shaped relay (pinned patch) and the lab-only
# certification probe. Each owns its files through a receipt.
if ($VoiceRelay) { $null = Add-IW7VoiceRelayOverlay -NativeRoot $root -SourceRoot $repo -Commit $commit }
if ($VoiceCertify) { $null = Add-IW7VoiceCertifyOverlay -NativeRoot $root -SourceRoot $repo }
# A kept native tree must not carry the sources of another branch's build (a47: a46's script_variables.cpp, left in the tree by its Compile-Check and its
# build, was compiled into a client of a branch without it, so a run measured two changes at once). The capacity family of sources (agent_capacity*,
# script_variables*) that this checkout does not own is removed from the tree: no build of this checkout can want it, and the build of the branch that
# owns it copies it again. (Untracked files only; the tree's own tracked files are never touched.)
$staleSources = @()
foreach ($family in @('agent_capacity*', 'script_variables*')) {
    foreach ($foreign in @(Get-ChildItem -LiteralPath "$root/src/client/component" -File -Filter $family -ErrorAction SilentlyContinue)) {
        if (Test-Path -LiteralPath (Join-Path $repo "src/native/$($foreign.Name)")) { continue }
        & git -C $root ls-files --error-unmatch -- "src/client/component/$($foreign.Name)" *> $null
        if ($LASTEXITCODE -eq 0) { continue }
        Remove-Item -LiteralPath $foreign.FullName -Force
        $staleSources += $foreign.Name
    }
}
if ($staleSources.Count) { Write-Output ("Removed {0} source file(s) of other branches from the native tree: {1}" -f $staleSources.Count, ($staleSources -join ', ')) }
Push-Location $root
try {
    Write-IW7Lap 'overlays'
    $timeStep = Restore-IW7SourceTimes -NativeRoot $root
    Write-Output ("Native sources: {0} unchanged since the last build of this tree (times restored), {1} new or changed." -f $timeStep.Kept, $timeStep.Changed)
    # A lab client (IsolatedLab or Debugger) is a test client: no /GL, no /LTCG, incremental link (ops/build/premake-lab.lua).
    $useLabLink = [bool](($IsolatedLab -or $Debugger) -and !$NoLabLink)
    $labLuaSrc = Join-Path $PSScriptRoot 'build/premake-lab.lua'
    $labLuaHash = if ($useLabLink -and (Test-Path -LiteralPath $labLuaSrc)) { (Get-FileHash -LiteralPath $labLuaSrc -Algorithm SHA256).Hash } else { 'none' }
    $srcList = @((Get-ChildItem -LiteralPath (Join-Path $root 'src') -Recurse -File | Sort-Object FullName | ForEach-Object { $_.FullName.Substring($root.Length) })) -join "`n"
    $premakeKey = ([BitConverter]::ToString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes("$useLabLink|$labLuaHash|`n$srcList"))) -replace '-','').ToLowerInvariant()
    $premakeStamp = Join-Path $root 'build/.premake-inputs.sha256'
    $premakeCached = (Test-Path -LiteralPath (Join-Path $root 'build/iw7-mod.sln')) -and (Test-Path -LiteralPath $premakeStamp) -and ((Get-Content -LiteralPath $premakeStamp -Raw).Trim() -eq $premakeKey)
    if ($premakeCached) {
        Write-Output "Premake: skipped (source tree and premake inputs unchanged)."
    } else {
        if ($useLabLink) {
            Copy-Item -LiteralPath $labLuaSrc -Destination (Join-Path $root 'paris-lab.lua') -Force
            & ./tools/premake5.exe --file=paris-lab.lua vs2022
        } else {
            Remove-Item -LiteralPath (Join-Path $root 'paris-lab.lua') -Force -ErrorAction SilentlyContinue
            & ./tools/premake5.exe vs2022
        }
        if ($LASTEXITCODE) { throw 'Premake failed.' }
        Set-Content -LiteralPath $premakeStamp -Value $premakeKey -NoNewline
    }
    Write-IW7Lap 'source times and premake'
    # Compile in parallel: the lead used to be one cl.exe at a time (/m:1 and MultiProcessorCompilation=false).
    $threads = if ($env:IW7_BUILD_THREADS) { [int]$env:IW7_BUILD_THREADS } else { [Math]::Max(2, [Math]::Min(8, [int]([Environment]::ProcessorCount / 2))) }
    $mp = if ($Serial) { @("/m:$BuildJobs", '/p:MultiProcessorCompilation=false') } else { @("/m:$([Math]::Max(2,[Math]::Min(4,$threads)))", '/p:MultiProcessorCompilation=true', "/p:CL_MPCount=$threads") }
    $msbStart = Get-Date
    # Without a record of a good build nothing proves that the objects in the tree match any source: compile every unit once.
    $currentHashes = Get-IW7SourceHashes -NativeRoot $root
    if (!(Test-Path -LiteralPath (Join-Path $root '.iw7-source-good.json'))) {
        $dropped = Remove-IW7UnitObjects -NativeRoot $root -Units @($currentHashes.Keys | Where-Object { $_ -match '[.](cpp|cc|cxx|c)$' })
        Write-Output "Build integrity: no record of a good build in this tree; $dropped objects dropped, every unit compiles once."
    }
    $integrityRetry = 0
    while ($true) {
        $msbuildOutput = @(& "$installation/MSBuild/Current/Bin/MSBuild.exe" build/iw7-mod.sln @mp /nr:false /v:minimal /p:Configuration=Release /p:Platform=x64 "/flp:logfile=$runtime/voice-build.log;verbosity=minimal")
        $msbuildCode = $LASTEXITCODE
        $msbuildOutput | ForEach-Object { Write-Output $_ }
        $currentHashes = Get-IW7SourceHashes -NativeRoot $root
        # What this run compiled is remembered with the hash of each source, even when the run failed: a later build may rely on it.
        Add-IW7CompiledProof -NativeRoot $root -Current $currentHashes -CompiledNames (Get-IW7CompiledUnitNames -MsbuildOutput $msbuildOutput)
        # The record of the sources goes down after a failed build too (a compile error in one branch made the next build, of another branch,
        # recompile all 415 files): it describes the sources this build saw. A file that failed to compile has an older object than its source,
        # and a file that changes back to an earlier text no longer equals the record, so it keeps its new time and compiles.
        Save-IW7SourceTimes -NativeRoot $root
        if ($msbuildCode) { throw 'Voice build failed.' }
        $unproven = @(Get-IW7UnprovenUnits -NativeRoot $root -Current $currentHashes)
        if (!$unproven.Count) { break }
        if ($integrityRetry -ge 1) { throw ('Build integrity: these sources changed since the last good build and no build log shows them compiled: ' + (($unproven | Select-Object -First 8) -join ', ') + '. Nothing is stored.') }
        $integrityRetry++
        $dropped = Remove-IW7UnitObjects -NativeRoot $root -Units $unproven
        Write-Output ("Build integrity: {0} changed source(s) were not compiled ({1}); {2} stale object(s) dropped, compiling again." -f $unproven.Count, (($unproven | Select-Object -First 5) -join ', '), $dropped)
    }
    Set-IW7GoodBuild -NativeRoot $root -Current $currentHashes
    Write-Output ("MSBuild: {0:n1} s ({1})" -f ((Get-Date) - $msbStart).TotalSeconds, ($mp -join ' '))
    Set-Content -LiteralPath $profileMark -Value $linkProfile
    $script:lapAt = Get-Date
} finally { Pop-Location }
$voiceState = Get-IW7VoiceOverlayState $root
if ($voiceState.VoiceRelay -ne [bool]$VoiceRelay -or $voiceState.VoiceCertify -ne [bool]$VoiceCertify) { throw 'Voice overlay receipts differ from the requested build.' }
$voiceOptIn = [bool]($voiceState.VoiceRelay -or $voiceState.VoiceCertify)
$builtExe = "$root/build/bin/x64/Release/iw7-mod.exe"
$optInImage = $null
if ($voiceOptIn) {
    # Opt-in images never replace runtime/voice-package, which Main and lab tools read.
    $optInImage = Publish-IW7VoiceOptInImage -Runtime $runtime -Executable $builtExe -Symbols "$root/build/bin/x64/Release/iw7-mod.pdb" -Certify:$voiceState.VoiceCertify
    $output = $optInImage.Folder
    $packagedExe = $optInImage.Image
} else {
    $output = Join-Path $runtime 'voice-package'
    New-Item -ItemType Directory -Path $output -Force | Out-Null
    Copy-Item -LiteralPath $builtExe -Destination "$output/iw7-paris-voice.exe"
    $packagedExe = "$output/iw7-paris-voice.exe"
}
$manifestSources = @($nativeSources)
if ($IsolatedLab) { $manifestSources += 'paris_lab_properties.cpp' }
if ($voiceState.VoiceCertify) { $manifestSources += 'voice_test.cpp' }
$manifest = [ordered]@{ Upstream=$commit; Protocol=1; SHA256=(Get-FileHash $packagedExe).Hash; BuiltUtc=[datetime]::UtcNow.ToString('o'); GameplayAcceptance='Pending owner testing'; SourceHashes=@($manifestSources | ForEach-Object { @{File=$_;SHA256=(Get-FileHash -LiteralPath (Join-Path $repo ('src/native/' + $_))).Hash} }) }
$sourceIdentity = & (Join-Path $repo 'ops/Get-SourceIdentity.ps1') -Root $repo
$manifest.OfficialUpstream = if ($ServerModules) { '37abcb260408ce7cdef0dde831bbfcad594510e3' } else { $null }
if ($ServerModules) { $manifest.LoadingNewMapHook = $loadingHook }
$manifest.NativeTree = (& git -C $root rev-parse ($commit + '^{tree}')).Trim()
$manifest.NativeSourceHashes = @(Get-ChildItem -LiteralPath (Join-Path $root 'src') -Recurse -File | Sort-Object FullName | ForEach-Object {
    @{ File=[IO.Path]::GetRelativePath($root,$_.FullName).Replace('\','/'); SHA256=(Get-FileHash -LiteralPath $_.FullName).Hash }
})
$manifest.ProjectCommit = $sourceIdentity.Commit
$manifest.SourceIdentity = $sourceIdentity
$manifest.DownloadCacheOverlay = $downloadCacheOverlay
$manifest.ScriptVarAccessorOverlay = $scriptVarAccessorOverlay
$manifest.FrameCutsOverlay = $frameCutsOverlay
$manifest.ProjectDirty = $sourceIdentity.Dirty
# Retain matching symbols before the next rebuild replaces them. These local
# files enable reliable crash stacks and must never be added to Git.
# Opt-in images keep their symbols in their own image folder.
$symbols = $null
if ($voiceOptIn) { $manifest.SymbolsSHA256 = $optInImage.SymbolsSHA256 }
else {
    $symbols = Join-Path $runtime ('voice-symbols/' + $manifest.SHA256)
    New-Item -ItemType Directory -Path $symbols -Force | Out-Null
    Copy-Item -LiteralPath $packagedExe -Destination (Join-Path $symbols 'iw7-paris-native-trace.exe') -Force
    Copy-Item -LiteralPath "$root/build/bin/x64/Release/iw7-mod.pdb" -Destination (Join-Path $symbols 'iw7-mod.pdb') -Force
    $manifest.SymbolsSHA256 = (Get-FileHash -LiteralPath (Join-Path $symbols 'iw7-mod.pdb')).Hash
}
$manifest.Debugger = [bool]$Debugger
$manifest.Perf = [bool]$Perf
$manifest.AgentCapacity = [bool]$AgentCapacity
$manifest.CollisionProvider = [bool]$CollisionProvider
$manifest.CapacityWatchBuild = $capacityWatchBuild
$manifest.Capacity64Capability=[bool]$capacityWatchBuild.Compiled
$manifest.Capacity64Production=[bool]($Capacity64 -and !$IsolatedLab -and !$Debugger)
$manifest.CapacityWireContract=if($capacityWatchBuild.Compiled){'64-v2'}else{$null}
$manifest.CapacityPeerOverlay=$capacityPeerOverlay
$manifest.CapacityPeerHelperSHA256=if($capacityPeerOverlay){(Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Peer-Overlay.Core.ps1").Hash}else{$null}
$manifest.CapacityCheckpointBuild = $capacityCheckpointBuild
$manifest.CapacityCheckpointOverlayHelperSHA256 = (Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Apply-WatchCheckpointOverlay.ps1").Hash
$manifest.CapacityCheckpointOverlayCoreSHA256 = (Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Checkpoint-Overlay.Core.ps1").Hash
$manifest.CapacityWatchBuildHelperSHA256 = (Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Build-Copy.Core.ps1").Hash
$manifest.WordProvenanceBuild=$wordProvenanceBuild
$manifest.WordProvenanceLifecycle=$wordProvenanceLifecycle
$manifest.WordProvenanceBuildHelperSHA256=(Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Provenance-BuildCopy.Core.ps1").Hash
$manifest.WordProvenanceLifecycleHelperSHA256=(Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Apply-ProvenanceLifecycleOverlay.ps1").Hash
$manifest.WordProvenanceLifecycleCoreSHA256=(Get-FileHash -LiteralPath "$PSScriptRoot/agent-capacity/Provenance-LifecycleOverlay.Core.ps1").Hash
if ($symbols -and (Get-FileHash -LiteralPath (Join-Path $symbols 'iw7-paris-native-trace.exe')).Hash -ne $manifest.SHA256) { throw 'Archived diagnostic executable mismatch.' }
$manifest.ServerModules = [bool]$ServerModules
$manifest.OwnerCheatsEnabled = [bool]$OwnerCheats
$manifest.OwnerCheatsOverlay = $ownerCheatsOverlay
$manifest.CutsceneOverlay = $cutsceneOverlay
$manifest.RigAssetsProbeCapability = [bool]($ServerModules -and $IsolatedLab)
$manifest.RigSceneProbeCapability = [bool]($ServerModules -and $IsolatedLab)
$manifest.RigSceneStockWitnessCapability = [bool]($ServerModules -and $IsolatedLab)
$manifest.BuildProfile = if ($ServerModules -and $IsolatedLab) { 'isolated-modules' } elseif ($ServerModules) { 'server-only' } else { 'experimental' }
$manifest.TestKickHookSHA256 = (Get-FileHash -LiteralPath $botsPath).Hash
$manifest.TestHeapHookSHA256 = (Get-FileHash -LiteralPath $arxanPath).Hash
$manifest.DvarMetadataOverlaySHA256 = (Get-FileHash -LiteralPath $dvarsPath).Hash
$manifest.PlayerChatOverlaySHA256 = (Get-FileHash -LiteralPath (Join-Path $root 'src/client/component/logprint.cpp')).Hash
$manifest.ExperimentalAssets = [bool]($RhinoExperiment -or $EnemyExperiment)
$manifest.ModuleProfile = if ($ServerModules) { 'server-only; Rhino assets and spawns excluded' } else { $manifest.BuildProfile }
$manifest.CountryAnnouncement = 'ipwho.is HTTPS, server only'
$manifest.SessionAliases = 'Temporary duplicate names, server only'
$manifest.IncidentOverlaySHA256 = $incidentOverlay.SHA256
$manifest.IncidentDropOverlaySHA256 = $incidentOverlay.DropSHA256
$manifest.TestPrivacyOverlaySHA256 = $testPrivacyOverlay.SHA256
$manifest.TestHeartbeatSuppressed = $testPrivacyOverlay.TestHeartbeatSuppressed
$manifest.ClientDvarOverlaySHA256 = $clientDvarOverlay.SHA256
$manifest.IncidentRecorder = 'Explicit dedicated paris-incident-log flag; no packet retries or protocol changes'
$manifest.IsolatedLab = [bool]$IsolatedLab
$manifest.VoiceRelay = $voiceState.VoiceRelay
$manifest.VoiceRelayOverlay = $voiceState.VoiceRelayOverlay
$manifest.VoiceCertify = $voiceState.VoiceCertify
$manifest.VoiceCertifyOverlay = $voiceState.VoiceCertifyOverlay
$manifest.VoiceOverlayHelperSHA256 = (Get-FileHash -LiteralPath "$PSScriptRoot/Voice-RelayOverlay.Core.ps1").Hash
if ($IsolatedLab) {
    $manifest.LabPropertiesSHA256 = (Get-FileHash -LiteralPath $properties).Hash
    $manifest.LabAuthSHA256 = (Get-FileHash -LiteralPath $authPath).Hash
}
if ($RhinoExperiment) {
    $manifest.RhinoScriptManifestSHA256 = (Get-FileHash -LiteralPath $scriptManifest).Hash
    $manifest.RhinoScriptAssetCount = $scriptEntries.Count
    $manifest.RhinoScriptLoaderSHA256 = (Get-FileHash -LiteralPath $scriptLoading).Hash
}
if ($EnemyExperiment) {
    $manifest.EnemyProfile = $EnemyProfile
    $manifest.EnemyScriptListSHA256 = (Get-FileHash -LiteralPath $enemyScriptList).Hash
    $manifest.EnemyAnimclassListSHA256 = (Get-FileHash -LiteralPath $enemyAnimclassList).Hash
    $manifest.EnemyScriptAssetCount = $enemyModules.Count
    $manifest.EnemyAnimclassCount = $enemyAnimclasses.Count
    $manifest.EnemyScriptLoaderSHA256 = (Get-FileHash -LiteralPath $scriptLoading).Hash
    $manifest.EnemyAddonScriptSHA256 = (Get-FileHash -LiteralPath "$repo/src/custom_scripts/cp/experiments/paris_enemy_ports.gsc").Hash
    $manifest.EnemyAddonNativeSHA256 = (Get-FileHash -LiteralPath "$repo/src/custom_scripts/cp/experiments/paris_rhino.cpp").Hash
}
$manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$output/build-manifest.json" -Encoding UTF8
if ($symbols) { Copy-Item -LiteralPath "$output/build-manifest.json" -Destination (Join-Path $symbols 'build-manifest.json') -Force }
if ($voiceState.VoiceCertify) {
    # The record ops/voice-certify/Invoke-VoiceCertify.ps1 checks before a run.
    $certifyRecord = New-IW7VoiceCertifyBuildRecord -Image $packagedExe -State $voiceState -IsolatedAppData ([bool]$IsolatedLab) -TestPrivacy ([bool]$testPrivacyOverlay.TestHeartbeatSuppressed) -Upstream $commit -ProjectCommit $sourceIdentity.Commit -ProjectDirty $sourceIdentity.Dirty
    $certifyRecord | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$output/voice-certify-build.json" -Encoding UTF8
}
Write-Output "Prepared private client/server build: $output"
Write-IW7Lap 'manifest and package'
if ($cacheKey -and !$voiceOptIn -and !$Sanitizers) {
    $null = Save-IW7CachedPackage -Key $cacheKey -Exe $packagedExe -Pdb "$root/build/bin/x64/Release/iw7-mod.pdb" -Manifest "$output/build-manifest.json" -ProjectCommit $sourceIdentity.Commit -Switches $switchNames
    Invoke-IW7PackageCachePrune
}
Write-Output ("Build total {0:n1} s of work ({1:n0} s more waiting for the Build reservation)" -f (((Get-Date) - $buildStart).TotalSeconds - $slotWaited), $slotWaited)
}
} finally { if ($nativeTree) { Exit-IW7NativeTree $nativeTree } }
