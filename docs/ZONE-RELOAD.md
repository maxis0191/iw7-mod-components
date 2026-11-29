# Zone reload: a changed mod or usermap in a running game (29 Nov 2026)

`src/native/paris_zone_reload.cpp` (rules: `zone_reload_policy.hpp`, test `tests/native/zone_reload_test.cpp`). A test tool writes the new file next to the
old one as `<file>.next` (in `mods/<name>/` for a mod, in `usermaps/<map>/` for a custom map); the game takes it at its next level load. No new process, no
new memory reservation. Forge uses it to retarget a warm cell (`forge/reload.py` in iw7-forge, `docs/FORGE.md` "Warm reload" in iw7-paris-server).
Without a staged file nothing changes.

## What the engine does without it (read from the engine database and from running processes, 29 Nov 2026)

* **A `map` of the map that is loaded reads nothing.** The level load `0x1403B9C90 (map, flags)` (callers: the dedicated server's spawn `0x140C56050`, the
  client's `CL_MainMP_ConnectAndPreloadMap`, party) returns at once when `Com_GameMode_SupportsFeature(0xB6)` and the map's zone is in the zone table with
  its loaded byte set (`+0x475`, `FUN_1403BC470`) and no preload or UI-scene flag (`FUN_1403BC690`, `FUN_1403BC4C0`). Measured in a joined pair: every warm run
  of a plan made the client load only `cp_zmb_load`, never `cp_zmb`; the server's zone table slot of `cp_zmb` (55) was the same byte for byte before and
  after a run. A changed usermap is therefore never read by a warm `map`.
* **Otherwise the level's zones are freed first**: `FUN_1405AE560` = `DB_UnloadFastfilesByZoneFlags(0x80)` when the in-use flags hold 0x80, then the new
  level's zones are queued (`FUN_1405DDDB0`) and loaded.
* **The mod is a global zone.** `fastfiles.cpp` `load_fastfiles1_stub` adds `mod` (`DB_ZONE_GLOBAL_TIER1 | DB_ZONE_CUSTOM`) to the start's zone batch; in the
  zone table its flags are 0x2 (the custom flag is cleared by `skip_extra_zones_stub`) and its memory slot 2 (no PMem stack: only zones with flags 0xC0 get
  the `$zone` / `$basezone` stacks, `FUN_1403BCC40`). No level free touches it: a changed `mod.ff` is read only by a new process.
* **The engine frees zones by flag mask, never by name**, for these flags. `FUN_140A7B7D0` (the body of `DB_UnloadFastfilesByZoneFlags`) walks the 373 zone
  slots and frees each zone that the match `FUN_1403BBF40 (request, zone flags, zone name)` accepts: `(request flags & zone flags) != 0`, and the name
  compared only when the zone's flags hold a bit of 0xF800. A free of mask 0x2 frees every global zone (`global_mp` and its techsets, patch and language
  zones with it).
* **Load order is precedence.** The zone linked first holds a name; a later zone's asset of the same name is thrown away (same family) or parked behind it
  (`docs/USERMAP-BASE.md`, "Which asset is used"). In the zone table of a server started with a mod (29 Nov 2026), `mod` is slot 30 and `global_mp`,
  `global_cp`, `common_mp`, `common_cp` are slots 31 to 50: the mod is linked before them.

## What the component does

1. **The early return is told "not loaded" while staged files wait.** The level load's own check (the call at `0x1403B9CFB` to `FUN_1403BC470`, the
   loaded byte of the map's zone) is replaced at that call site only: while a staged file exists for the mod (`mod.ff.next` in `<fs_basepath>/<fs_game>/`) or
   in `usermaps/<map>/` for the map being loaded, it answers 0. The engine then takes the path of another map: its fastfile setup (`FUN_1405AD6A0`), then the
   level free at its own point (`FUN_1405AE560`), then the queue of the level's zones. (A first version freed the level itself at the entry of the level load;
   kept for the record below, it ended every server whose stock level was read again.)
2. **Right after the engine's level free** (detour on `FUN_1405AE560`): no level holds the files any more, so every staged file is moved over its target
   (`MoveFileEx`, replace). For the mod, the global zone `mod` alone is freed first: the request carries a name pointer that belongs to this component, and the
   hooked match accepts, for such a request only, the zone of that name; then `mod` is queued again with the start's flags (`GLOBAL_TIER1 | CUSTOM`), before the
   level's zones. A usermap's art zone (`<map>_art`, a global zone of the client) is freed and queued the same way; a level's own files need nothing more.
3. **After the level load**, when the mod was loaded again, the assets of `mod` that sit behind another zone's entry of the same name are counted (asset name
   table `s_assetManager_table`, 0x19C00 entries of 20 bytes).

Console lines (both sides, in the console log):

```
[paris zone reload] level cp_iwz loaded again for staged files
[paris zone reload] usermap cp_iwz swapped: cp_iwz.ff=<bytes> cp_iwz.base=<bytes>
[paris zone reload] mod mods/szoneway swapped: mod.ff=<bytes> mod.sabl=<bytes>; zone mod freed, queued again
[paris zone reload] mod link order: 0 of <n> assets behind another zone's of the same name (a fresh process: 0)
```
A move that fails says `FAILED(error n)` and leaves the old file; the zone is loaded again either way, so the game stays consistent. Everything above runs only
with `-paris-isolated-lab` (the test laboratory's switch): the public servers never run it.

## Proven: a changed custom map on a warm server (29 Nov 2026)

iw7-forge private root, the map team's own batch (Studio `sz8_doors`, `sz8_power_perks`, `sz8_rounds`, plans of `C:\studio-data\sz\arcade\r10\plans`): one server,
three map changes in a row between two builds of `cp_iwz` (r8 Arcade, 200.9 MB, and the Fare build of the same day, 229.5 MB, both reference builds with a
resident `cp_zmb` base). The first run after each change: 5.7 to 6.2 s; the same run on a new server: 32 to 52 s. Every verdict the same as on a new server
(21/21, 19/19, 14/14). The census plan on the same two builds (four reloads in a row): the entity counts of each build, server commit flat at 1.35 to 1.37 GB.

## Not done: a changed mod on a stock map (29 Nov 2026)

**The engine does not survive reading the same stock level again in one process.** With a staged file and the stock map `cp_zmb`, the level is freed and
loaded again, and the dedicated server then ends with exit code -1 before `InitGame`: no crash dump, no engine error text, a plain `exit()`. The same with no mod
at all (control: a dummy staged `usermaps/cp_zmb/cp_zmb.arena`, 2 of 2), with the level freed by this component at the entry of the level load and with the
engine's own free order (point 1 above). With a mod it happens whichever way the mod is reloaded: as the global zone freed by name (4 of 4) or as a level zone
(`-paris-mod-level`, below: 4 of 4). The usermap proofs above survive because their stock zone `cp_zmb` is a resident base that is never freed.

Where it ends, found with an engine patch (`int3` at the game's exit entries, iw7-forge `--patch`; the game's crash handler then writes a dump): `0x140CD2890`
(the engine's quit wrapper) from `SV_SpawnServer` (`0x140C56050`+0x472) -> `FUN_140C58DD0` -> `FUN_140BC3B80` (the anim class table, built from the `acl`
NetConstStrings list) -> `FUN_1405CFAA0` (entry 11 of that list) -> `DB_FindXAssetHeader(ANIMCLASS, "iw7_cp_zom_hoff_dj_vo_04")`, a `cp_zmb` asset. The stale
frames of the same stack hold the free path's chain walk (`FUN_140A789A0` -> `FUN_1403B58C0`), the name-chain code of the "third load hangs" section of
`docs/USERMAP-BASE.md`. **The change that would make it possible:** find why that anim class is not found after `cp_zmb` was freed and read again (next
measurement: the asset name table's chain for `iw7_cp_zom_hoff_dj_vo_04` type 0x22 before and after the reload, and what `FUN_1405CFAA0`'s lookup returns),
or keep the stock zone resident across the reload (as a usermap's base is) so only the mod and the level's own zone come and go.
Until then a changed mod on a joined pair is taken by iw7-forge's `JoinedCell.swap_mod` (the client's `vid_restart` reads the mod again; the server half is a new
process: 45 to 51 s), and a server cell with a changed mod boots a new server.

**The mod as a level zone (`-paris-mod-level`, kept for that work).** The component keeps `mod` out of the start's global batch (detour on `DB_LoadXAssets`
`0x140A78630`) and puts it first in every level's batch with the level's flags (`DB_ZONE_GAME | CUSTOM`), so the engine frees and reads it with the level. It
links after the global and common zones instead of before them: at the link of each mod asset (`FUN_140A782B0`, detoured) the component counts those whose name
and type an earlier zone holds (a shader named by its 16-hex content hash is counted apart: the same bytes) and says it at every level load. The ONE WAY zone
shares 14 of its 119 assets with earlier zones (technique sets, vertex declarations, the stock image `vfx_tracer_default`: copies its build makes of stock
assets) and 7 shaders of the same hash; iw7-forge runs such a mod as a global zone. A cold joined run in this mode passes (2 of 2 expects, frames of the held
weapon); a warm reload in it ends the server like every stock-level reload above.
