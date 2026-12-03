# Static model cap: what "too many visible static models (record bytes 4096, limit 16384)" means (worker E1, 3 Dec 2026)

Finding of `C:\studio-data\engine\r1\R1.md` (section 1 and 4b-4): at every camera jump, in all 6 Station Zero zones, the client prints `[renderer] camera outside umbra view volume` and then `[renderer] too many visible static models (record bytes 4096, limit 16384)`. The question was whether props are dropped, where the limit is, and what raising it costs. All addresses are of `iw7_ship_live` (the engine database, `ops/engine/engine.py`); the client text is `src/client/component/renderer.cpp` of native tree `cfca45b11e-1` (`r_warning_stub`). Nothing was run, patched or built: read-only decompilation plus the compile log of integ10.

## Result in one paragraph

The 4,096 cap is **not on the camera's draw path**. `FUN_140DD03A0` is the collector of the **sun shadow tile caster lists**: it is called only from `FUN_140DCD6E0`, which `FUN_140DCD630` runs for each cascade slot (0 or 1) and each cached shadow tile of that cascade (`[frame + 0x2fe0 + slot*0x48170]` tiles, up to 9 a cascade, stride 0x8028), when sun shadow mode `[client + 0x2534]` is on. The main camera goes through `FUN_140DCC700` (the same function pair `FUN_140DCF0C0` / `FUN_140DCED50` with the record caps), never through the 4,096 test. So the message means: **a sun shadow tile built in that frame holds at most 4,096 casting static models; the others do not cast a sun shadow into that tile**. It does not mean props are missing from the screen. What is read in code or in the compile log:

1. Warning id 0x17 with count 4096 comes from `cmp ebx,0x1000` at 0x140DD060A (the 4,097th candidate of a tile's visible-model bitset).
2. The bitset is all ones when Umbra's query fails: query result 5 makes `FUN_1405FB6D0` print warning 0x73 ("camera outside umbra view volume") and call `FUN_140DE3680`, which `memset`s the surface and static model visibility bitsets to 0xFF (that query's own slot, `[query + 0x84]`).
3. The usermap has **5,433 static models** (compile log `iwzmap: 5433 static models`), more than 4,096; a tile built from an all-ones bitset therefore truncates by up to 1,337 models (24.6 %).
4. The tile is a **cache entry** (`FUN_140E478D0` looks up a pool entry by cascade, tile x, tile y, scale: `FUN_140E48FA0`; a hit with a valid entry is reused, a miss recycles the least recently used one). The truncated list stays in the entry until the entry is recycled (70 entries per cascade), so the loss is **not just one frame**: those props cast no sun shadow in that tile until the tile is rebuilt.
5. R1 sees both lines at the first frame after each teleport (new tiles are built there) and never in a steady window.

Which props: the highest model indexes of the world's static model array (a block, not the distant ones). Visible effect, expected but **not measured**: missing sun shadows from some props on the lit ground of the jump area; whether Station Zero (underground, sun parameters from its vision files) shows any is not read. The printed words are wrong in iw7-mod's `renderer.cpp`: "record bytes 4096" is the **model count** (argument a of the warning) and "limit 16384" is hard-coded text; the 16,384-byte record limit is another site that did not print. A patch is a design job with several consumers, not one constant, and it is **not worth doing for this**: see "What to do".

## The three sites of warning id 0x17

Fixed for the ServerModules pin by `ops/build/smodel-warning.patch` (applied by `Build-Voice.ps1` after the tree reset; part of the native build cache key through `ops/build/`): the stub names the caller from its return address and prints `[renderer] 0x17 <site> (call site 0x..., <quantity> a, limit b)`, one one-second throttle slot per site plus one for an unknown caller. Verified against the disassembly of the three calls: `b` is `r8d` in every site, the constant 0x1000 at 0x140DD0938 and the record capacity `[lists+0x14]` at 0x140DCE22A and 0x140DCE614, so "limit" is the real second argument. Source and patch check only (`git apply --check` on the pinned tree); not compiled, not run.

`FUN_140E4B0B0(0x17, a, b)` is the renderer's report of "static model not drawn". Three callers, one message in iw7-mod:

| Site | Condition | `a` printed as "record bytes" | What it is |
| --- | --- | --- | --- |
| `FUN_140DD03A0` at 0x140DD0938 (`mov r8d,0x1000` before the call) | visible static model number 4,097 of a view | **the count, 4096** (and `b` = 0x1000, not printed) | **the one that fires** |
| `FUN_140DCE190` at 0x140DCE22A | the per-view record area has no room for one model group's surface record (`record[0x14] < record[0x10] + size`) | the new end offset (above 16,384 by construction) | iw7-mod sets that capacity to `smodel_view_record_bytes` 0x4000 per view (lists+0x14) |
| `FUN_140DCE4C0` at 0x140DCE614 | same test for a model's lod record | the new end offset | same |

Why the first site is the one seen: with the iw7-mod stub the record capacity is 0x4000 bytes and any record overrun prints an end offset greater than 16,384, never 4096; R1 prints 4096 at every zone. If the first site is lifted, the 16,384-byte record area (per view, `frame_data_records` 0x43C400 + 0x1898 counter, carved by `r_init_smodel_lists_stub`) is the next limit at 0x17 and prints its own offset.

## `FUN_140DD03A0` (the collector): what happens at the limit

Arguments: cascade slot `param_2` (0 or 1), sun shadow tile `param_3`. It reads the visible static model **bitset** of that view (`[DAT_148B9D798 + 0x40 + (param_2*9 + 0xc + param_3)*8]`, `[+0x28]` words), takes the set bits by word ascending and bit from the top (`clz`), tests each model (flags `0xA2 & 0x810`, lod mask `0xB4`, material set `0xB5`, `smodel+0x10 & 2`, and a call `FUN_140E26870`), and for each accepted one writes a **10-byte record** at `view + 0x1d4 + n*10` (model index u16, three u16 screen-space bounds with a lod nibble) and increments `n`. At `n = 0x1000` and one more candidate: warning, `view+0x1d2 = n` (u16 count) and **return**. The rest of the bitset is never read: the models dropped are the **highest model indexes of the world's static model array** (not the farthest or the smallest), as a block. The next steps (`FUN_140DD0040`, `FUN_140DCD6E0`: lod choice, grouping into draw lists) only see the 4,096 kept. There is no fallback and no retry.

Per view: the cap is applied to each sun shadow tile separately. The warning carries neither the cascade nor the tile; the pinned iw7-mod stub prints at most once a second per id and **one throttle slot covers the three 0x17 sites**, so a record-area 0x17 in the same second is hidden behind it (0x18 and 0x19 have their own slots and did not print). `ops/build/smodel-warning.patch` gives each site its own slot (above).

## Where the limit is set and what a patch changes

The cap is **not a pool size or an allocation**: it is the geometry of the **view struct**. The 4,096 records occupy `view+0x1d4 .. +0xA1D4` (4096 x 10 = 0xA000). The struct goes on at `+0xA1D8` (`FUN_1405FB190` reads a qword there), `+0xA1E0 / +0xA1E8` (the two links of an LRU ring: `FUN_140E48FA0`, `FUN_140E478D0`) and its stride is **0xA1F0 = 41,456 bytes**. The pool is static: `FUN_140E49990` builds 2 sets x 0x46 (70) views at `0x14A5F3300` (set stride 0x2C47A0, `imul r,r,0xA1F0` at 0x140E499E1, 0x140E49A64, 0x140E49A92), pointer table at `0x14AB7C240`; the region `0x14A5F3300 .. 0x14AB7C240` is exactly 2 x 0x2C47A0 = 5.8 MB of `.bss`. A view pointer reaches `FUN_140DD03A0` through the frame data (`[hook_renderer_148F73088 + 0x2fe8 + slot*0x48170 + view*0x8028]`, written by `FUN_140E478D0+0x4B3`).

Patch design to lift the cap to N (not applied, not built):

1. `0x140DD060A cmp ebx,0x1000` and the `mov r8d,0x1000` of the warning: N.
2. Grow the struct: stride `0x1D4 + N*10 + 0x1C`, fields at `+0xA1D8/+0xA1E0/+0xA1E8` moved to `0x1D4 + N*10 + 4/+0xC/+0x14`: the 11 instruction sites found (7 with displacement `0xA1E0`, 1 with `0xA1D8`, the three `0xA1F0` multiplies: `engine.py imm 0xa1e0 --disp`, `imm 0xa1d8 --disp`, `imm 0xa1f0`) plus every other reader of fields past the record array that the instruction index shows as `+0xA1xx` (the list needs `imm 0xa1e4`, `0xa1ec`, `0xa1f0 --disp` as well before a patch).
3. Relocate the pool: the `.bss` region cannot grow. iw7-mod already does this for the static model lists (`smodel_pool`, x32): allocate `2 x 70 x stride` with `VirtualAlloc`, run `FUN_140E49990` over the new base (its three constants and the `0x14A5F3300` base are rip-relative data refs: re-implement the function in the component, as `r_init_smodel_lists_stub` does for its init).
4. Consumers sized for 4,096: `FUN_140DCD6E0` holds `local_4048[16384]` (4 lists x 0x1000) and `local_8928[18432]` on the stack and a `local_4128[56]`: they must be audited and grown with N (not proven that they index by model number; do not assume).
5. The set-1 views also own a **0x10800-byte block** each (`FUN_140E49990`: `0x14A170300 + n*0x10800`, pointer stored at view `+0xA1D8`, read by `FUN_1405FB190` into a per-query table at `0x144EC00E0`; `FUN_1405FB6D0` passes it to the Umbra query as an output scratch): 70 x 0x10800 = 4.7 MB. Whether it scales with 4,096 was not read; do not move it without reading `FUN_140E92A70`.
6. The 16,384-byte record area (iw7-mod `smodel_view_record_bytes` 0x4000) becomes the next 0x17: scale it with N.

Cost of N = 8,192: stride 0x141F0 = 82,416 B, 140 views = **11.5 MB against 5.8 MB: +5.7 MB** of private memory, plus the record area (+0x4000 per view of frame data) and the CPU walk of up to 8,192 instead of 4,096 records per view per frame (in the fallback frame only; a steady frame has fewer than 4,096). N = 16,384 (covers the template's 17,010 models almost whole): 11.5 MB x 2 = +17.4 MB. Memory is not the issue; the audit of the consumers and the offsets is (a wrong offset corrupts the LRU links silently). The pool also serves the sun tiles only; the main camera's lists are untouched by any of this.

## What to do instead (cheaper than the patch)

- Do not patch the cap for the shipped game. The loss is sun-shadow casters of a cached tile, in a jump area, in a map whose lit look is made of baked light and local lights (R1: sun shadow dvars are on, but the sun term of this underground map is not measured here). If a missing prop shadow is ever seen in a frame, this is the first suspect.
- Remove the cause: the failing query is the one that matters. The tome's view volume is the scene bounds padded by 64 units (`build_tome`, `iwzmap.cpp` lines 115-130). `FUN_1405FB6D0` takes its origin from `[query + 0x40]` and a second point from `+0x4C`; for a shadow tile query this is not the player's eye, and a sun tile box can reach outside the padded scene box. The probable cheap fix is a larger padding in the compiler (`mins/maxs +-64` to the sun tile reach, thousands of units); **not proven**: the query origin of a tile was not read.
- Cheap probe (through Forge, reads only): after a jump `forge peek` the u16 count at `view + 0x1d2` of the tile views, pointers at `[0x148F73088] + 0x2fe8 + slot*0x48170 + tile*0x8028` (tiles `[0x148F73088] + 0x2fe0 + slot*0x48170`). A count of 4,096 names the saturated tiles. A second read of the same counts on a later frame tells whether the list persists (the cache claim above is read in the code, not observed).
- A fallback that is less blunt than all ones (nearest 4,096 by distance instead of the index tail) would be a detour on `FUN_140DE3680` or on the collector's input; not needed if the padding fix works.

## Umbra: "camera outside umbra view volume"

It is warning id 0x73 = Umbra query result 5 (named from the message text; the enum itself is not in our sources) in `FUN_1405FB6D0` (the same function maps result 2 to 0x74 "out of memory" and 7 to 0x75 "failed"). The reaction is the fallback above: that query's results are all visible, **a transient full draw of that view, not a mode** (which query, the main view or a shadow tile, printed the line is not known: the stub's one-per-second throttle merges them). It does not mean the map has no Umbra data. The compile log of integ10 says `iwzmap: generated culling Umbra tome (559760 bytes, 3172 surfaces, 5433 static models of which 5418 distance culled, 284 primary lights, 165 probe instances)`: `iwzmap.cpp` writes a **format-20 tome with one tile and one cell listing every object**, each with its own bounds and cull distance (`tome_writer`, `tome_object`). So:

- Frustum and distance culls per object work (that is why steady frames stay under 4,096).
- There is **no occlusion culling**: one cell, no portals, no per-cell visibility sets. A wall hides nothing; everything in the frustum and under its distance is drawn, in every room (the Arcade lit pass of R1 is 989 draws; not split between static models and the rest, not measured here).
- An earlier tome (`IWZ_TOME_LEGACY_CELL`) had cell count 0 / index -1 and ended **every** query in this message; the present values (tile +0x34 = 0x00010001, cell +0x10 = 0, cell +0x14 = 0x80000001) fix the steady state. The one print per jump is the jump frame, not the old fault.

What real occlusion would take, in order of cost:

1. **Own coarse visibility, no Umbra** (days): a room/door graph we already have (zones, doors, boxes in the document). Hook the consumer: after the Umbra result and before `FUN_140DD03A0`, clear the bits of static models whose room is not reachable from the camera's room through open doors and the frustum. It also replaces the 4,096 index-tail drop with a distance rule. No format work.
2. **Multi-cell tome of our own** (weeks): write `tome_writer` with several cells (rooms), a tile tree that maps the camera to the right cell, and per-cell visible-object sets. The format is Umbra 3 tile/cell/cluster records; the single-cell path is decoded, the portal and cluster visibility data is not: it must be read from the shipped cp_zmb tome (6,323,552 bytes, 24,053 objects; `IWZ_DUMP_TOME` writes it) and from the runtime query (`FUN_140E8F550 ... FUN_140E923E0`, `FUN_140E90860`, statically linked Umbra) before a writer can be proven. Umbra's own optimizer is licensed middleware and is not on this machine.
3. Neither is a reason to ship a build that hides static models from the shipped game today: the cost of no occlusion is draw calls, measured on the GPU side at 3.2 to 5 ms per frame in R1.

## Not measured, and the checks the lead can run

- Not run: any game process. The 1,337 figure is the upper bound for a fallback frame (flags and lod masks reject some candidates, and they may sit in the kept head or the dropped tail); the exact number needs the probe above.
- Not read: the per-view dependence (which of the six zones' warnings came from the main view or a shadow view) and the camera position at the print.
- To prove the chain end to end: `forge run` a plan that teleports twice, `forge peek` the counts at `+0x1d2` of the tiles of both cascades after each jump and a second time some frames later (persistence), and compare the lit ground of the jump area with `sm_sunEnable 0` (a sun shadow that is absent only with the full count).
- Names and limits are in `ops/engine/knowledge/engine-knowledge.json` (not edited by this worker: engine `name`/`note` calls would touch a shared file; the lead may add `FUN_140DD03A0` as the static model collector, limit 0x1000).
