import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kjson
import argparse, datetime, json, os, re, sqlite3, sys

HERE = os.path.dirname(os.path.abspath(__file__))
LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
GENERATED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "knowledge", "engine-knowledge-generated.json")
KNOWLEDGE = os.environ.get("IW7_ENGINE_KNOWLEDGE") or os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
PREFIXES = ("G_", "SV_", "CG_", "CL_", "BG_", "Scr_", "Com_", "R_", "Sys_", "NET_", "MSG_", "SND_", "DB_", "Dvar_", "Cmd_", "FS_", "UI_",
            "LUI_", "AI_", "Actor_", "Agent_", "Anim_", "Sentient_", "Weapon_", "Vehicle_", "Phys_", "Nav_", "Path_", "Mem_", "Cm_", "Hunk_",
            "Z_", "Bot_", "Ent_", "Script_", "Snap_", "Obj_", "Cvar_", "Key_", "Con_", "Xanim_", "Fx_", "Ui_", "Net_", "Snd_", "Stream_", "File_", "MemFile_", "Pmem_", "Hash_", "Json_", "Str_", "Va_", "Math_", "Vec_")
NAME = re.compile(r"^[A-Za-z][A-Za-z0-9]{0,15}_[A-Za-z0-9_]{4,60}$")
RESERVED = re.compile(r"^(GScr_|PlayerCmd_|ScrCmd_|LUI_CoD_LuaCall_|Scriptable_Cmd|ScrVehicle_|ActorCmd_|BotCmd_|VehicleCmd_|HECmd_)")
GENERIC = re.compile(r"^(FUN|sub|func|thunk|unk|unknown|Unnamed|Function)_", re.I)


def tokens(text):
    out = set()
    for w in re.findall(r"[A-Za-z]{4,}", text.replace("_", " ")):
        out.add(w.lower())
        for p in re.findall(r"[A-Z][a-z]{3,}|[a-z]{4,}", w):
            out.add(p.lower())
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("files", nargs="+")
    p.add_argument("--db", default=os.path.join(LAB, "iw7-engine.sqlite"))
    p.add_argument("--merge", choices=["none", "grounded", "all"], default="none")
    p.add_argument("--report", help="write the full report as JSON")
    a = p.parse_args()
    c = sqlite3.connect("file:" + a.db + "?mode=ro", uri=True)
    kn = json.load(open(KNOWLEDGE, encoding="utf-8"))
    used = {e["name"] for e in kn["names"]}
    kname = {e["name"]: int(e["address"], 16) for e in kn["names"]}
    byaddr = {int(e["address"], 16) for e in kn["names"]}
    if os.path.exists(GENERATED):
        for e in json.load(open(GENERATED, encoding="utf-8"))["names"]:
            used.add(e["name"]); byaddr.add(int(e["address"], 16))
    seen = {}
    res = {"grounded": [], "semantic": [], "rejected": []}
    for fn in a.files:
        for ln, line in enumerate(open(fn, encoding="utf-8"), 1):
            line = line.strip()
            if not line:
                continue
            tag = f"{os.path.basename(fn)}:{ln}"
            try:
                pr = json.loads(line)
                addr = int(pr["address"], 16)
                name = pr["name"]
                ev = pr["evidence"]
            except Exception as ex:
                res["rejected"].append({"at": tag, "why": f"unreadable proposal: {ex}"})
                continue
            def rej(why):
                res["rejected"].append({"at": tag, "address": pr.get("address"), "name": name, "why": why})
            row = c.execute("select name from functions where addr=?", (addr,)).fetchone()
            if not row:
                rej("not a function start"); continue
            if not row[0].startswith("FUN_"):
                rej(f"already named {row[0]}"); continue
            if addr in byaddr:
                rej("address already in knowledge"); continue
            if not NAME.match(name) or GENERIC.match(name) or RESERVED.match(name):
                rej("name shape or prefix refused"); continue
            if name in used or name in seen:
                rej("name already used"); continue
            if not isinstance(ev, list) or not ev:
                rej("no evidence"); continue
            toks = set(); ok = 0; bad = None
            for e in ev:
                k = e.get("kind")
                if k == "string":
                    sa = int(e["addr"], 16)
                    t = c.execute("select s.text from refs r join strings s on s.addr=r.dst where r.src_func=? and r.dst=? limit 1", (addr, sa)).fetchone()
                    if not t:
                        bad = f"string {e['addr']} is not referenced by the function"; break
                    toks |= tokens(t[0]); ok += 1
                elif k in ("callee", "caller"):
                    nm = e["name"]
                    peers = {r[0] for r in c.execute("select addr from functions where name=?", (nm,))}
                    if nm in kname:
                        peers.add(kname[nm])
                    if k == "callee":
                        ok_ = any(c.execute("select 1 from calls where src_func=? and dst=? limit 1", (addr, x)).fetchone() for x in peers)
                    else:
                        ok_ = any(c.execute("select 1 from calls where src_func=? and dst=? limit 1", (x, addr)).fetchone() for x in peers)
                    if not ok_:
                        bad = f"{k} {nm} not found in the call table"; break
                    toks |= tokens(nm); ok += 1
                else:
                    bad = f"evidence kind {k!r} not checkable"; break
            if bad:
                rej(bad); continue
            if ok == 0:
                rej("no checkable evidence"); continue
            shared = sorted(tokens(name) & toks)
            entry = {"at": tag, "address": f"{addr:X}", "name": name, "by": pr.get("by", "haiku"), "evidence": ev,
                     "reason": pr.get("reason", ""), "shared_tokens": shared}
            seen[name] = addr
            res["grounded" if shared else "semantic"].append(entry)
    print({k: len(v) for k, v in res.items()})
    if a.report:
        json.dump(res, open(a.report, "w", encoding="utf-8"), indent=1)
    if a.merge != "none":
        take = res["grounded"] + (res["semantic"] if a.merge == "all" else [])
        today = datetime.date.today().isoformat()
        for e in take:
            ev = "; ".join(f"{x['kind']} {x.get('addr') or x.get('name')}" for x in e["evidence"])
            kn["names"].append({"address": e["address"], "name": e["name"], "kind": "function", "by": e["by"], "date": today,
                                "evidence": (e["reason"] + " | " if e["reason"] else "") + ev})
        kn["names"].sort(key=lambda e: int(e["address"], 16))
        kjson.dump(kn, KNOWLEDGE)
        print(f"merged {len(take)} names")



if __name__ == "__main__":
    main()
