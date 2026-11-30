import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kjson
import argparse, datetime, json, os, re, sqlite3

HERE = os.path.dirname(os.path.abspath(__file__))
LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
GENERATED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "knowledge", "engine-knowledge-generated.json")
KNOWLEDGE = os.environ.get("IW7_ENGINE_KNOWLEDGE") or os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
STRUCTS = {"gentity_s": {"size": 0x3F8, "stride": 0x3F8}}
FIELD = re.compile(r"^[a-z][A-Za-z0-9_]{1,40}$")
TYPE = re.compile(r"^[A-Za-z_][A-Za-z0-9_ *]{0,40}(\[[0-9]+\])?$")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("files", nargs="+")
    p.add_argument("--db", default=os.path.join(LAB, "iw7-engine.sqlite"))
    p.add_argument("--index", default=os.path.join(LAB, "iw7-insn-index.sqlite"))
    p.add_argument("--merge", action="store_true")
    p.add_argument("--min-evidence", type=int, default=1)
    p.add_argument("--report")
    a = p.parse_args()
    db = sqlite3.connect("file:" + a.db + "?mode=ro", uri=True)
    ix = sqlite3.connect("file:" + a.index + "?mode=ro", uri=True)
    kn = json.load(open(KNOWLEDGE, encoding="utf-8"))
    fields = kn.setdefault("fields", [])
    have = {(f["struct"], int(f["offset"], 16)) for f in fields}
    haven = {(f["struct"], f["name"]) for f in fields}
    ok, rej = [], []
    for fn in a.files:
        for ln, line in enumerate(open(fn, encoding="utf-8"), 1):
            line = line.strip()
            if not line:
                continue
            tag = f"{os.path.basename(fn)}:{ln}"
            try:
                pr = json.loads(line)
                st = pr["struct"]; off = int(pr["offset"], 16); name = pr["name"]; ty = pr["type"]; ev = pr["evidence"]
            except Exception as ex:
                rej.append({"at": tag, "why": f"unreadable: {ex}"}); continue
            def bad(why):
                rej.append({"at": tag, "struct": pr.get("struct"), "offset": pr.get("offset"), "name": pr.get("name"), "why": why})
            if st not in STRUCTS:
                bad("unknown struct"); continue
            if not 0 <= off < STRUCTS[st]["size"]:
                bad("offset outside the struct"); continue
            if not FIELD.match(name) or not TYPE.match(ty):
                bad("name or type shape"); continue
            if (st, off) in have or (st, name) in haven:
                bad("offset or name already known"); continue
            if not isinstance(ev, list) or not ev:
                bad("no evidence"); continue
            good = 0; why = None
            for e in ev:
                try:
                    fa = int(e["func"], 16); d = int(e["disp"], 16)
                except Exception:
                    why = "evidence needs func and disp"; break
                if d != off:
                    why = "evidence displacement differs from the offset"; break
                r = db.execute("select addr,addr+size from functions where addr<=? order by addr desc limit 1", (fa,)).fetchone()
                if not r or fa >= r[1]:
                    why = f"{e['func']} is not in a function"; break
                if not ix.execute("select 1 from insn where kind='disp' and value=? and at>=? and at<? limit 1", (d, r[0], r[1])).fetchone():
                    why = f"no [reg+{e['disp']}] in {e['func']}"; break
                if not ix.execute("select 1 from insn where kind='imm' and value=? and at>=? and at<? limit 1", (STRUCTS[st]["stride"], r[0], r[1])).fetchone():
                    why = f"{e['func']} never indexes {st} by its stride"; break
                good += 1
            if not why and len({e["func"].upper() for e in ev}) < a.min_evidence:
                why = f"needs evidence from {a.min_evidence} different functions"
            if why or not good:
                bad(why or "no evidence"); continue
            have.add((st, off)); haven.add((st, name))
            ok.append({"at": tag, "struct": st, "offset": f"0x{off:X}", "name": name, "type": ty, "by": pr.get("by", "haiku"),
                       "reason": pr.get("reason", ""), "evidence": ev})
    print({"accepted": len(ok), "rejected": len(rej)})
    if a.report:
        json.dump({"accepted": ok, "rejected": rej}, open(a.report, "w", encoding="utf-8"), indent=1)
    if a.merge:
        today = datetime.date.today().isoformat()
        for e in ok:
            fields.append({"struct": e["struct"], "offset": e["offset"], "name": e["name"], "type": e["type"], "by": e["by"], "date": today,
                           "evidence": (e["reason"] + " | " if e["reason"] else "") + "; ".join(f"disp {x['disp']} in {x['func']}" for x in e["evidence"])})
        fields.sort(key=lambda f: (f["struct"], int(f["offset"], 16)))
        kjson.dump(kn, KNOWLEDGE)
        print(f"merged {len(ok)} fields")


if __name__ == "__main__":
    main()
