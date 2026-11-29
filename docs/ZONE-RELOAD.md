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

1. **At the entry of the level load** (detour on `0x1403B9C90`): when a staged file exists for the mod (`mod.ff.next` in `<fs_basepath>/<fs_game>/`) or in
   `usermaps/<map>/` for the map being loaded, and the map's zone is loaded, it frees the level's zones itself (`DB_UnloadFastfilesByZoneFlags(0x80, 0)`, the
   call `FUN_1405AE560` makes for another map). The engine's early return then does not apply and the level is loaded from disk.
2. **Right after the engine's level free** (detour on `FUN_1405AE560`): no level holds the files any more, so every staged file is moved over its target
   (`MoveFileEx`, replace). For the mod, the zone `mod` alone is freed first: the request carries a name pointer that belongs to this component, and the hooked
   match accepts, for such a request only, the zone of that name. Then `mod` is queued again with the start's flags (`GLOBAL_TIER1 | CUSTOM`), before the
   level's zones. A usermap's art zone (`<map>_art`, a global zone of the client) is freed and queued the same way; a level's own files need nothing more.
3. **After the level load**, when the mod was loaded again: the asset name table (`s_assetManager_table`, 0x19C00 entries of 20 bytes) is walked and the
   assets of `mod` that sit behind another zone's entry of the same name are counted. A fresh process links the mod first, so a count above 0 means the
   reloaded game runs another zone's asset where a fresh one would run the mod's. A test tool accepts the reload as equal to a fresh process only at 0.

Console lines (both sides, in the console log):

```
[paris zone reload] ready: staged <file>.next of the mod and the usermaps are taken at the next level load      (at the start)
[paris zone reload] level cp_zmb freed for a fresh load: staged files wait
[paris zone reload] mod mods/szoneway swapped: mod.ff=<bytes> mod.sabl=<bytes>; zone mod freed, queued again
[paris zone reload] usermap cp_iwz swapped: cp_iwz.ff=<bytes> cp_iwz.base=<bytes>
[paris zone reload] mod link order: 0 of <n> assets behind another zone's of the same name (a fresh process: 0)
```
A move that fails says `FAILED(error n)` and leaves the old file; the zone is loaded again either way, so the game stays consistent.

## Freeing the global zone `mod` does not survive; the mod as a level zone (`-paris-mod-level`)

Measured 29 Nov 2026 (iw7-forge private root, 4 of 4 servers, server and joined cells): the free of `mod` by name, the swap and the load all happen and the
game says so (`swapped`, `0 of 74 assets behind`), the level loads, and then the dedicated server ends with exit code -1 before `InitGame`. No crash dump and
no engine error text: a plain `exit()`. Found with an engine patch (`int3` at the game's exit entries, Forge `--patch`): the game's crash handler wrote a dump at
`0x140CD2890` (the engine's quit wrapper), called from `SV_SpawnServer` (`0x140C56050`+0x472) -> `FUN_140C58DD0` -> `FUN_140BC3B80` (the anim class table, built
from the `acl` NetConstStrings list) -> `FUN_1405CFAA0` -> `DB_FindXAssetHeader(ANIMCLASS, "iw7_cp_zom_hoff_dj_vo_04")`: the name lookup of a stock `cp_zmb`
asset fails after the mod was freed and loaded again. The stale frames of the same stack hold the free path's chain walk (`FUN_140A789A0` -> `FUN_1403B58C0`), the
name-chain code of the "third load hangs" section of `docs/USERMAP-BASE.md`. The engine itself frees global zones only together with every zone linked after
them (a mode switch); a global zone freed out of that order leaves the asset name table in a state its next lookup does not survive. What would make it work:
free and load again the whole global set in its start order (the mode switch's own path, `FUN_1405AD050` / `FUN_1405ADA30`), at the cost of reloading
`common_mp` and `common_cp` (a client's UI holds pointers into them: not tried).

**What is used instead.** With the lab switch `-paris-mod-level` (only with `-paris-isolated-lab`) the component keeps `mod` out of the start's global batch
(detour on `DB_LoadXAssets` `0x140A78630`) and puts it FIRST in every level's batch with the level's flags (`DB_ZONE_GAME | CUSTOM`). The engine frees it with the
level and reads it again with the next level, in its own order: the path every map change takes. A staged `mod.ff.next` is swapped in right after the level
free; the next level batch reads it.

**What differs from a fresh process, and the guard.** In a fresh process `mod` is linked before the global and common zones; as a level zone it is linked after
them. For a name both hold, the earlier zone's asset wins (`docs/USERMAP-BASE.md`). The component counts, at the link of each of the mod's assets
(`FUN_140A782B0`, detoured), those whose name and type an earlier zone already holds, and says it after every level load:
`[paris zone reload] mod link order: <shared> of <assets> assets behind another zone's of the same name (a fresh process: 0); first: <type>:<name> ...`.
Forge (iw7-forge `forge/reload.py`) runs a plan in this mode only while that count is 0, and runs it again with the mod as a global zone otherwise.

## Limits

* A mod that overrides a name a global or common zone also holds (a stock weapon, a stock sound alias) is not equal after a reload: the link order line
  says how many assets, and Forge makes such a run on a new process instead. The ONE WAY mod has no such name (its 53 named assets are absent from
  `common_cp`, `global_cp`, `cp_zmb`, `patch_cp_zmb` and the techset lists: `mod.csv` ignores those zones).
* The free and load of `mod` happen while no level is loaded, on the thread of the level load, the same place the engine frees the level.
