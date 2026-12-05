# Zone load trace (`IW7_DB_TRACE=1`)

Diagnostic for the official-client join crash at `iw7_ship+0xA0F77` (relink path `FUN_140A7C8A0` -> `FUN_1403BB480` copies from `zone->blocks[2].data`, null, while `DAT_1453E7340 == 0`). It names the zone the engine is asked to load and says whether that zone is still in the zone slot table. Off by default: without the variable the stub does one cached environment lookup and nothing else.

`src/native/paris_db_trace.hpp`, called from `db_try_load_x_file_internal_stub` in `fastfiles.cpp` (text edit in `ops/frame-cuts/frame-cut-edits.json`, so every lab/production client built from this branch has it). One line per call, before the engine runs, in the client console log (`client.stdout.log`):

```
[DBTRACE] try_load zone=<name> flags=0x<hex> base_map=<0|1> was_paused=<0|1> failure_mode=<n> resident_slot=<n|-1> slot_e58=<0|1|-> slot_eb8=<0|1|-> g_1453e7340=<n> zones_resident=<n>
```

- `flags`, `base_map`, `was_paused`, `failure_mode`: the stub's own arguments (alloc flags, `is_base_map`, `was_paused`, `failure_mode`).
- `resident_slot`: slot (1..0x174) whose name equals `zone` (case-insensitive, like `FUN_1403BC3A0`), -1 when the zone is not resident. `slot_e58` / `slot_eb8`: the bit of that slot in the qword bitsets at `0x145677E58` / `0x145677EB8` (the relink decision of `FUN_140A7ADF0` is "name found AND e58 bit clear"). `-` when not resident.
- `g_1453e7340`: byte `DAT_1453E7340`. `zones_resident`: slots in use.

Offsets (engine atlas, `ops/engine/engine.py decomp`): zone table `0x143A124F8`, stride `0x478`, `0x175` slots, name = first field (`FUN_1403BC3A0`, `DB_Zones_GetZoneNameFromIndex` `0x1403BC410`, `DB_Zones_IsValidZoneIndex`); bitsets and flag from `FUN_140A7ADF0`.

Test (the lab client at the pin `cfca45b` has no `vid_restart` on an `fs_game` mismatch; that is v1.1.0 behaviour, and the official exe cannot carry this trace; Forge's mod swap runs the same `vid_restart` + rejoin on the lab client):

```
# build the lab client from this branch (lead), then
python -B C:\forge\forge.py run tests/scenarios/gamelab/netlab-stock-crowdfar.json --joined --fresh --exe <built iw7-paris-voice.exe> --launch-env IW7_DB_TRACE=1 --fs-game mods/paris --mod-ff <modA>\mod.ff
python -B C:\forge\forge.py run tests/scenarios/gamelab/netlab-stock-crowdfar.json --joined --exe <same exe> --launch-env IW7_DB_TRACE=1 --fs-game mods/paris --mod-ff <modB>\mod.ff
# the second run swaps the mod in the kept pair: the client runs vid_restart and rejoins (docs: FORGE.md, "A joined pair has only fs_game in its key")
# the joined client's console log is in the run's evidence folder:
grep -h "\[DBTRACE\]" <evidence>/client.stdout.log
grep -h "\[DBTRACE\].*resident_slot=[0-9]" <evidence>/client.stdout.log   # the zones asked for while still resident = the relink candidates
```
