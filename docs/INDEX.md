# Index: where things are in iw7-mod-components

One line per entry. Rules for agents are in `AGENTS.md`; the list of every tool of every product is in the
server repository (`docs/DEVKIT.md`, `docs/TOOLS-INDEX.md`). Paths are relative to this repository.

## 1. I have a question about the engine

| Question | Tool | Document | Source test |
|---|---|---|---|
| The engine as data: decompiled code of every function, callers, every read/write of a global in any addressing form, immediates and structure offsets, structures, memory snapshots, the team's knowledge (names, limits) written back; MCP tools; atlases of limits, console variables and script builtins (`limits`, `dvars`, `builtins`) | `ops/engine/engine.py`, `ops/engine/atlas.py`, `ops/engine/engine_mcp.py`, built by `ops/engine/Invoke-EngineAnalysis.ps1` (Ghidra); live reads `ops/engine/live/engine_live.py` | [ENGINE.md](ENGINE.md) | `tests/ops/engine_test.py`, `tests/ops/engine_atlas_test.py`, `tests/ops/engine_collect_names_test.py`, `tests/ops/engine_live_test.py` |
| What is at an address, who calls it, which function mentions a text, console variables | `ops/engine-map/iw7_engine_map.py` | [ENGINE-MAP.md](ENGINE-MAP.md) | `tests/ops/engine_map_test.py`, `tests/ops/engine_map_names_test.py` |
| Where does the game keep a value | `ops/engine-map/iw7_watch.py` with `src/native/paris_watch.cpp`, `paris_watch.hpp` | [MEMORY-WATCH.md](MEMORY-WATCH.md) | `tests/ops/memory_watch_test.py` |
| Frame rate, and which functions cost the time | `ops/engine-map/iw7_perf.py` with `src/native/paris_perf.cpp` | [PERF.md](PERF.md) | `tests/ops/perf_window_test.py` |
| Server frame time, and which script functions and threads cost it (lab dedicated server) | `ops/engine-map/iw7_sperf.py` with `src/native/paris_sperf.cpp` | [SERVER-PERF.md](SERVER-PERF.md) | `tests/ops/sperf_report_test.py` |
| Two costs taken out of every server frame: the per-opcode `replacefunc` check (a one byte filter) and the game log's open/write/close (a kept handle); how fork edits that other overlays rebuild are kept as reversible text edits | `ops/Apply-FrameCutsOverlay.ps1`, `ops/FrameCuts.Core.ps1`, `ops/frame-cuts/frame-cut-edits.json`, `src/native/paris_vm_filter.hpp`, `paris_log_stream.hpp/.cpp` | [FRAME-CUTS.md](FRAME-CUTS.md) | `tests/ops/frame_cuts_test.py`, `tests/ops/frame_cuts_overlay_test.ps1`, `tests/native/vm_filter_test.cpp`, `tests/native/log_stream_test.cpp` |
| A console `print` that never waits for the console host: a ring and a writer thread for the dedicated server's console and console log; the chain of one line and why it blocked | `src/native/paris_console_writer.hpp/.cpp`, fork edits in `ops/frame-cuts/frame-cut-edits.json` (`console.cpp`, `terminal.cpp`) | [CONSOLE-WRITER.md](CONSOLE-WRITER.md) | `tests/native/console_writer_test.cpp`, `tests/ops/frame_cuts_test.py`, `tests/ops/frame_cuts_overlay_test.ps1` |
| Which zone the engine is asked to load and whether it is still resident (`IW7_DB_TRACE=1`, one `[DBTRACE]` line per `DB_TryLoadXFileInternal` call; diagnostic for the `iw7_ship+0xA0F77` join crash) | `src/native/paris_db_trace.hpp`, `ops/frame-cuts/frame-cut-edits.json` | [DB-TRACE.md](DB-TRACE.md) | `tests/ops/frame_cuts_test.py` |
| Load stock zones right before a usermap zone (`usermaps/<map>/<map>.base`, one zone name a line; no file, no effect; a missing zone is logged and skipped) so a custom map's fastfile can carry only its own assets (studio gate G1, reference build). A reversible text edit of `fastfiles.cpp` in the zone load stub | `src/native/paris_usermap_base.hpp`, `usermap_base_policy.hpp`, `ops/frame-cuts/frame-cut-edits.json` | the studio repository `split/README.md` | `tests/native/usermap_base_test.cpp`, `tests/ops/frame_cuts_test.py` |
| What a reload in place does to the stock zone a usermap loads first, and the `resident` line option (the zone is loaded once per game process with the permanent flag; the engine's zone table decides whether to load it); how the engine frees zones (by flag mask) and where the asset name table keeps their entries | `src/native/paris_usermap_base.hpp`, `usermap_base_policy.hpp`, `ops/frame-cuts/frame-cut-edits.json` | [USERMAP-BASE.md](USERMAP-BASE.md) | `tests/native/usermap_base_test.cpp`, `tests/ops/usermap_resident_test.py`, `tests/ops/frame_cuts_test.py` |
| A changed mod or custom map taken by a running game (staged `<file>.next`, swapped at the level free; the early return defeated at its own call): proven for custom maps on warm servers; why a stock level read again in one process ends the server, and where | `src/native/paris_zone_reload.cpp`, `zone_reload_policy.hpp` | [ZONE-RELOAD.md](ZONE-RELOAD.md) | `tests/native/zone_reload_test.cpp` |
| A freeze | `ops/engine-map/iw7_hang.py` with `src/native/paris_hang.cpp` | [HANG.md](HANG.md) | `tests/ops/hang_report_test.py` |
| A crash | `ops/engine-map/iw7_crash.py` with `src/native/paris_stack.hpp` | [CRASH.md](CRASH.md) | `tests/ops/crash_stack_test.py` |
| `zlimit <n>` console command: live cap of alive zombies, `0` = the maximum | `src/native/paris_zlimit.cpp/.hpp` | [OWNER-CHEATS.md](OWNER-CHEATS.md) | `tests/native/zlimit_test.cpp` |
| Who writes this client memory (a hardware data breakpoint on every thread, a per-frame guard; the writer's RIP and stack) | `src/native/paris_write_watch.cpp` (`-paris-write-watch`) | [WRITE-WATCH.md](WRITE-WATCH.md) | the server repository's play launcher, `[WW-TEST]` self test |
| What does the renderer refuse (every pool overflow by id with the engine's text), is the skinned cache full, which entities are drawn each frame, video memory | `src/native/paris_render_meter.cpp` (`-paris-render-meter`) | [RENDER-METER.md](RENDER-METER.md) | `tests/ops/render_meter_test.py` |
| Network update timing | `ops/engine-map/iw7_net.py` with `src/native/paris_net.cpp` | [NET.md](NET.md) | `tests/ops/net_report_test.py` |
| Change the live world of a lab client | `ops/engine-map/iw7_world_live.py` with `src/native/paris_world.cpp` | [WORLD-LIVE.md](WORLD-LIVE.md) | `tests/ops/world_live_test.py` |
| What is on the screen, as data: which UI elements, where, how big, which text, visible or not; defects with no picture | `ops/engine-map/iw7_ui.py` with `src/native/paris_ui.cpp` | [UI-DUMP.md](UI-DUMP.md) | `tests/ops/ui_dump_test.py` |
| Is a capture valid, did two frames differ | `ops/iw7_frame_evidence.py` | [FRAME-EVIDENCE.md](FRAME-EVIDENCE.md) | `tests/ops/iw7_frame_evidence_test.py` |
| What does a captured frame show, as data: the camera and the depth of the frame | `src/native/paris_see.cpp`; the tool is the creator SDK's `tools-source/worldkit/iw7_see.py` | [SEE.md](SEE.md) | in the creator SDK: `tools-source/worldkit/tests/test_see.py` |
| What a function does, as C (no whole-program analysis); who touches a global in any addressing form; the protected code spans of a live process | `ops/engine-map/iw7_decomp.py`, `iw7_xref32.py`, `iw7_dump_spans.py` | [AGENT-CAPACITY-ENGINE.md](AGENT-CAPACITY-ENGINE.md), "Tools" | `tests/ops/engine_xref32_test.py` |
| More than 24 real zombies: the engine's agent limits moved at start (`-agent-capacity n`) | `src/native/agent_capacity.cpp`, build switch `AgentCapacity` | [AGENT-CAPACITY-ENGINE.md](AGENT-CAPACITY-ENGINE.md) | live runs (server repository `docs/ZOMBIE-CAPACITY.md`) |
| More than 4,095 script names (Beast cannot load a feature of 60 new names): the canonical name table of `SL_GetCanonicalString`, `-script-canon-names n` | `src/native/script_canonical.cpp` | [SCRIPT-CANONICAL.md](SCRIPT-CANONICAL.md) | `tests/ops/script_canonical_test.py`, live runs (server repository `docs/BOSS-FIGHTS.md`, "Name budget") |
| Move an engine instruction that must grow (8-bit to 32-bit displacement) into a code cave, planned offline and verified | `ops/engine/cave_plan.py`, `src/native/agent_capacity_caves.inc`, `cave()` in `agent_capacity.cpp` | [CAVE-REWRITER.md](CAVE-REWRITER.md) | `tests/ops/cave_plan_test.py`, `tests/ops/agent_capacity_sites_test.py` |
| A client whose commit follows its use: the engine allocator segments (16 to 128 MB) reserved, head and tail committed, the rest on first touch (on by default, `-no-lazy-commit` or `IW7_LAZY_COMMIT=0` turns it off; -0.65 GB commit at ready, measured) | `src/native/lazy_commit.cpp`, `lazy_commit_policy.hpp` | [LAZY-COMMIT.md](LAZY-COMMIT.md) | `tests/ops/lazy_commit_test.py` |
| Why a map breaks at 178+ lights (not an engine cap: the engine holds 256 visible lights, 8 mask words per tile; the compiler lost its reference culling sphere), every site of the engine light tile builder | `ops/engine/knowledge/engine-knowledge.json` (R_FrustumLights_*) | [LIGHT-CAP.md](LIGHT-CAP.md) | x64-zt `tests/iwzmap_light_ref_tests.cpp` |
| Are static models dropped (`too many visible static models (record bytes 4096 ...)`), where is the 4,096 cap (the sun shadow tile caster list, `FUN_140DD03A0`: not the camera's draw path), and what does `camera outside umbra view volume` mean for a usermap (Umbra fallback = all visible; our tome has one cell, no occlusion) | `src/client/component/renderer.cpp` of the client tree | [SMODEL-CAP.md](SMODEL-CAP.md) | none (read-only study) |
| Why the static light voxel lists stop at 65,535 entries (a u16 leaf address = an `R16_UINT` view, `FUN_140DD0B90`), what the compiler does about it (budget policy: predicted 55,728 entries and 44 times fewer extra light refs on Arcade r17, not built yet; measured: no shader of a default frame reads the tree), how the engine could be widened | `ops/engine/knowledge/engine-knowledge.json` (voxel tree) | [VOXEL-LIGHT-CAP.md](VOXEL-LIGHT-CAP.md) | x64-zt `tests/iwzmap_voxel_lists_tests.cpp`, Studio `tests/test_voxellights.py` |
| Ghidra project, scoped reads | `ops/Install-ReTools.ps1`, `ops/re-tools/` | [RE-TOOLS.md](RE-TOOLS.md) | `tests/ops/re_tools_sdk_test.py` (retained check: needs the Python environment made by `ops/Install-ReTools.ps1`) |

The Python readers are covered by source tests. The native side of these tools (`paris_perf.cpp`, `paris_sperf.cpp`, `paris_net.cpp`,
`paris_hang.cpp`, `paris_world.cpp`, `paris_see.cpp`, `paris_stack.hpp`, `paris_lab_properties.cpp`, `paris_debugger.cpp`) has no
source test of its own: it is proven by live runs in the server repository's engine lab.

## 2. I need to run or build

| Need | Where |
|---|---|
| Scheduler and leases (who may run what, and when) | [RESOURCE-WORKFLOW.md](RESOURCE-WORKFLOW.md), read "Shareable runtime leases" first. Code: `ops/Resource-Scheduler.Core.ps1`, `ops/Resource-Scheduler.ps1` |
| Native build, every profile | `ops/Build-Voice.ps1` (historic name: it is the native build entry for all profiles, not only voice) |
| The build cache: lab client packages by input hash, the one shared native tree, unit tests by their own inputs, cleanup of old build folders | [BUILD-CACHE.md](BUILD-CACHE.md). Code: `ops/build/Build-Cache.Core.ps1`, `ops/build/Invoke-BuildCleanup.ps1`. Test: `tests/ops/build_cache_test.ps1` |
| Does my native source compile? (before any full build) | `ops/Compile-Check.ps1 -NativeRoot <tree built once by Build-Voice> -Source src/native/<unit>.cpp`: export and build-list gate (`ops/compile_check_exports.py`), then only that translation unit with the project's real flags (about 2 s; a full build with the same error: 127 s). Test: `tests/ops/compile_check_exports_test.py` |
| Supervised sessions, incident stream, captures | [DEBUGGER.md](DEBUGGER.md) from "Entry points". Code: `ops/Debug-Server.ps1`, `ops/Debug-Session.ps1`, `ops/iw7_debugger.py`, `ops/iw7_watch.py`, `ops/iw7_capture.py` |
| Standard client build and Aurora updates | [STANDARD-CLIENT-UPDATE.md](STANDARD-CLIENT-UPDATE.md), `client-profiles.json`, `ops/Build-StandardClient.ps1`, `ops/standard-client/` |
| A dvar the server sets before the client has it (`setclientdvar` of a new name; the crash at `iw7_ship.exe+0x12C6DAF`) | [CRASH.md](CRASH.md) "Known crashes". Code: `ops/Apply-ClientDvarOverlay.ps1`, `tests/ops/client_dvar_overlay_test.ps1` |
| Private test server overlay (password, LAN only, no master heartbeat) | `ops/Apply-TestPrivacyOverlay.ps1`, `src/native/paris_test_safety.hpp`, `tests/ops/test_privacy_overlay_test.ps1` |
| Source workspace and the local judge | `bootstrap.ps1`, `checks.ps1`, `checks.json`, `ops/source_workspace.py`, `ops/check_boundaries.py`, `ops/check_product.py` |
| Test and land a change | Commands and prerequisites: `README.md`, "Run the local judge". When a run counts as a pass and when to merge: `AGENTS.md`, "How to land". What never to do (assets, keys, Main and Canada, the owner's game folder, leases): `AGENTS.md`, "Safety rules that never change" |
| Native C++ unit tests | `tests/native/`, compiled and run by `ops/Build-Voice.ps1 -TestsOnly`; in the judge as `native_unit_tests` (`tests/ops/native_unit_tests.ps1`, about 40 s, takes the Build slot) |

## 3. Voice

| Subject | Where |
|---|---|
| Status, design, build | [VOICE.md](VOICE.md). Voice is not accepted: it has not been heard working in game |
| Certification harness | [VOICE-CERTIFY.md](VOICE-CERTIFY.md), `ops/voice-certify/`, `tests/voice-certify/` |
| The relay itself | `ops/voice-relay/0001-Relay-voice-chat-through-the-server.patch` (exact bytes are pinned; never edit), applied only by `ops/Build-Voice.ps1 -VoiceRelay` through `ops/Voice-RelayOverlay.Core.ps1` |
| Kept from the retired relay's analysis | `ops/Invoke-VoiceAnalysis.ps1`, `ops/ghidra/voice-functions.csv` (may serve the new relay's address checks) |

## 4. Shipped features owned here

[OWNER-CHEATS.md](OWNER-CHEATS.md) (owner-only native console), [CUTSCENE-VOTE.md](CUTSCENE-VOTE.md),
[PLAYERS8.md](PLAYERS8.md), [AGENT-OFFHAND.md](AGENT-OFFHAND.md), [STOCK-LINKS.md](STOCK-LINKS.md).

## 5. Name trap: two tools called iw7_watch.py

- `ops/iw7_watch.py` is the live incident stream of the debugger. The server verifies it by length and hash; it
  keeps its name and its bytes.
- `ops/engine-map/iw7_watch.py` is the memory watch reader.

They are different tools. Always write the folder.

## 6. Paths other products take

Three other products take files from this repository by exact path, listed in the `dependencies` of their own
`product.json`:

| Consumer | Paths taken | Of which no longer on `main` |
|---|---|---|
| iw7-paris-server | 181 | 63 |
| x64-zt-extensions | 120 | 60 |
| iw7-creator-sdk | 26 | 3 |

- The paths are under `ops/` (root), `ops/native/`, `ops/agent-capacity/`, `ops/standard-client/`,
  `ops/voice-agent/`, `src/native/`, `tests/native/`, `tests/ops/`, `client-profiles.json` and eleven `docs/`
  paths. None is under `ops/engine-map/`, `ops/voice-certify/`, `ops/re-tools/` or `tools-source/`.
- **Do not rename or move these paths** without changing the consumer in the same piece of work.
- **The consumers do not take `main`.** They pin the branch `pin/server-447c1ad-shareable` (commit `9a3d30b`:
  `447c1ad` plus three scheduler commits). That branch is not an ancestor of `main`, and must never be deleted or
  rewritten. The paths "no longer on main" are the old voice relay, retired from `main` on 2026-11-09. The
  scheduler changes of 2026-11-10 for shareable leases exist on both lines.
- So nothing landed on `main` changes what the consumers or the public servers use today. Moving the consumers to
  `main` is separate work with its own verification on the deployment side; it is not done by editing this
  repository.
- Verified from outside by exact bytes: `ops/iw7_watch.py` (server), the dependency archive named in
  `dependency-package.json`, `ops/voice-relay/*.patch`, `tools-source/community-download/` (own manifest and
  receipts).

## 7. Kept, with no check of their own

| File | Note |
|---|---|
| `ops/RenderDoc-Capture.py` | last used October 2026; called by nothing; no check |
| `ops/Get-ServerInfo.ps1`, `ops/Get-SourceIdentity.ps1` | helpers called by other scripts here; no check of their own |
| `ops/RenderDoc-Fixture.py`, `ops/Send-ServerCommand.py`, `ops/Install-ReTools.ps1` | run by hand (named only by documents: `VOICE.md`, `COLLISION-PROVIDER.md`, `RE-TOOLS.md`); called by no script; no check |
| `ops/New-OwnerCheatsKit.ps1` | makes key files; the judge runs it only inside `tests/ops/owner_cheats_test.ps1`, in a scratch folder. Never add a check that prints or makes real keys |
| `ops/Test-CollisionProvider.ps1` | the only caller of `tests/native/collision_provider_test.cpp` outside the native build |
| `ops/Package-CapacityClient.ps1`, `ops/agent-capacity/Smoke-Normal.ps1`, `config/Launch-IW7-Paris48.bat` | capacity 48/64 effort (October 2026), still the subject of open pull requests |
| `ops/voice-agent/Recorder-Probe.cs` | last file of a retired folder; used by `ops/Resource-RecorderOwnedProcess.Core.ps1` and its test |
| `tools-source/community-download/` | self-contained harness; its tests run through its own `Harness.ps1` and `run_tests.py`, not through `checks.json` |
| `ops/agent-capacity/inventory.json`, `ops/agent-capacity/recipe.json` | frozen plans taken by the server by path; they contain machine paths of the day they were made and are not edited |
| `src/ui_scripts/bo3_zombies_hud/`, `ops/Test-BO3HUDSource.ps1`, `ops/raygun/` | October prototypes; their source checks still pass |

## 8. History

Dated documents are records, not instructions. A document was left in place when another product names its path
or an open pull request edits it; it then starts with a line saying it is history.

Archived in `docs/archive/`:

| Document | What it records |
|---|---|
| `AUTHOR-PLATFORM-CONTACT.md` | source adapter for author platform contact, October 2026 |
| `RETAINED-WORK-INTEGRATION.md` | how retained October work was integrated after the extraction |
| `RUNTIME-PROBE-DESIGN.md` | a proposal, never built; see MEMORY-WATCH and WORLD-LIVE |
| `DIA-PROVIDER-QUALIFICATION.md`, `SOURCE-GUARD-ROOT-CANDIDATE.md` | plan and candidate of the refused debugger symbol-provider qualification |
| `IW7-NEUTRAL-CLONE.md` | neutral clone source profile of the Ray Gun prototype |
| `DEBUGGER-CLIENT018-2026-10.md` | journal of the refused Client018 / symbol-provider attempts, cut from `DEBUGGER.md` |
| `RESOURCE-WORKFLOW-HISTORY-2026-10.md` | October policy prose, validation and rollout records, cut from `RESOURCE-WORKFLOW.md` |
| `VOICE-HISTORY-2026-10.md` | history of the retired relay and its evidence index, cut from `VOICE.md` |
| `README-2026-10.md` | the README as it was until 2026-11-10 |
| `AGENTS-HISTORY-2026-10.md` | the October rules of `AGENTS.md`, with a table saying what replaced each |

History left in place in `docs/`: `AGENT-CAPACITY.md` (in French), `MODDING-ENGINE-RE.md`,
`AURORA-OCTOBER-UPDATE.md`, `BO3-ZOMBIES-HUD.md`, `RAYGUN-WEAPON.md`, `COLLISION-PROVIDER.md`,
`COLLISION-PLAYER-CONTACT.md`. Evidence files (`docs/evidence/*.json`,
`docs/agent-capacity-qualification-20261019.json`) and `migration/` (provenance of the extraction from the server
repository) are never edited.
